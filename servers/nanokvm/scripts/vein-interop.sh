#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
out=$root/build/vein
mkdir -p "$out"
cd "$VEIN_SRC"
codec=$out/client
mkdir -p "$codec"
(
    cd libs/codec
    "${BLOOD:-blood}" build vein --emit staticlib --opt 3 --emit-header "$codec/vein_core.h" \
        -o "$codec/libvein_core.a"
)
cc -std=gnu11 -D_GNU_SOURCE -O2 -Wall -Itests/shim -Ilibs/client -Ilibs/common -I"$codec" \
    "$root/scripts/vein-client.c" libs/client/VeinCore.c libs/client/Sound.c \
    libs/common/crypt_ossl.c libs/common/seal.c "$codec/libvein_core.a" \
    -lcrypto -lm -lpthread -ldl -o "$out/vein-client"
ffmpeg -nostdin -loglevel error -f lavfi -i testsrc2=size=640x360:rate=30 -frames:v 2 \
    -c:v libx265 -x265-params 'pools=2:log-level=error:repeat-headers=1:aud=1:bframes=0:scenecut=0' \
    -f hevc -y "$out/input.hevc"
cd "$root/server"
VEIN_INTEROP="$out" go test -count=1 -tags vein ./service/vein -run TestAppCore -v
ffmpeg -nostdin -loglevel error -xerror -i "$out/received.hevc" -f null -
