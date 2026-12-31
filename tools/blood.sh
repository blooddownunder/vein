#!/bin/bash
# Pinned compiler for the Linux and Apple runners. Never alter a user's PATH
# or compiler installation outside the current GitHub Actions job.
set -euo pipefail
v=0.0.29
case $(uname -sm) in
    "Darwin arm64") platform=macos-arm64; sha=f9d08c66232ecf20ac9b57653e9556fd1f21e956e72cae2ba7cf829e303e7e86 ;;
    "Linux x86_64") platform=linux-x86_64; sha=9b79537d6096747979ea1d63d92a14aacd4a041ab8e1b4c6e8e74329ab421083 ;;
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
