"""Offline release gates: no network access, credentials, signing or uploads."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "apple"))
import artifacts as art
import check_bundle
import remote_release as remote
import source as apple_source


class AppleBundleTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.info = Path(tmp.name) / "Info.plist"
        self.manifest = self.info.with_name("PrivacyInfo.xcprivacy")

    def product(self, suffix="", *, presets=True, **changes):
        identifier = check_bundle.IPHONE + suffix
        data = dict(CFBundleIdentifier=identifier, CFBundleVersion="192", CFBundleShortVersionString=art.VERSION,
                    CFBundleExecutable="Vein Server" if suffix == ".server" else "Vein",
                    NSBonjourServices=["_vein._udp"], NSLocalNetworkUsageDescription="Connect to a computer.")
        if suffix != ".server":
            data.update(CFBundleURLTypes=[{"CFBundleURLSchemes": ["vein"]}])
            if presets:
                data.update(VeinName="", VeinHost="")
        if not suffix:
            data["NSCameraUsageDescription"] = "Scan a pairing code."
        self.info.write_bytes(plistlib.dumps({**data, **changes}, fmt=plistlib.FMT_BINARY))
        check_bundle.check(self.info, identifier, art.VERSION, "192")

    def test_privacy_manifest(self):
        with self.assertRaises(FileNotFoundError):
            self.product()
        source = check_bundle.PRIVACY.read_bytes()
        data = plistlib.loads(source)
        self.assertIs(data["NSPrivacyTracking"], False)
        self.assertEqual(data["NSPrivacyCollectedDataTypes"], [])
        self.assertEqual({entry["NSPrivacyAccessedAPIType"]: entry["NSPrivacyAccessedAPITypeReasons"]
                          for entry in data["NSPrivacyAccessedAPITypes"]},
                         {"NSPrivacyAccessedAPICategoryUserDefaults": ["CA92.1"],
                          "NSPrivacyAccessedAPICategorySystemBootTime": ["35F9.1"]})
        for encoding in (source, plistlib.dumps(data, fmt=plistlib.FMT_BINARY)):
            self.manifest.write_bytes(encoding)
            self.product()
            self.product(presets=False)
        for changed in (dict(NSPrivacyTracking=0), dict(NSPrivacyAccessedAPITypes=[])):
            self.manifest.write_bytes(plistlib.dumps({**data, **changed}))
            with self.assertRaisesRegex(ValueError, "privacy manifest"):
                self.product()
        with self.assertRaisesRegex(ValueError, "NSCameraUsageDescription"):
            self.product(NSCameraUsageDescription=" ")

    def test_bundle_metadata(self):
        self.product(".server")
        self.product(".mac")
        self.product(".mac", presets=False)
        with self.assertRaisesRegex(ValueError, "VeinHost"):
            self.product(".server", VeinHost="private.local")
        for changes in (dict(VeinHost="personal"), dict(VeinName="Desk"), dict(CFBundleURLTypes=[]),
                        dict(CFBundleURLTypes=["vein"]), dict(VeinName=False),
                         dict(CFBundleVersion="1"), dict(CFBundleExecutable="Test"), dict(NSBonjourServices=[]),
                         dict(NSLocalNetworkUsageDescription="")):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                self.product(".mac", **changes)

    def test_runtime_resources(self):
        for suffix in ("", ".mac", ".server"):
            identifier = check_bundle.IPHONE + suffix
            info = self.info.parent / identifier / "Info.plist"
            folder = info.parent / "Resources" if suffix else info.parent
            folder.mkdir(parents=True)
            for source in (*check_bundle.FONTS.iterdir(), check_bundle.ASSETS / "Licenses.txt"):
                (folder / source.name).write_bytes(source.read_bytes())
            with self.assertRaisesRegex(ValueError, "Metal"):
                check_bundle.check_resources(info, identifier)
            (folder / "default.metallib").write_bytes(b"compiled")
            if suffix != ".server":
                for name in ("keys.json", "shortcuts.json"):
                    with self.assertRaisesRegex(ValueError, name):
                        check_bundle.check_resources(info, identifier)
                    (folder / name).write_bytes((check_bundle.ASSETS / name).read_bytes())
            check_bundle.check_resources(info, identifier)
            (folder / "Anton-Regular.ttf").write_bytes(b"wrong font")
            with self.assertRaisesRegex(ValueError, "Anton-Regular"):
                check_bundle.check_resources(info, identifier)


class AppleSourceTest(unittest.TestCase):
    def test_source_kit(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            archive = apple_source.make_archive(folder)
            self.assertEqual(archive.name, f"vein-{art.VERSION}-apple-source.zip")
            with self.assertRaises(FileExistsError):
                apple_source.make_archive(folder)
            with ZipFile(archive) as package:
                kit = folder / archive.stem
                package.extractall(folder)
                paths = set()
                for entry in package.infolist():
                    path = Path(entry.filename).relative_to(archive.stem)
                    self.assertNotIn(path, paths)
                    paths.add(path)
                    self.assertEqual(entry.external_attr >> 16, 0o100755 if path.suffix == ".sh" else 0o100644)
                    self.assertEqual((kit / path).read_bytes(), (art.ROOT / path).read_bytes())
            for directory in ("libs/apple", "libs/client", "clients/ios", "clients/macos", "servers/macos", "assets/fonts"):
                for file in (art.ROOT / directory).rglob("*"):
                    if file.suffix in (".swift", ".c", ".m", ".h", ".metal", ".ttf", ".xcprivacy", ".png"):
                        self.assertIn(file.relative_to(art.ROOT), paths)
            for file in paths:
                if file.suffix in (".m", ".h", ".c"):
                    for header in re.findall(r'^#(?:include|import) "([^"]+)"', (kit / file).read_text(), re.M):
                        self.assertIn(header, {p.name for p in paths} | {"vein_core.h"})
            # Rebuilding from the same inputs ignores private and generated files.
            for name in ("apple/local.env", "apple/identity.p12", "apple/gen/ios.plist",
                         "libs/codec/.blood/cache", "clients/ios/debug.swift", "servers/macos/app/temp.key"):
                file = kit / name
                file.parent.mkdir(exist_ok=True, parents=True)
                file.write_text("never include this")
            self.assertEqual(archive.read_bytes(), apple_source.make_archive(folder / "again", kit).read_bytes())
            source = kit / "clients/ios/Scan.swift"
            source.unlink()
            source.symlink_to(kit / "apple/local.env")
            with self.assertRaisesRegex(ValueError, "linked Apple source"):
                apple_source.make_archive(folder / "bad", kit)
            self.assertFalse((folder / "bad").exists())

    def test_local_build_selection(self):
        # Stub only the external tools. Exercise validation, selection, temporary
        # compiler handling and the commands each action would start on a Mac.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "Apple kit"
            tools = root / "bin"
            tools.mkdir(parents=True)
            env = dict(PATH=f"{tools}:/usr/bin:/bin", TMPDIR=tmp, HOME=tmp, VEIN_TEAM="personal")
            def stub(name, script):
                p = root / name
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text("#!/bin/bash\nset -eu\n" + script + "\n")
                p.chmod(0o755)
            def run(*args):
                return subprocess.run(["bash", "apple/quickstart.sh", *args], cwd=root, env=env,
                                      capture_output=True, text=True, timeout=5)
            stub("bin/uname", "echo Darwin arm64")
            stub("bin/xcodebuild", 'echo "Xcode ${TEST_XCODE:-26}.1"')
            stub("bin/xcodegen", "exit 0")
            stub("bin/xcrun", 'if [[ $1 == --sdk ]]; then [[ ${TEST_IOS:-1} == 1 ]]; fi')
            stub("bin/blood", 'echo "blood ${TEST_BLOOD:-0.0.30} (test)"')
            stub("bin/open", 'echo "open $*" >> log')
            stub("tools/blood.sh", 'echo compiler >> log; mkdir "$1"; cp bin/blood "$1/blood"')
            stub("build.sh", 'echo "build $*" >> log')
            stub("apple/build.sh", 'echo "apple $*" >> log')
            stub("apple/package.sh", '[[ $VEIN_DISTRIBUTION == 1 && -z $VEIN_TEAM ]]; echo "package $*" >> log')
            (root / "apple/quickstart.sh").write_bytes((art.ROOT / "apple/quickstart.sh").read_bytes())
            for args in ((), ("release",), ("mac", "iphone")):
                self.assertEqual(run(*args).returncode, 2)
            env["TEST_XCODE"] = "15"
            self.assertIn("Xcode 26", run("mac").stderr)
            env.update(TEST_XCODE="26", TEST_IOS="0")
            self.assertIn("iOS platform", run("iphone").stderr)
            self.assertFalse((root / "log").exists())
            run("mac").check_returncode()
            self.assertEqual((root / "log").read_text(), "package mac\n")
            env.update(TEST_IOS="1", TEST_BLOOD="0.0.29")
            run("iphone").check_returncode()
            self.assertEqual((root / "log").read_text().splitlines(), [
                "package mac", "compiler", "build ios", "apple project", "open apple/Vein.xcodeproj"])
            self.assertEqual(list(Path(tmp).iterdir()), [root])


class ArchiveTest(unittest.TestCase):
    def test_blood_package_versions(self):
        for library in ("codec", "embedded"):
            with self.subTest(library=library):
                manifest = (art.ROOT / "libs" / library / "package.blood").read_text()
                self.assertEqual(re.findall(r'^\s*version:\s*"([^"]+)"', manifest, re.M), [art.VERSION])

    @staticmethod
    def elf(machine=62, kind=3, flags=0):
        data = bytearray(120)
        data[:7] = b"\x7fELF\x02\x01\x01"
        struct.pack_into("<HHIQQQIHHH", data, 16, kind, machine, 1, 4096, 64, 0, flags, 64, 56, 1)
        return bytes(data)

    def test_binary_targets(self):
        desktop = self.elf()
        board = self.elf(243, 2, 5)
        art.check_elf("viewer", desktop)
        art.check_elf("server", board, riscv=True)
        art.check_elf("libkvm.so", self.elf(243, 3, 5), riscv=True, library=True)
        for data in (b"", desktop[:64], self.elf(62, 1), board):
            with self.assertRaisesRegex(ValueError, "x86-64"):
                art.check_elf("viewer", data)
        for data in (self.elf(243, 3, 1), desktop, board):
            with self.assertRaisesRegex(ValueError, "RISC-V"):
                art.check_elf("libkvm.so", data, riscv=True, library=True)

        windows = bytearray(512)
        windows[:2] = b"MZ"
        struct.pack_into("<I", windows, 60, 128)
        struct.pack_into("<4sHH12xHHH", windows, 128, b"PE\0\0", 0x8664, 1, 240, 0x22, 0x20b)
        struct.pack_into("<H", windows, 128 + 24 + 68, 2)
        art.check_windows_viewer(windows)
        for offset, value in ((60, 0), (128, 0), (132, 0xaa), (151, 0x20), (153, 1), (220, 3)):
            broken = windows.copy()
            broken[offset] = value
            with self.subTest(offset=offset), self.assertRaisesRegex(ValueError, "x64 Windows"):
                art.check_windows_viewer(broken)
        for data in (b"MZ", windows[:128], windows[:400]):
            with self.assertRaisesRegex(ValueError, "x64 Windows"):
                art.check_windows_viewer(data)

    def test_embedded_viewer_assets(self):
        files = [p for p in (art.ROOT / "clients/web/static").glob("[!.]*") if p.is_file()]
        files.extend([art.ROOT / "assets/fonts/Anton-Regular.ttf", art.ROOT / "assets/fonts/OpenMono-Medium.ttf"])
        current = b"\0".join(file.read_bytes() for file in files)
        art.check_viewer_assets(art.PORTABLE, current)
        for file in files:
            with self.subTest(file=file), self.assertRaisesRegex(ValueError, "outdated embedded " + file.name):
                art.check_viewer_assets(art.VIEWER, current.replace(file.read_bytes(), b"stale"))

    def test_nanokvm_sources_after_local_build(self):
        # pathlib's *.blood also matches Blood's hidden cache directory.
        with tempfile.TemporaryDirectory() as tmp, patch.object(art, "ROOT", Path(tmp)):
            for name in ("codec", "embedded"):
                directory = art.ROOT / "libs" / name
                (directory / ".blood").mkdir(parents=True)
                (directory / ".autosave.blood").touch()
                (directory / "app.blood").touch()
            sources = art.nano_sources()
            self.assertEqual({key for key in sources if key.endswith(".blood")}, {
                "vein/libs/codec/app.blood", "vein/libs/embedded/app.blood",
                "NanoKVM/support/sg2002/vein/app.blood"})

    def test_nanokvm_installed_file_checksums_and_source(self):
        board = art.ROOT / "servers/nanokvm"
        for name in ("server/service/vein/manager.go", "scripts/vein-install.sh",
                     "web/src/pages/desktop/menu/settings/vein/index.tsx"):
            sources = art.nano_sources()
            self.assertEqual(sources[f"NanoKVM/{name}"], sources[f"vein/servers/nanokvm/{name}"])
        programs = ("NanoKVM-Server", "dl_lib/libkvm.so", "dl_lib/libkvm_mmf.so")
        files = {name: name.encode() for name in (*programs, "LICENSE-Blood", "LICENSE-go-qrcode",
                                                  "UNICODE-LICENSE.txt", "THIRD-PARTY-NOTICES.md", "DEPENDENCY-LICENSES.txt")}
        for name in programs:
            files[name] = self.elf(243, 3 if name.endswith(".so") else 2, 5)
        files.update({"VEIN_VERSION": art.VERSION.encode(), "VEIN.md": (board / "README.md").read_bytes(),
                      "LICENSE": (board / "LICENSE-NanoKVM").read_bytes(), "LICENSE-Vein": (art.ROOT / "LICENSE").read_bytes(),
                      "install.sh": (board / "scripts/vein-install.sh").read_bytes()})
        files["SHA256SUMS"] = "".join(f"{hashlib.sha256(files[name]).hexdigest()}  {name}\n" for name in programs).encode()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / art.NANO_BIN
            def check(changes, license_mode=0o644):
                with tarfile.open(path, "w:gz") as archive:
                    for name, content in {**files, **changes}.items():
                        entry = tarfile.TarInfo(art.NANO_BIN.removesuffix(".tar.gz") + "/" + name)
                        entry.size = len(content)
                        entry.mode = 0o755 if name in (*programs, "install.sh") else 0o644
                        if name == "LICENSE":
                            entry.mode = license_mode
                        archive.addfile(entry, io.BytesIO(content))
                art.check_nano_binary(path)

            check({})
            with self.assertRaisesRegex(ValueError, "permissions"):
                check({}, license_mode=0o666)
            # Even a matching checksum file cannot turn a host tool into a board binary.
            wrong = {**files, programs[0]: self.elf()}
            wrong["SHA256SUMS"] = "".join(f"{hashlib.sha256(wrong[name]).hexdigest()}  {name}\n" for name in programs).encode()
            with self.assertRaisesRegex(ValueError, "RISC-V"):
                check(wrong)
            for name, error in (("dl_lib/libkvm.so", "checksums"), ("SHA256SUMS", "checksums"),
                                ("install.sh", "reviewed source"), ("private.log", "Unexpected archive entry")):
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, error):
                    check({name: b"stale"})

    def test_debian_programs_match_portable_archive(self):
        def entry(name, content, mode=0o755):
            info = tarfile.TarInfo(name)
            info.size = len(content)
            info.mode = mode
            return info, io.BytesIO(content)

        def payload(program, mode=0o755):
            data = io.BytesIO()
            with tarfile.open(fileobj=data, mode="w") as archive:
                archive.addfile(*entry("./usr/lib/vein-remote/vein-viewer", program, mode))
            return data.getvalue()

        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            with tarfile.open(folder / art.PORTABLE, "w:gz") as archive:
                archive.addfile(*entry(art.PORTABLE.removesuffix(".tar.gz") + "/vein-viewer", b"tested viewer"))
            programs = art.check_tar(folder / art.PORTABLE, {"vein-viewer": None}, programs={"vein-viewer"})
            files = {"usr/lib/vein-remote/vein-viewer": programs["vein-viewer"]}
            with patch("subprocess.check_output") as dpkg:
                dpkg.return_value = payload(b"tested viewer")
                art.check_deb(folder / art.DESKTOP, files, programs=files)
                dpkg.assert_called_once_with(["dpkg-deb", "--fsys-tarfile", folder / art.DESKTOP])
                with self.assertRaisesRegex(ValueError, "x86-64"):
                    art.check_deb(folder / art.DESKTOP, dict.fromkeys(files), programs=files)
                dpkg.return_value = payload(b"staler viewer")
                with self.assertRaisesRegex(ValueError, "differs"):
                    art.check_deb(folder / art.DESKTOP, files, programs=files)
                dpkg.return_value = payload(b"tested viewer", 0o644)
                with self.assertRaisesRegex(ValueError, "permissions"):
                    art.check_deb(folder / art.DESKTOP, files, programs=files)
                dpkg.return_value = bytes(10240)  # Empty tar.
                with self.assertRaisesRegex(ValueError, "missing"):
                    art.check_deb(folder / art.VM, {"prerm": art.ROOT / "servers/qemu/package/deb/prerm"},
                                  programs={"prerm"}, control=True)
                dpkg.assert_called_with(["dpkg-deb", "--ctrl-tarfile", folder / art.VM])

    def test_debian_links_and_install_actions(self):
        def package(name, target=None):
            data = io.BytesIO()
            with tarfile.open(fileobj=data, mode="w") as archive:
                item = tarfile.TarInfo("./" + name)
                if target:
                    item.type = tarfile.SYMTYPE
                    item.linkname = target
                archive.addfile(item)
            return data.getvalue()

        link = "usr/bin/vein-client"
        target = "../lib/vein-remote/vein"
        path = Path(art.DESKTOP)
        with patch("subprocess.check_output") as dpkg:
            dpkg.return_value = package(link, target)
            art.check_deb(path, {}, links={link: target})
            for wrong in (None, "../lib/vein-remote/vein-server"):
                dpkg.return_value = package(link, wrong)
                with self.assertRaisesRegex(ValueError, "wrong link"):
                    art.check_deb(path, {}, links={link: target})
            for name, control in (("preinst", True), ("usr/bin/extra", False)):
                dpkg.return_value = package(name)
                with self.assertRaisesRegex(ValueError, "unexpected entry"):
                    art.check_deb(path, {"control": b""}, control=control)

    def test_verify_archive_against_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            source = base / "example.go"
            source.write_bytes(b"packaged")
            path = base / "package.tar.gz"
            expected = {"vein/example.go": source}

            def package(*names):
                with tarfile.open(path, "w:gz") as archive:
                    for name in names:
                        archive.add(source, arcname=name)

            member = "package/vein/example.go"
            package(member)
            art.check_tar(path, expected)
            source.write_bytes(b"changed!")
            with self.assertRaisesRegex(ValueError, "differs from the reviewed source"):
                art.check_tar(path, expected)
            for files, error in (([member, member], "Duplicate"), (["vein/example.go"], "archive root"),
                                 (["package/other.go"], "missing")):
                package(*files)
                with self.assertRaisesRegex(ValueError, error):
                    art.check_tar(path, expected)


class ReleaseTest(unittest.TestCase):
    commit = "a" * 40

    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        self.folder = root / "build/public"
        self.folder.mkdir(parents=True)
        (root / "docs").mkdir()
        (root / "docs/RELEASE.md").write_text(remote.release_notes())
        stack.enter_context(patch.object(remote, "ROOT", root))
        for name in art.DOWNLOADS:
            (self.folder / name).write_bytes(name.encode())
        # The real package contents are exercised by the final packaging job.
        stack.enter_context(patch.object(art, "check_packages"))
        self.sha = art.metadata(self.folder, self.commit, write=True)
        self.row = dict(id=2, tag_name=remote.TAG, draft=True, target_commitish=self.commit, updated_at="now",
                        name=f"Vein Remote {art.VERSION}", prerelease=False, body=remote.release_notes(),
                        html_url="https://example.com/draft",
                        assets=[dict(name=f.name, size=f.stat().st_size, id=i, state="uploaded", digest="sha256:" + art.digest(f))
                                for i, f in enumerate(self.folder.iterdir())])
        self.published = False
        self.attested = False
        stack.enter_context(patch.object(remote, "api", side_effect=self.api))
        stack.enter_context(patch("subprocess.run", side_effect=self.gh))
        stack.enter_context(patch.dict(os.environ, GITHUB_REPOSITORY=remote.REPO, GITHUB_EVENT_NAME="workflow_dispatch",
                                      GITHUB_REF="refs/heads/main", GITHUB_WORKFLOW_REF=remote.WORKFLOW + "@refs/heads/main",
                                      GITHUB_SHA=self.commit, EXPECTED_COMMIT=self.commit, EXPECTED_VERSION=art.VERSION,
                                      RELEASE_ACTION="publish"))

    def api(self, path, *fields):
        if path.startswith("/commits/"):
            return {"sha": self.commit}
        if path.startswith("/git/"):
            return []
        if path.startswith("/releases?"):
            return [self.row]
        self.assertEqual(path, "/releases/2")
        if fields:
            self.assertEqual(fields, ("--method", "PATCH", "-F", "draft=false"))
            self.assertTrue(self.attested)
            self.published = True
            return {**self.row, "draft": False}
        return self.row

    def gh(self, args, **kwargs):
        self.assertTrue(kwargs["check"])
        if args[:2] == ["gh", "api"]:
            i = int(args[2].split("/")[-1])
            kwargs["stdout"].write((self.folder / self.row["assets"][i]["name"]).read_bytes())
        else:
            self.assertEqual(args[:3], ["gh", "attestation", "verify"])
            self.assertIn(remote.WORKFLOW, args)
            self.assertIn(self.commit, args)
            self.attested = True

    def test_manifest_and_unexpected_files(self):
        self.assertEqual(art.metadata(self.folder, self.commit), self.sha)
        self.assertEqual(json.loads((self.folder / "release.json").read_text())["commit"], self.commit)
        for name in ("test.ipa", "local.env", "extra.zip"):
            path = self.folder / name
            path.write_text("private")
            with self.assertRaisesRegex(ValueError, "Unexpected"):
                art.metadata(self.folder, self.commit)
            path.unlink()
        (self.folder / art.MAC).unlink()
        with self.assertRaisesRegex(ValueError, "Missing downloads"):
            art.metadata(self.folder, self.commit)
        self.assertNotEqual(art.metadata(self.folder, None, write=True), self.sha)
        (self.folder / art.MAC).write_text(art.MAC)
        with self.assertRaisesRegex(ValueError, "does not match"):
            art.metadata(self.folder, self.commit)

    def test_publish_requires_approval_and_exact_main(self):
        remote.preflight("publish", self.sha, self.commit)
        for bad in ("", "yes", self.sha[:16], "../" + self.sha):
            with self.assertRaises(ValueError):
                remote.preflight("publish", bad, self.commit)
        for key in ("GITHUB_REPOSITORY", "GITHUB_REF", "GITHUB_EVENT_NAME", "GITHUB_WORKFLOW_REF",
                    "EXPECTED_COMMIT", "EXPECTED_VERSION", "RELEASE_ACTION"):
            with patch.dict(os.environ, {key: "other"}), self.assertRaises(ValueError):
                remote.preflight("publish", self.sha, self.commit)
        with patch.dict(os.environ, RELEASE_ACTION="draft"), self.assertRaisesRegex(ValueError, "already exists"):
            remote.preflight("draft", "", self.commit)
        self.assertFalse(self.published)

    def test_rejected_draft(self):
        with self.assertRaisesRegex(ValueError, "approved checksums"):
            remote.publish(self.commit, "0" * 64)
        with patch.dict(self.row, target_commitish="0" * 40), self.assertRaisesRegex(ValueError, "Wrong draft"):
            remote.publish(self.commit, self.sha)
        with patch.dict(self.row, assets=self.row["assets"][:-1]), self.assertRaisesRegex(ValueError, "asset list"):
            remote.publish(self.commit, self.sha)
        (self.folder / art.NANO_BIN).write_bytes(b"!" * len(art.NANO_BIN))
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            remote.publish(self.commit, self.sha)
        self.assertFalse(self.published)
        self.assertFalse(self.attested)

    def test_draft_metadata_and_change_during_review(self):
        for change in ({"body": "edited"}, {"name": "other"}, {"prerelease": True}):
            with patch.dict(self.row, change), self.assertRaisesRegex(ValueError, "reviewed source"):
                remote.publish(self.commit, self.sha)
        with patch.dict(self.row["assets"][0], digest=None), self.assertRaisesRegex(ValueError, "digest mismatch"):
            remote.publish(self.commit, self.sha)
        with patch.object(remote, "check_source", side_effect=ValueError("main moved")), self.assertRaisesRegex(ValueError, "main moved"):
            remote.publish(self.commit, self.sha)
        self.assertTrue(self.attested)
        self.assertFalse(self.published)

    def test_draft_creation_and_readback(self):
        self.assertFalse(self.attested)
        def create(args, **kwargs):
            if args[:3] != ["gh", "release", "create"]:
                return self.gh(args, **kwargs)
            self.assertIn("--draft", args)
            self.assertEqual(args[args.index("--target") + 1], self.commit)
            self.assertEqual(kwargs["input"], remote.release_notes())
            self.assertEqual({a.name for a in args if isinstance(a, Path)}, art.DOWNLOADS | art.METADATA)
        path = self.folder.parent / "summary"
        with patch.dict(os.environ, GITHUB_STEP_SUMMARY=str(path)), patch("subprocess.run", side_effect=create):
            remote.draft(self.commit)
        self.assertIn(f"--publish {self.sha}", path.read_text())
        self.assertTrue(self.attested)
        self.assertFalse(self.published)

    def test_approved_draft(self):
        with contextlib.redirect_stdout(io.StringIO()):
            remote.publish(self.commit, self.sha)
        self.assertTrue(self.attested and self.published)
