#!/bin/bash
# Compare lossless tile codecs on Linux. Requires Blood 0.0.30, Clang and curl.
# CSV on stdout. Set CPU to pin the benchmark to a single logical CPU.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
rev=497dfba67762978c5995f04321147966bd6911fc # BloodDesk v3.4.1
for f in codec platform bench; do
    curl --retry 2 -fsSL "https://raw.githubusercontent.com/Dafenxz0/blooddesk/$rev/src/$f.blood" -o "$f.blood"
done
sha256sum -c - >&2 <<'EOF'
8d2f8cc78e05da7a0d8059b0d40b046b3966c9c651935c773a09fb50476a0b89  codec.blood
980f3322c2f1b2a53519226375c862fa0ecef284e296400b96c14643fc586d18  platform.blood
96bd096b91124be6f7a4fbf3dac13ef57373c07de40b6f76edd94cb38938fb28  bench.blood
EOF

# Only the lossless codec and synthetic painters are needed. Leave out JPEG,
# native screen capture, networking and the rest of the remote desktop app.
mkdir app vein
sed '/^\/\/\/ Encodes an RGBA frame as merged dirty-rectangle/,$d' codec.blood > app/codec.blood
sed -n '/^namespace /p; /^pub fn render_synthetic_desktop(/,/^}/p' platform.blood > app/platform.blood
sed -n '/^namespace /p; /^priv fn paint_heavy_scroll_viewport(/,/^}/p' bench.blood > app/scroll.blood
cp "$root/libs/codec/lib.blood" vein/
cp "$root/tests/bench/blooddesk.blood" "$root/tests/paint.h" app/
echo 'Workspace { members: ["vein", "app"] }' > workspace.blood
echo 'Package { name: "vein" }' > vein/package.blood
cat > app/package.blood <<'EOF'
Package {
    name: "blooddesk"
    deps: [Dep { name: "vein" }]
    ffi: Ffi {
        symbols: ["bench_paint"]
        links: [Link { target: "linux", c_sources: ["paint.c"], c_flags: ["-O2"] }]
    }
}
EOF
cat > app/paint.c <<'EOF'
#include "paint.h"
void bench_paint(uint8_t *dst, uint32_t w, uint32_t h, uint32_t scene, uint32_t f) {
    const char *names[] = {"rect", "text", "photo"};
    uint32_t *px = (uint32_t *)dst;
    paint(px, w, w, h, names[scene], f % BUFS);
    for (uint32_t i = 0; i < w*h; i++) px[i] |= 0xff000000;
}
EOF
blood build blooddesk.bench.main --opt 3 -o compare >&2
echo 'width,height,scene,codec,run,frame,encode_ns,decode_ns,payload_bytes'
if [[ -n ${CPU:-} ]]; then taskset -c "$CPU" ./compare; else ./compare; fi
