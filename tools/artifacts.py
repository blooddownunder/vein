#!/usr/bin/env python3
"""Check the exact public download set, including both offline installers."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import struct
import subprocess
import tarfile
import zipfile


ROOT = Path(__file__).resolve().parents[1]
VERSION = (ROOT / "VERSION").read_text().strip()
NANO = "vein-nanokvm-2.5.4"
NANO_BIN = NANO + "-riscv64.tar.gz"
NANO_SRC = NANO + "-source.tar.gz"
DESKTOP = f"vein-remote_{VERSION}_amd64.deb"
VM = f"vein_{VERSION}_amd64.deb"
PORTABLE = f"vein-{VERSION}-linux-x86_64.tar.gz"
WINDOWS = f"vein-{VERSION}-x64.msi"
VIEWER = f"vein-{VERSION}-windows-viewer-x64.zip"
MAC = f"vein-{VERSION}-macos-arm64.dmg"
DOWNLOADS = {DESKTOP, VM, PORTABLE, WINDOWS, VIEWER, MAC, "vein-setup.sh", "vein-nanokvm-setup.sh",
             NANO_BIN, NANO_SRC, NANO_BIN + ".sha256", NANO_SRC + ".sha256"}
METADATA = {"release.json", "SHA256SUMS.txt"}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(file):
    h = hashlib.sha256()
    with file.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def check_elf(name, data, *, riscv=False, library=False):
    # Verify the target independently of the archive name and checksum. The
    # same cross-build produces host tools and binaries for the board.
    target = "RISC-V 64-bit double-float" if riscv else "x86-64"
    message = f"{name}: expected an {target} {'library' if library else 'executable'}"
    require(len(data) >= 64 and data[:7] == b"\x7fELF\x02\x01\x01", message)
    kind, machine, version, entry, offset, _, flags, size, stride, count = struct.unpack_from("<HHIQQQIHHH", data, 16)
    require(machine == (243 if riscv else 62) and version == 1 and size == 64 and
            (kind == 3 if library else kind in (2, 3) and entry != 0) and
            offset >= size and stride == 56 and count and offset + stride * count <= len(data) and
            (not riscv or flags & 6 == 4), message)


def check_windows_viewer(data):
    message = "Expected an x64 Windows GUI executable in the viewer ZIP"
    require(len(data) >= 64 and data.startswith(b"MZ"), message)
    offset = struct.unpack_from("<I", data, 60)[0]
    require(64 <= offset <= len(data) - 94, message)
    signature, machine, sections, size, flags, magic = struct.unpack_from("<4sHH12xHHH", data, offset)
    subsystem = struct.unpack_from("<H", data, offset + 24 + 68)[0]
    require(signature == b"PE\0\0" and machine == 0x8664 and flags & 0x2002 == 2 and magic == 0x20b and
            subsystem == 2 and sections and size >= 70 and offset + 24 + size + 40 * sections <= len(data), message)


def check_viewer_assets(name, data):
    # go:embed stores each file verbatim. An earlier build with the same
    # version string can still contain last week's pairing or retry logic.
    ui = ROOT / "clients/web/static"
    fonts = ROOT / "assets/fonts"
    for path in (ui / "index.html", ui / "viewer.css", ui / "viewer.js", ui / "input.js", ui / "decoder.js",
                 fonts / "Anton-Regular.ttf", fonts / "OpenMono-Medium.ttf"):
        content = path.read_bytes()
        require(content and content in data, f"{name}: missing or outdated embedded {path.name}")


def check_tar(path, members, *, programs=(), exact=False, read=()):
    prefix = path.name.removesuffix(".tar.gz") + "/"
    waiting = dict(members)
    contents = {}
    with tarfile.open(path, "r|gz") as archive:
        for item in archive:
            if exact:
                mode = 0o755 if item.isdir() or item.name.removeprefix(prefix) in programs else 0o644
                require(item.uid == item.gid == 0 and item.mode == mode, f"Wrong owner or permissions: {item.name}")
            if not item.name.startswith(prefix):
                require(item.name == prefix[:-1] and item.isdir(), f"Unexpected archive root: {item.name}")
                continue
            name = item.name.removeprefix(prefix)
            if name not in members:
                if exact:
                    require(item.isdir() and any(k.startswith(name + "/") for k in members),
                            f"Unexpected archive entry: {item.name}")
                continue
            require(name in waiting, f"Duplicate archive entry: {item.name}")
            expected = waiting.pop(name)
            require(item.isfile() and item.size > 0, f"Missing data in {item.name}")
            if isinstance(expected, Path):
                require(item.size == expected.stat().st_size, f"File differs from the reviewed source: {item.name}")
            elif expected is not None:
                require(item.size < 256, f"Version mismatch in {item.name}")
            if name in programs:
                require(item.mode == 0o755, f"Wrong program permissions: {item.name}")
            if expected is None and name not in programs and name not in read:
                continue
            content = archive.extractfile(item).read()
            if name in programs or name in read:
                contents[name] = content
            if isinstance(expected, Path):
                require(content == expected.read_bytes(), f"File differs from the reviewed source: {item.name}")
            elif expected is not None:
                require(content.strip() == expected.encode(), f"Version mismatch in {item.name}")
    require(not waiting, f"{path.name}: missing {sorted(waiting)}")
    return contents


def check_deb(path, files, *, programs=(), links=None, control=False):
    """Compare installed files without installing or running maintainer scripts."""
    flag = "--ctrl-tarfile" if control else "--fsys-tarfile"
    data = subprocess.check_output(["dpkg-deb", flag, path])
    links = links or {}
    waiting = files.keys() | links.keys()
    directories = {str(d) for name in waiting for d in Path(name).parents}
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        for item in archive:
            name = item.name.removeprefix("./")
            if item.isdir() and name in directories:
                require(item.mode == 0o755 and item.uid == item.gid == 0, f"{path.name}: wrong directory permissions for {name}")
                directories.remove(name)
                continue
            require(name in files or name in links, f"{path.name}: unexpected entry {name}")
            require(name in waiting, f"{path.name}: duplicate {name}")
            waiting.remove(name)
            if name in links:
                require(item.issym() and item.uid == item.gid == 0 and item.linkname == links[name],
                        f"{path.name}: wrong link for {name}")
                continue
            expected = files[name]
            if isinstance(expected, Path):
                expected = expected.read_bytes()
            mode = 0o755 if name in programs else 0o644
            require(item.isfile() and item.mode == mode and item.uid == item.gid == 0,
                    f"{path.name}: wrong type, owner or permissions for {name}")
            if expected is None:
                # The VM display has no portable counterpart. Its version and
                # behaviour are tested inside the isolated package jobs.
                require(name in programs, f"{path.name}: missing source for {name}")
                check_elf(name, archive.extractfile(item).read())
            else:
                require(item.size == len(expected) and archive.extractfile(item).read() == expected,
                        f"{path.name}: {name} differs from the reviewed source or portable package")
    require(not waiting, f"{path.name}: missing {sorted(waiting)}")


def check_linux(folder):
    def control(file, template):
        size = subprocess.check_output(["dpkg-deb", "-f", folder / file, "Installed-Size"], text=True).strip()
        require(re.fullmatch("[1-9][0-9]*", size), f"{file}: wrong Installed-Size")
        return template.read_bytes().replace(b"@VERSION@", VERSION.encode()).replace(b"@SIZE@", size.encode())

    support = ROOT / "tools/vein_support.py"
    vm = ROOT / "servers/qemu/package"
    linux = ROOT / "servers/linux/package"
    notices = (ROOT / "LICENSE").read_bytes() + (ROOT / "THIRD-PARTY-NOTICES.md").read_bytes()
    fonts = sorted((ROOT / "assets/fonts").glob("*-OFL.txt"))
    units = ("vein@.socket", "vein@.service", "vein-discovery@.service", "vein-sync.service")
    check_deb(folder / VM, {
        "usr/bin/vein": (vm / "vein").read_bytes().replace(b"@VERSION@", VERSION.encode()),
        "usr/lib/vein/veind": None,
        "usr/lib/vein/vein_support.py": support,
        "usr/share/doc/vein/copyright": notices,
        "usr/lib/sysusers.d/vein.conf": vm / "vein.conf",
        "usr/lib/sysctl.d/60-vein.conf": vm / "sysctl.conf",
        "etc/apparmor.d/abstractions/libvirt-qemu.d/vein": vm / "apparmor",
        **{f"usr/lib/systemd/system/{name}": vm / name for name in units},
    }, programs={"usr/bin/vein", "usr/lib/vein/veind"})
    scripts = {s: vm / "deb" / s for s in ("postinst", "prerm", "postrm")}
    check_deb(folder / VM, {
        "control": control(VM, vm / "deb/control"),
        "conffiles": b"/etc/apparmor.d/abstractions/libvirt-qemu.d/vein\n",
        **scripts,
    }, programs=scripts, control=True)
    check_deb(folder / DESKTOP, {"control": control(DESKTOP, linux / "control")}, control=True)
    programs = {"vein-viewer", "vein-server", "vein", "vein-setup"}
    desktop = {"vein-viewer": None, "vein-server": None, "vein": None,
               "vein-setup": ROOT / "servers/linux/vein-setup", "vein_support.py": support,
               "LICENSE": ROOT / "LICENSE", "THIRD-PARTY-NOTICES.md": ROOT / "THIRD-PARTY-NOTICES.md",
               "SERVER.md": ROOT / "servers/linux/README.md", "CLIENT.md": ROOT / "clients/cli/README.md",
               "VIEWER.md": ROOT / "clients/web/README.md",
               **{f.name: f for f in fonts}}
    # The portable archive and the desktop package ship the same programs.
    desktop.update(check_tar(folder / PORTABLE, desktop, programs=programs, exact=True))
    for name in programs - {"vein-setup"}:
        check_elf(name, desktop[name])
    check_viewer_assets(PORTABLE, desktop["vein-viewer"])
    links = {"usr/bin/" + ("vein-client" if p == "vein" else p): "../lib/vein-remote/" + p for p in programs}
    check_deb(folder / DESKTOP, {
        **{f"usr/lib/vein-remote/{k}": v for k, v in desktop.items()},
        **{f"usr/share/applications/{f.name}": f for f in linux.glob("*.desktop")},
        "usr/share/doc/vein-remote/copyright": notices + b"".join(f.read_bytes() for f in fonts),
    }, programs={f"usr/lib/vein-remote/{p}" for p in programs}, links=links)


def nano_sources():
    # Check the complete Vein part of the GPL source archive against this
    # checkout. A stale archive can carry the same VERSION as the binary.
    sources = {"NanoKVM/VEIN_VERSION": VERSION, "NanoKVM/LICENSE": ROOT / "servers/nanokvm/LICENSE-NanoKVM",
               "NanoKVM/VEIN.md": ROOT / "servers/nanokvm/README.md", "README.md": ROOT / "servers/nanokvm/README.md"}
    for pattern in ("VERSION", "LICENSE", "THIRD-PARTY-NOTICES.md", "build.sh",
                    "libs/codec/[!.]*.blood", "libs/embedded/[!.]*.blood", "libs/embedded/*.[ch]",
                    "libs/common/*.[ch]", "libs/client/*.[ch]", "tests/shim/*/*.h",
                    "servers/nanokvm/README.md", "servers/nanokvm/LICENSE-NanoKVM", "servers/nanokvm/*.sh",
                    "servers/nanokvm/patches/*.patch", "servers/nanokvm/scripts/vein-*",
                    "servers/nanokvm/server/**/*.go", "servers/nanokvm/web/src/**/*.ts", "servers/nanokvm/web/src/**/*.tsx"):
        for file in ROOT.glob(pattern):
            sources["vein/" + file.relative_to(ROOT).as_posix()] = file
            # The source archive also includes the prepared tree used to
            # build the board application and exercise the HDMI viewer.
            if pattern.startswith(("servers/nanokvm/server/", "servers/nanokvm/scripts/", "servers/nanokvm/web/")):
                sources["NanoKVM/" + file.relative_to(ROOT / "servers/nanokvm").as_posix()] = file
            elif file.parent == ROOT / "libs/embedded" and file.suffix == ".blood":
                sources["NanoKVM/support/sg2002/vein/" + file.name] = file
    sources["NanoKVM/server/service/vein/native.c"] = ROOT / "libs/embedded/native.c"
    for file in (ROOT / "libs/embedded/bridge.h", ROOT / "libs/common/wire.h"):
        sources["NanoKVM/support/sg2002/vein/" + file.name] = file
    return sources


def check_nano_binary(path):
    # The BusyBox installer verifies these three files, in this order, when
    # installing, upgrading and recovering. Verify the same list before upload.
    programs = ("NanoKVM-Server", "dl_lib/libkvm.so", "dl_lib/libkvm_mmf.so")
    board = ROOT / "servers/nanokvm"
    files = {**dict.fromkeys(programs), "SHA256SUMS": None, "VEIN_VERSION": VERSION,
             "install.sh": board / "scripts/vein-install.sh", "VEIN.md": board / "README.md",
             "LICENSE": board / "LICENSE-NanoKVM", "LICENSE-Vein": ROOT / "LICENSE",
             "LICENSE-Blood": None, "LICENSE-go-qrcode": None, "UNICODE-LICENSE.txt": None,
             "THIRD-PARTY-NOTICES.md": None, "DEPENDENCY-LICENSES.txt": None}
    contents = check_tar(path, files, programs=(*programs, "install.sh"), exact=True, read={"SHA256SUMS"})
    expected = "".join(f"{hashlib.sha256(contents[name]).hexdigest()}  {name}\n" for name in programs)
    require(contents["SHA256SUMS"] == expected.encode(), "NanoKVM installed file checksums differ from package")
    for name in programs:
        check_elf(name, contents[name], riscv=True, library=name.endswith(".so"))


def check_packages(folder, files):
    check_linux(folder)
    check_nano_binary(folder / NANO_BIN)
    check_tar(folder / NANO_SRC, nano_sources())
    for name in (NANO_BIN, NANO_SRC):
        require((folder / (name + ".sha256")).read_text() == f"{files[name]['sha256']}  {name}\n",
                f"{name}: NanoKVM checksum mismatch")
    with zipfile.ZipFile(folder / VIEWER) as z:
        require(sorted(z.namelist()) == ["LICENSE.txt", "THIRD-PARTY-NOTICES.txt", "VeinViewer.exe"] and
                z.testzip() is None, "Invalid standalone Windows viewer")
        viewer = z.read("VeinViewer.exe")
        check_windows_viewer(viewer)
        check_viewer_assets(VIEWER, viewer)
        notices = [ROOT / "THIRD-PARTY-NOTICES.md", *sorted((ROOT / "assets/fonts").glob("*-OFL.txt"))]
        require(z.read("LICENSE.txt").replace(b"\r\n", b"\n") == (ROOT / "LICENSE").read_bytes() and
                z.read("THIRD-PARTY-NOTICES.txt").replace(b"\r\n", b"\n") == b"".join(f.read_bytes() for f in notices),
                "Windows viewer licence or notices differ from the reviewed source")
    with (folder / WINDOWS).open("rb") as f:
        require(f.read(8) == bytes.fromhex("d0cf11e0a1b11ae1"), "Invalid Windows installer")
    if MAC in files:
        with (folder / MAC).open("rb") as f:
            f.seek(-512, 2)
            require(f.read(4) == b"koly", "Invalid Mac disk image")
    for template, filename, replacements in [
        ("tools/linux-setup.sh", "vein-setup.sh", {"DESKTOP": DESKTOP, "VM": VM, "ARCHIVE": PORTABLE}),
        ("servers/nanokvm/install.sh", "vein-nanokvm-setup.sh", {"SHA256": NANO_BIN}),
    ]:
        expected = (ROOT / template).read_text().replace("@VERSION@", VERSION)
        for key, name in replacements.items():
            expected = expected.replace(f"@{key}@", files[name]["sha256"])
        require((folder / filename).read_bytes() == expected.encode(), f"Wrong version, content or checksum: {filename}")


def metadata(folder, commit, write=False):
    """Only local candidates may omit the macOS package. Never include private IPA files."""
    require(re.fullmatch(r"\d+\.\d+\.\d+", VERSION), "Invalid VERSION")
    require(commit is None or re.fullmatch(r"[0-9a-f]{40}", commit), "Expected a full Git commit")
    paths = {f.name: f for f in folder.iterdir()}
    names = DOWNLOADS.copy()
    if commit is None and MAC not in paths:
        names.remove(MAC)
    require(not (paths.keys() - METADATA - names), f"Unexpected files: {sorted(paths.keys() - METADATA - names)}")
    require(not (names - paths.keys()), f"Missing downloads: {sorted(names - paths.keys())}")
    for name, path in paths.items():
        require(not path.is_symlink() and path.is_file() and path.stat().st_size, f"Invalid download: {name}")
    files = {name: {"sha256": digest(paths[name]), "size": paths[name].stat().st_size} for name in sorted(names)}
    check_packages(folder, files)
    data = {"version": VERSION, "commit": commit, "channel": "release" if commit else "candidate", "artifacts": files}
    manifest = (json.dumps(data, sort_keys=True, indent=2) + "\n").encode()
    sums = {name: item["sha256"] for name, item in files.items()}
    sums["release.json"] = hashlib.sha256(manifest).hexdigest()
    checksums = "".join(f"{sums[name]}  {name}\n" for name in sorted(sums)).encode()
    for name, content in (("release.json", manifest), ("SHA256SUMS.txt", checksums)):
        path = folder / name
        if write:
            path.write_bytes(content)
        require(path.read_bytes() == content, f"{name} does not match the checked packages and source")
    return hashlib.sha256(checksums).hexdigest()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("prepare", "verify"))
    parser.add_argument("directory", type=Path)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--candidate", action="store_true", help="Local preview; cannot be published")
    source.add_argument("--commit", help="Exact release source commit")
    args = parser.parse_args()
    try:
        sha = metadata(args.directory, args.commit, args.action == "prepare")
    except (ValueError, OSError, tarfile.TarError, zipfile.BadZipFile, subprocess.CalledProcessError) as e:
        parser.error(str(e))
    print(f"Verified Vein {VERSION} {'local candidate' if args.candidate else 'release'} · SHA256SUMS.txt: {sha}")
