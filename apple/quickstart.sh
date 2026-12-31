#!/bin/bash
# Local builds from a checkout or the Apple source ZIP. Mac builds use
# ad hoc signing. Xcode handles personal iPhone signing.
set -euo pipefail
cd "$(dirname "$0")/.."
fail() { echo "$*" >&2; exit 1; }
if [[ $# != 1 || ( $1 != mac && $1 != iphone ) ]]; then
    echo "Usage: bash apple/quickstart.sh mac|iphone" >&2
    exit 2
fi
[[ $(uname -sm) == "Darwin arm64" ]] || fail "Use an Apple silicon Mac with Xcode 26 or newer."
xcode=$(xcodebuild -version 2>/dev/null) || fail "Install Xcode 26 or newer, open it once and select its command line tools."
[[ $xcode =~ ^Xcode[[:space:]]+([0-9]+) && ${BASH_REMATCH[1]} -ge 26 ]] || fail "Select Xcode 26 or newer."
command -v xcodegen >/dev/null || fail "Install XcodeGen (brew install xcodegen), then retry."
xcrun metal --version >/dev/null 2>&1 || fail "Install the Metal tools: xcodebuild -downloadComponent MetalToolchain"
if [[ $1 == iphone ]]; then
    for sdk in iphoneos iphonesimulator; do
        xcrun --sdk "$sdk" --show-sdk-path >/dev/null 2>&1 || fail "Add iOS platform support in Xcode → Settings → Components."
    done
fi

# A local checkout may contain personal development settings. Never copy
# them into a preview build, or replace the developer's installed compiler.
export BLOOD_TOOLCHAIN=local VEIN_DISTRIBUTION=1 VEIN_TEAM=
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if [[ $(blood --version 2>/dev/null || true) != "blood 0.0.27 "* ]]; then
    echo "Preparing a temporary, checksum-verified copy of Blood 0.0.27."
    GITHUB_PATH='' tools/blood.sh "$tmp/blood"
    export PATH="$tmp/blood:$PATH"
fi
if [[ $1 == mac ]]; then
    apple/package.sh mac
    echo "Open the local disk image in build/. Drag Vein and, if you want to share a screen, Vein Server into Applications."
else
    ./build.sh ios
    apple/build.sh project
    echo "In Xcode select the Vein scheme and your iPhone. In Signing & Capabilities, choose your team and a unique bundle ID, then run."
    open apple/Vein.xcodeproj
fi
