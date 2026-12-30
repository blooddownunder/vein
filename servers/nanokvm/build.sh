#!/bin/bash
# Prepare clean, pinned upstream trees. Nothing from a local NanoKVM or Blood
# checkout (including untracked files and device settings) enters the build.
set -euo pipefail
cd "$(dirname "$0")/../.."
export VEIN_SRC=$PWD
here=$PWD/servers/nanokvm
out=$PWD/build/nanokvm
mkdir -p "$out"
work=$(mktemp -d "$out/work.XXXXXXXX")
trap 'rm -rf "$work"' EXIT

fetch() {
    local repo=$1 rev=$2 dir=$3 patch=$4
    git init -q "$dir"
    git -C "$dir" fetch -q --depth=1 --no-tags "https://github.com/$repo.git" "$rev"
    git -C "$dir" checkout -q --detach "$rev"
    git -C "$dir" apply --index "$here/patches/$patch.patch"
}
export BLOOD_SRC=$work/blood
kvm=$work/NanoKVM
fetch anomalyco/blood 5e39bf1df33b6f948a10ad29dc8060682bf0233d "$BLOOD_SRC" blood-0.0.26-rv64
fetch sipeed/NanoKVM d8553cf40b476c7d1b3398dbd2a9ccc21cc07cec "$kvm" nanokvm-2.5.4
cmp "$here/LICENSE-NanoKVM" "$kvm/LICENSE"

# Copy only the overlay. The Go build and the SDK both use the same C ABI.
(
    cd "$here"
    cp --parents scripts/vein-*.{sh,c,cpp} server/*.go server/{common,router,service/vein}/*.go \
        web/src/api/vein.ts web/src/pages/desktop/menu/settings/vein/index.tsx "$kvm/"
)
cp "$here/README.md" "$kvm/VEIN.md"
mkdir -p "$kvm/support/sg2002/vein"
cp libs/embedded/{*.blood,bridge.h} libs/common/wire.h "$kvm/support/sg2002/vein/"
cp libs/embedded/native.c "$kvm/server/service/vein/"
cd "$kvm"
git add -f VEIN.md scripts/vein-* server web support/sg2002/vein
bash scripts/vein-build.sh
bash scripts/vein-device-test.sh
bash scripts/vein-install-test.sh
cp build/vein/vein-nanokvm-2.5.4-{riscv64,source}.tar.gz{,.sha256} "$out/"
cd "$out"
sha256sum -c vein-nanokvm-2.5.4-{riscv64,source}.tar.gz.sha256
echo "Package and checksum: $out"
