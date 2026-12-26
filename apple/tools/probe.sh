#!/bin/zsh
# On the Mac: builds build/probe from the app's own client code.
set -eu
cd "${0:h}/../.."
mkdir -p build/probe.o && cd build/probe.o
clang -O2 -Wall -Wextra -I../../apple/lib -I../../libs/client -I../../libs/common -c ../../libs/client/*.c
swiftc -O -import-objc-header ../../libs/apple/Bridging.h -I../../libs/client -I../../libs/common -c ../../libs/client/Crypto.swift ../../apple/tools/main.swift -module-name probe
swiftc *.o ../libvein_core.a -framework VideoToolbox -framework CoreMedia -framework CoreVideo -o ../probe
