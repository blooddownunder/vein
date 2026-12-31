#!/bin/bash
# Inside the Sipeed builder with /src mounted and modules pre-fetched.
set -euo pipefail
cd /src/server
export GOOS=linux GOARCH=riscv64 CGO_ENABLED=1 GOEXPERIMENT=boringcrypto
export CC=riscv64-unknown-linux-musl-gcc
export CGO_CFLAGS="-march=rv64gc -mcmodel=medany -mabi=lp64d"
out=/src/build/vein
rv=$out/native/riscv64
"$CC" -O2 -static -march=rv64gc -mabi=lp64d -I"$rv" -I../support/sg2002/vein \
    ../scripts/vein-smoke.c service/vein/native.c "$rv/libnano-sdk.a" \
    -lm -lpthread -ldl -o "$rv/smoke"

# Resolve dependencies from the new capture build before the stock SDK libs.
export CGO_LDFLAGS="-Wl,-rpath-link,$out/lib:/src/server/dl_lib"
go build -trimpath -buildvcs=false -tags vein -ldflags "-s -w -X NanoKVM-Server/service/vein.release=$(cat ../VEIN_VERSION) -extldflags=-Wl,-rpath,\$ORIGIN/dl_lib" \
    -o "$out/NanoKVM-Server" .
go test -c -trimpath -buildvcs=false -tags vein -ldflags '-s -w' \
    -o "$out/" ./service/ws ./service/hid ./service/vein

# Minimal user-mode QEMU sysroot. These are already on the device.
sysroot=$("$CC" -print-sysroot)
mkdir -p "$out/qemu/lib"
cp -L "$sysroot/usr/lib64xthead/lp64d/libc.so" \
    "$sysroot"/lib64xthead/lp64d/{libatomic.so.1,libgcc_s.so.1,libstdc++.so.6} "$out/qemu/lib/"
ln -sfn libc.so "$out/qemu/lib/ld-musl-riscv64xthead.so.1"
