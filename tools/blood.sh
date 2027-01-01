#!/bin/bash
# Pinned compiler for the Linux and Apple runners. Never alter a user's PATH
# or compiler installation outside the current GitHub Actions job.
set -euo pipefail
v=0.0.30
case $(uname -sm) in
    "Darwin arm64") platform=macos-arm64; sha=302e8fa1c7cdf15822870f8c4577eb7fd1f4796f06beedba6f545f2ac55007ed ;;
    "Linux x86_64") platform=linux-x86_64; sha=634709a5df3dcea0b6922ad6d48c426cfe92987f1457c4a13e678ab4915cf1ab ;;
    *) echo "Use a Linux x64 or Apple silicon runner." >&2; exit 1 ;;
esac
dir=${1:?Supply a new compiler directory}
mkdir "$dir"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
file=blood-$v-$platform.tar.gz
if [[ -n ${BLOOD_SEED_ARCHIVE:-} ]]; then
    archive=$BLOOD_SEED_ARCHIVE
else
    archive=$tmp/$file
    curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' \
        "https://github.com/anomalyco/blood/releases/download/v$v/$file" -o "$archive"
fi
if command -v sha256sum >/dev/null; then sum=$(sha256sum "$archive"); else sum=$(shasum -a 256 "$archive"); fi
[[ ${sum%% *} == "$sha" ]] || { echo "Wrong Blood distribution checksum." >&2; exit 1; }
tar -xzf "$archive" -C "$dir"
BLOOD_TOOLCHAIN=local "$dir/blood" --version
if [[ -n ${GITHUB_PATH:-} ]]; then (cd "$dir" && pwd) >> "$GITHUB_PATH"; fi
