#!/usr/bin/env python3
"""Make a local, source-only Apple download without copying the developer's project directory."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import stat
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


ROOT = Path(__file__).resolve().parents[1]

# The preview can be built from a working tree containing unpublished changes.
# List the inputs explicitly, including resources, so local.env, profiles,
# generated projects, personal files and compiler caches never get swept up.
INPUTS = {
    "": "LICENSE THIRD-PARTY-NOTICES.md VERSION build.sh",
    "tools": "blood.sh",
    "apple": "README.md build.sh package.sh quickstart.sh project.yml icon.swift check_bundle.py",
    "assets/fonts": "Anton-Regular.ttf Anton-OFL.txt OpenMono-Bold.ttf OpenMono-Medium.ttf OpenMonoKinky-Regular.ttf OpenMono-OFL.txt",
    "clients/ios": "PrivacyInfo.xcprivacy RemoteView.swift Scan.swift SessionScreen.swift VeinApp.swift UITests/SessionTests.swift",
    "clients/macos": "MacApp.swift MacClipboard.swift MacKeys.swift MacView.swift Snapshot.swift",
    "libs/apple": """Blood.metal BloodSession.swift BloodTheme.swift Bridging.h Connection.swift ConnectionStore.swift
                     Hud.swift Invitation.swift KeyMap.swift Nearby.swift RemoteSession.swift Renderer.swift Shaders.metal SoundPlayer.swift
                     Resources/Licenses.txt Resources/keys.json Resources/shortcuts.json""",
    "libs/client": "Crypto.swift Decode.c Decode.h Sound.c Sound.h VeinCore.c VeinCore.h",
    "libs/codec": "exports.blood lib.blood lib_tests.blood package.blood",
    "libs/common": "clip.h crypt.h input_queue.h keymap.h seal.h seal_sys.c udp_client.h wire.h",
    "libs/server": "cursor.h devices.c devices.h nv12.c nv12.h plat.c plat.h server.c server.h videnc.h videnc_none.c videnc_vt.c",
    "servers/macos": "clip.m input.m mac.h mac_clip.h mac_input.h screen.h screen.m share.m",
    "servers/macos/app": "Bridging.h Look.swift Net.swift PairSheet.swift ServerApp.swift ServerWindow.swift",
    "tests": "Invite.swift access.c display.c simulator.py",
}


def sources():
    paths = {Path(folder) / name for folder, names in INPUTS.items() for name in names.split()}
    for platform in ("ios", "macos"):
        assets = Path("clients") / platform / "Assets.xcassets"
        icons = assets / "AppIcon.appiconset"
        paths.update([assets / "Contents.json", assets / "AccentColor.colorset/Contents.json", icons / "Contents.json"])
        if platform == "ios":
            paths.update([icons / "icon.png", assets / "Ground.colorset/Contents.json"])
        else:
            paths.update(icons / f"icon-{size}@{scale}.png" for size in (16, 32, 128, 256, 512) for scale in (1, 2))
    return sorted(paths)


def make_archive(directory, root=ROOT):
    root = root.resolve()
    paths = sources()
    for path in paths:
        file = root / path
        if file.resolve() != file or not file.is_file() or not file.stat().st_size:
            raise ValueError(f"Missing or linked Apple source: {path}")
    version = (root / "VERSION").read_text().strip()
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
        raise ValueError("Invalid Vein version")
    directory.mkdir(parents=True, exist_ok=True)
    archive = directory / f"vein-{version}-apple-source.zip"
    # Fixed timestamps, paths and modes. Never write local filesystem metadata.
    with ZipFile(archive, "x") as out:
        for path in paths:
            member = ZipInfo(f"{archive.stem}/{path.as_posix()}")
            member.create_system = 3
            mode = 0o755 if path.suffix == ".sh" else 0o644
            member.external_attr = (stat.S_IFREG | mode) << 16
            out.writestr(member, (root / path).read_bytes(), compress_type=ZIP_DEFLATED)
    with ZipFile(archive) as saved:
        for path in paths:
            if saved.read(f"{archive.stem}/{path.as_posix()}") != (root / path).read_bytes():
                raise ValueError(f"Source changed while packaging: {path}")
    return archive


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    file = make_archive(parser.parse_args().directory)
    print(f"{sha256(file.read_bytes()).hexdigest()}  {file.name}")
