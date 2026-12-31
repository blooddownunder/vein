#!/bin/bash
# Test the packaged Linux viewer against the NanoKVM source shipped with it.
# Only a loopback display and synthetic HDMI frames are used.
set -euo pipefail
cd "$(dirname "$0")/../.."
files=$(realpath "${1:?Pass a folder containing the Linux and NanoKVM source archives}")
v=$(cat VERSION)
linux=vein-$v-linux-x86_64
source=vein-nanokvm-2.5.4-source
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
(cd "$files" && sha256sum -c "$source.tar.gz.sha256")
tar -C "$tmp" -xzf "$files/$linux.tar.gz" "$linux/vein-viewer"
tar -C "$tmp" -xzf "$files/$source.tar.gz" --strip-components=1 \
    "$source/go" "$source/NanoKVM/"{server,scripts,support/sg2002/vein,VEIN_VERSION}
export VEIN_VIEWER="$tmp/$linux/vein-viewer" VEIN_HDMI_TEST="$PWD/tests/hdmi/viewer.cjs"
test "$("$VEIN_VIEWER" --version)" = "$v"
test "$(cat "$tmp/NanoKVM/VEIN_VERSION")" = "$v"
mv "$tmp/go" "$tmp/NanoKVM/server/vendor"
cp tests/hdmi/browser_test.go "$tmp/NanoKVM/server/service/vein/"
cd "$tmp/NanoKVM"
bash scripts/vein-core.sh host
# One independent picture, then predicted pictures. The upper-left square
# switches from red to blue without a second keyframe.
ffmpeg -nostdin -loglevel error -f lavfi -i testsrc2=size=640x360:rate=30 -frames:v 30 \
    -vf "drawbox=w=96:h=96:color=red:t=fill,drawbox=w=96:h=96:color=blue:t=fill:enable='gte(n,12)'" \
    -c:v libx265 -preset ultrafast -tune zerolatency \
    -x265-params 'pools=none:frame-threads=1:log-level=error:repeat-headers=1:aud=1:bframes=0:keyint=60:scenecut=0' \
    -f hevc "$tmp/pictures.hevc"
cd server
VEIN_PICTURES="$tmp/pictures.hevc" GOPROXY=off go test -mod=vendor -tags vein \
    -count=1 -run '^TestBrowserHDMI$' -timeout 90s -v ./service/vein
