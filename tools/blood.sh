#!/bin/bash
# Pinned compiler for the Linux and Apple runners. Never alter a user's PATH
# or compiler installation outside the current GitHub Actions job.
set -euo pipefail
v=0.0.27
case $(uname -sm) in
    "Darwin arm64") platform=macos-arm64; sha=cc95dee3f8a31e936fe7514a99278d6b0498cbb72079a117b37cb08515e1ce2a ;;
    "Linux x86_64") platform=linux-x86_64; sha=cf8ed8424b7a6bf28425c3464ba9f4d4c005bd0a3c424a14df612ece0e28878a ;;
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
