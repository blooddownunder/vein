#!/bin/bash
# Linux x86-64 host. Build and verify locally; never contact a device.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
out=$root/build/vein
builder=ghcr.io/sipeed/nanokvm-builder@sha256:62eaceeb289a33c1ee4a1e8c53984745fb93df7a94d9b0d6c91e08103d5ab81e
: "${VEIN_SRC:?Run ./build.sh nanokvm in the Vein repository}"
export BLOOD_JOBS=${BLOOD_JOBS:-8}
export LLVM_OBJCOPY=${LLVM_OBJCOPY:-llvm-objcopy-21}
qemu=${QEMU_RISCV64:-qemu-riscv64}
for cmd in docker "$qemu" "$LLVM_OBJCOPY" clang cc go ffmpeg readelf node pnpm busybox python3; do
    command -v "$cmd" >/dev/null || { echo "Missing $cmd" >&2; exit 1; }
done
test -f "$VEIN_SRC/libs/client/VeinCore.c"
test -f "$BLOOD_SRC/compiler/codegen/target_profile.blood"
mkdir -p "$out"/{lib,toolchain}

# The release bootstraps the patched compiler. Only the latter builds RV64.
version=0.0.30
seed_name=blood-$version-linux-x86_64.tar.gz
archive=${BLOOD_SEED_ARCHIVE:-$VEIN_SRC/build/nanokvm/$seed_name}
if [[ ! -f $archive && -z ${BLOOD_SEED_ARCHIVE:-} ]]; then
    curl -fL --retry 2 "https://github.com/anomalyco/blood/releases/download/v$version/$seed_name" \
        -o "$archive.part"
    mv "$archive.part" "$archive"
fi
printf '%s  %s\n' 634709a5df3dcea0b6922ad6d48c426cfe92987f1457c4a13e678ab4915cf1ab "$archive" | sha256sum -c -
seed=$(mktemp -d "$out/seed.XXXXXXXX")
trap 'rm -rf "$seed"' EXIT
tar -xzf "$archive" -C "$seed"
unset BLOOD_DB BLOOD_VERIFY
export BLOOD_TOOLCHAIN=local
export BLOOD=$out/toolchain/blood
export BLOOD_STD_STORE=$out/toolchain/std-store
(
    cd "$BLOOD_SRC"
    env -u BLOOD_STD_STORE "$seed/blood" load .
    env -u BLOOD_STD_STORE "$seed/blood" build --dev blood.drive.main -o "$BLOOD"
    BLOOD_STD_STORE=0 "$BLOOD" build --std-store "$seed/rv-std"
    rm -rf "$BLOOD_STD_STORE"
    mv "$seed/rv-std" "$BLOOD_STD_STORE"
)
BLOOD_VERIFY=1 bash scripts/vein-core.sh host
BLOOD_VERIFY=1 bash scripts/vein-core.sh riscv64
(
    cd server
    go mod download
    go mod verify
    go test -count=1 -tags vein ./authn ./service/auth ./middleware ./webcache \
        ./service/vein ./service/hid ./service/inputcontrol ./service/vm/hdmi_state
)
bash scripts/vein-interop.sh
bash scripts/vein-web.sh

# Send only the tracked SDK inputs. The SDK owner (1001) is often different
# from the build user and must not need access to the host's private checkout.
git archive "$(git write-tree)" scripts/vein-vision.sh support/sg2002/{additional,build,kvm_vision_test} server/dl_lib |
    docker run --rm -i --network=none -u 1001:1001 --entrypoint bash "$builder" \
    -ec 'cd /tmp; tar -xf -; bash scripts/vein-vision.sh' > "$out/vision.tar" 2> "$out/vision.log" || {
    tail -60 "$out/vision.log" >&2
    exit 1
}
tar -xf "$out/vision.tar" -C "$out/lib" libkvm.so libkvm_mmf.so
mkdir -p "$out/go-cache"
docker run --rm --network=none -u "$(id -u):$(id -g)" -v "$root:/src:ro" -v "$out:/src/build/vein" \
    -v "$(go env GOMODCACHE):/go/pkg/mod:ro" \
    -e GOPATH=/go -e GOPROXY=off -e HOME=/tmp -e GOCACHE=/src/build/vein/go-cache \
    --entrypoint bash "$builder" /src/scripts/vein-server.sh

for cpu in rv64,v=false thead-c906,zfa=false; do
    "$qemu" -cpu "$cpu" "$out/native/riscv64/smoke" | cmp "$out/native/host.bin" -
done
emulate=("$qemu" -cpu thead-c906,zfa=false -L "$out/qemu" -E GOMAXPROCS=2
    -E "LD_LIBRARY_PATH=$out/qemu/lib:$out/lib:$root/server/dl_lib")
for suite in ws hid vein; do
    VEIN_INTEROP="$out" "${emulate[@]}" "$out/$suite.test" -test.v -test.timeout=90s \
        > "$out/$suite.log" 2>&1 || { cat "$out/$suite.log" >&2; exit 1; }
    echo "C906: $suite passed"
done
grep -F 'VeinCore requested an IDR' "$out/vein.log"
ffmpeg -nostdin -loglevel error -xerror -i "$out/received.hevc" -f null -
rc=0
timeout 20 "${emulate[@]}" -strace "$out/NanoKVM-Server" vein-pair >"$out/pair.log" 2>&1 || rc=$?
[[ $rc == 1 ]]
grep -F 'usage: NanoKVM-Server vein-pair USER LAN_IP' "$out/pair.log" >/dev/null
if grep -q '/dev/i2c' "$out/pair.log"; then
    echo "Pairing unexpectedly opened the HDMI bus" >&2
    exit 1
fi
bash scripts/vein-source.sh
bash scripts/vein-package.sh
