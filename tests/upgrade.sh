#!/bin/bash
# Connect the published 0.1.1 client and server to the new Linux package.
# All applications run unprivileged, on a synthetic desktop with only loopback.
set -euo pipefail
umask 022
cd "$(dirname "$0")/.."
v=$(cat VERSION)
packages=${1:-build}
old=vein-0.1.1-linux-x86_64.tar.gz
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
chmod 755 "$tmp"
if [[ -n ${2:-} ]]; then
    cp "$2" "$tmp/$old"
else
    curl -fsSL --retry 2 --proto '=https' --proto-redir '=https' \
        "https://github.com/blooddownunder/vein/releases/download/v0.1.1/$old" -o "$tmp/$old"
fi
echo "9e4442ff618c6171481f23b0eeb1a9ee062b4e18e695df79d85769dbbd15da31  $tmp/$old" | sha256sum -c -
mkdir "$tmp/old" "$tmp/new"
tar -xzf "$tmp/$old" --strip-components=1 -C "$tmp/old"
tar -xzf "$packages/vein-$v-linux-x86_64.tar.gz" --strip-components=1 -C "$tmp/new"
install -m 644 tests/upgrade.py "$tmp/"
image=$(docker build -q - <<'DOCKER'
FROM ubuntu:26.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    sway swaybg grim libssl3t64 libsystemd0 libsdl2-2.0-0 libei1 libpipewire-0.3-0t64 python3-websockets \
    >/dev/null && rm -rf /var/lib/apt/lists/*
DOCKER
)
docker run --rm --network none --hostname vein-upgrade --user 1000:1000 \
    -v "$tmp:/packages:ro" -w /home/ubuntu -e VERSION="$v" \
    -e WLR_BACKENDS=headless -e WLR_HEADLESS_OUTPUTS=1 -e WLR_RENDERER=pixman \
    -e SDL_VIDEODRIVER=dummy -e HOME=/home/ubuntu -e XDG_RUNTIME_DIR=/home/ubuntu/runtime \
    "$image" timeout -k 5 60 python3 -Bu /packages/upgrade.py
