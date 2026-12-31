"""Check the distribution settings and runtime resources in a built Apple app."""
from pathlib import Path
import plistlib
import sys


IPHONE = "co.upcastr.vein"
ROOT = Path(__file__).resolve().parents[1]
PRIVACY = ROOT / "clients/ios/PrivacyInfo.xcprivacy"
ASSETS = ROOT / "libs/apple/Resources"
FONTS = ROOT / "assets/fonts"


def check(info, identifier, version, build):
    data = plistlib.loads(info.read_bytes())
    program = "Vein Server" if identifier == IPHONE + ".server" else "Vein"
    expected = {"CFBundleIdentifier": identifier, "CFBundleShortVersionString": version,
                "CFBundleVersion": build, "CFBundleExecutable": program,
                "NSBonjourServices": ["_vein._udp"]}
    # The viewer treats an omitted preset and an empty string identically.
    # A distribution build must never carry a developer's computer details.
    for key in ("VeinHost", "VeinName"):
        if data.get(key, "") != "":
            raise ValueError(f"Unexpected {key} in {info}")
    if identifier != IPHONE + ".server":
        urls = data.get("CFBundleURLTypes")
        if (not isinstance(urls, list) or len(urls) != 1 or not isinstance(urls[0], dict)
                or urls[0].get("CFBundleURLSchemes") != ["vein"]):
            raise ValueError("Missing Vein pairing URL scheme")
    for key, value in expected.items():
        if data.get(key) != value:
            raise ValueError(f"Unexpected {key} in {info}")
    for key in ["NSLocalNetworkUsageDescription"] + (["NSCameraUsageDescription"] if identifier == IPHONE else []):
        if not isinstance(data.get(key), str) or not data[key].strip():
            raise ValueError(f"Missing {key} in {info}")
    if identifier == IPHONE:
        # Xcode can convert XML plists to binary. Preserve types when comparing:
        # a privacy boolean and an integer with the same value are different.
        bundled = plistlib.loads(info.with_name(PRIVACY.name).read_bytes())
        if plistlib.dumps(bundled) != plistlib.dumps(plistlib.loads(PRIVACY.read_bytes())):
            raise ValueError("Unexpected iPhone privacy manifest")


def check_resources(info, identifier):
    # The UI can still launch with a blank display or broken typing if the
    # target omitted shaders or keyboard maps. Inspect the actual app layout.
    resources = info.parent if identifier == IPHONE else info.parent / "Resources"
    metal = resources / "default.metallib"
    if not metal.is_file() or not metal.stat().st_size:
        raise ValueError(f"Missing compiled Metal shaders: {metal}")
    files = [ASSETS / "Licenses.txt", *FONTS.glob("*.ttf"), *FONTS.glob("*-OFL.txt")]
    if identifier != IPHONE + ".server":
        files.extend([ASSETS / "keys.json", ASSETS / "shortcuts.json"])
    for source in files:
        asset = resources / source.name
        if not asset.is_file() or asset.read_bytes() != source.read_bytes():
            raise ValueError(f"Missing or changed app resource: {asset}")


if __name__ == "__main__":
    try:
        info = Path(sys.argv[1])
        check(info, *sys.argv[2:])
        check_resources(info, sys.argv[2])
    except (OSError, ValueError, plistlib.InvalidFileException) as err:
        sys.exit(str(err))
