#!/bin/sh
# Builds into build/. usage: build.sh [codec|qemu|linux|cli|drive|access|ios|web|nanokvm|all]
#   codec   the tile codec (needs Blood)
#   qemu    veind, the server for QEMU VMs (Linux)
#   linux   vein-server, which shares the Linux desktop it runs on
#   cli     vein, the command-line client (Linux or Mac)
#   drive   the scripted test client
#   access  isolated test server and client for pairing and sharing (Linux)
#   ios     the codec for the iPhone and its simulator, into apple/lib/ (on a Mac)
#   web     the browser viewer and local helper (Go and wasm-ld)
#   nanokvm build and check the NanoKVM 2.5.4 server (Linux x86-64, Docker)
#   all     codec, cli and, on Linux, qemu
# The Apple apps: apple/build.sh. The Windows programs: tools/windows/.
set -eu
cd "$(dirname "$0")"
mkdir -p build
what=${1:-all}
case $what in
    help|--help|-h) sed -n '2,13p' "$0"; exit 0 ;;
    web) exec ./clients/web/build.sh ;;
    nanokvm) exec ./servers/nanokvm/build.sh ;;
    codec|qemu|linux|cli|drive|ios|access|all) ;;
    *) sed -n '2,13p' "$0" >&2; exit 2 ;;
esac
want() { [ "$what" = "$1" ] || { [ "$what" = all ] && [ "${2:-}" = all ]; }; }
CC=${CC:-cc} os=$(uname)
CFLAGS="-std=gnu11 -O2 -Wall -Wextra -Ibuild -Ilibs/common -Ilibs/server -Ithird_party"
CFLAGS="$CFLAGS -DVEIN_RELEASE=\"$(cat VERSION)\""
server="libs/server/server.c libs/server/devices.c libs/server/host.c libs/server/plat.c third_party/qrcodegen/qrcodegen.c"
video="libs/server/videnc.c libs/server/nv12.c"
if want codec all; then
    so=so; [ "$os" = Darwin ] && so=dylib
    (
        cd libs/codec
        blood build vein --emit staticlib --opt 3 -o ../../build/libvein_core.a
        blood build vein --emit cdylib --opt 3 --emit-header ../../build/vein_core.h -o "../../build/libvein_core.$so"
    )
fi
if want ios; then
    mkdir -p apple/lib
    (
        cd libs/codec
        blood build vein --target ios-arm64 --emit staticlib --opt 3 --emit-header ../../apple/lib/vein_core.h -o ../../apple/lib/libvein_core-ios.a
        blood build vein --target ios-sim-arm64 --emit staticlib --opt 3 -o ../../apple/lib/libvein_core-sim.a
    )
fi
if want qemu || { want qemu all && [ "$os" = Linux ]; }; then
    $CC $CFLAGS servers/qemu/*.c $server $video libs/common/seal.c build/libvein_core.a \
        -lcrypto -lm -lpthread -ldl -o build/veind
fi
if want linux; then
    P=build/protocols; mkdir -p $P; code=
    for x in third_party/wayland-protocols/*.xml; do
        n=$P/$(basename "$x" .xml)
        # Older scanners reject this documentation marker. Keep the vendored
        # XML intact and feed them the same requests, events and versions.
        if grep -q ' frozen="true"' "$x"; then
            sed 's/ frozen="true"//g' "$x" > "$n.xml"
            x=$n.xml
        fi
        wayland-scanner client-header "$x" "$n.h"; wayland-scanner private-code "$x" "$n.c"; code="$code $n.c"
    done
    deps="wayland-client xkbcommon libpipewire-0.3 libsystemd libcrypto"; ei=
    pkg-config --exists libei-1.0 && deps="$deps libei-1.0" ei=-DHAVE_EI   # else GNOME and KDE take input the slower way
    $CC $CFLAGS $ei -Wno-missing-field-initializers -I$P $(pkg-config --cflags $deps) servers/linux/*.c $server $video libs/common/seal.c \
        $code build/libvein_core.a $(pkg-config --libs $deps) -lm -lpthread -ldl -o build/vein-server
    install -m755 servers/linux/vein-setup build/vein-setup
    install -m644 tools/vein_support.py build/vein_support.py
fi
if want cli all; then
    $CC $CFLAGS -Itests $(pkg-config --cflags libcrypto sdl2) clients/cli/client.c libs/server/plat.c libs/common/seal.c build/libvein_core.a \
        $(pkg-config --libs libcrypto sdl2) -lm -lpthread -o build/vein
fi
if want drive; then
    # VeinCore.c has the clock that plat.c has on the server.
    $CC -std=gnu11 -D_GNU_SOURCE -O2 -Wall -Itests/shim -Ilibs/client -Ilibs/common -Ibuild tests/drive.c libs/client/VeinCore.c libs/client/Sound.c \
        libs/common/crypt_ossl.c libs/common/seal.c build/libvein_core.a -lcrypto -lm -lpthread -ldl -o build/drive
fi
if want access; then
    $CC $CFLAGS tests/input.c -o build/test-input
    $CC $CFLAGS -Itests/shim -Ilibs/client tests/sound.c libs/client/Sound.c -lm -lpthread -o build/test-sound
    $CC $CFLAGS tests/display.c libs/server/server.c libs/server/devices.c libs/server/plat.c libs/server/nv12.c libs/server/videnc_none.c libs/common/seal.c \
        build/libvein_core.a -lcrypto -lm -lpthread -ldl -o build/test-display
    $CC $CFLAGS -Dnow_us=plat_test_now -c libs/server/plat.c -o build/test-plat.o
    $CC $CFLAGS -D_GNU_SOURCE -Itests/shim -Ilibs/client tests/access.c tests/shim/decoder.c libs/client/VeinCore.c libs/client/Sound.c \
        libs/server/devices.c libs/common/crypt_ossl.c libs/common/seal.c build/test-plat.o build/libvein_core.a \
        -Wl,--wrap=getaddrinfo -lcrypto -lm -lpthread -ldl -o build/test-access
    $CC $CFLAGS -D_GNU_SOURCE -Itests/shim -Ilibs/client tests/video.c libs/client/Sound.c \
        libs/common/crypt_ossl.c libs/common/seal.c build/libvein_core.a -lcrypto -lm -lpthread -ldl -o build/test-video
fi
