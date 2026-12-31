#!/bin/bash
set -euo pipefail
umask 022
cd "$(dirname "$0")/.."
root=$PWD
qr_src=$(cd server && go list -m -f '{{.Dir}}' github.com/skip2/go-qrcode)
cd build/vein
name=vein-nanokvm-2.5.4-riscv64
stage=$(mktemp -d "$PWD/stage.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT
dest=$stage/$name
mkdir -p "$dest/dl_lib"
export LC_ALL=C
for bin in NanoKVM-Server lib/libkvm.so lib/libkvm_mmf.so; do
    readelf -h "$bin" | grep -E 'Machine:.*RISC-V' >/dev/null
    readelf -h "$bin" | grep -F 'double-float ABI' >/dev/null
done
go version -m NanoKVM-Server | grep -F -- '-tags=vein' >/dev/null
grep -aFq '/api/vein/pairing' NanoKVM-Server || { echo "Missing Vein pairing UI" >&2; exit 1; }
grep -aFq '/api/vein/audio' NanoKVM-Server || { echo "Missing USB audio UI" >&2; exit 1; }
readelf -d NanoKVM-Server | grep -F '$ORIGIN/dl_lib' >/dev/null
readelf -Ws lib/libkvm.so | grep -E 'GLOBAL +DEFAULT +[0-9]+ kvmv_request_hevc_idr$' >/dev/null
install -m 755 NanoKVM-Server "$dest/"
install -m 755 lib/libkvm{,_mmf}.so "$dest/dl_lib/"
install -m 755 "$root/scripts/vein-install.sh" "$dest/install.sh"
install -m 644 "$root"/{VEIN.md,VEIN_VERSION,LICENSE} "$dest/"
install -m 644 "$VEIN_SRC/LICENSE" "$dest/LICENSE-Vein"
install -m 644 "$BLOOD_SRC/LICENSE" "$dest/LICENSE-Blood"
install -m 644 "$BLOOD_SRC/UNICODE-LICENSE.txt" "$BLOOD_SRC/THIRD-PARTY-NOTICES.md" DEPENDENCY-LICENSES.txt "$dest/"
install -m 644 "$qr_src/LICENSE" "$dest/LICENSE-go-qrcode"
(
    cd "$dest"
    sha256sum NanoKVM-Server dl_lib/libkvm.so dl_lib/libkvm_mmf.so > SHA256SUMS
)
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$stage" -cf - "$name" \
    | gzip -n > "$name.tar.gz.tmp"
mv "$name.tar.gz.tmp" "$name.tar.gz"
sha256sum "$name.tar.gz" | tee "$name.tar.gz.sha256"
