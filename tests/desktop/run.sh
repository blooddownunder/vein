#!/bin/bash
# Exercise both packaged viewers and the desktop service with a real init,
# compositor and mDNS responder. The guest has no host NIC or shared folders.
set -euo pipefail
umask 022
cd "$(dirname "$0")/../.."
v=$(cat VERSION)
[[ $v =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && $(uname -sm) == 'Linux x86_64' ]]
[[ -w /dev/kvm ]] && grep -qw avx2 /proc/cpuinfo || { echo 'Requires KVM and AVX2.' >&2; exit 1; }
for tool in docker qemu-system-x86_64 mkfs.ext4 debugfs npm node; do command -v "$tool" >/dev/null; done
packages=${1:-build}
tmp=$(mktemp -d)
image=''
cid=''
cleanup() {
    if [[ -n $cid ]]; then docker rm "$cid" >/dev/null || true; fi
    if [[ -n $image ]]; then docker image rm "$image" >/dev/null || true; fi
    rm -rf -- "$tmp"
}
trap cleanup EXIT
mkdir "$tmp/fixture"
install -m 644 "$packages"/{vein-setup.sh,vein-remote_"$v"_amd64.deb,vein-"$v"-linux-x86_64.tar.gz} \
    tests/desktop/{guest.sh,check.cjs} VERSION tests/test_access.py tools/vein_support.py "$tmp/fixture"
cat >"$tmp/fixture/qr.py" <<'PY'
import sys
from test_access import read_qr
sys.stdout.write(read_qr(sys.stdin.read(), "."))
PY
npm install --no-fund --no-audit --ignore-scripts --prefix "$tmp/fixture" playwright-core@1.66.1
browsers=${PLAYWRIGHT_BROWSERS_PATH:-$HOME/.cache/ms-playwright}
revision() {
    node -p "require(process.argv[1]).browsers.find(b => b.name === process.argv[2]).revision" \
        "$tmp/fixture/node_modules/playwright-core/browsers.json" "$1"
}
chromium="$browsers/chromium_headless_shell-$(revision chromium-headless-shell)/chrome-headless-shell-linux64"
firefox="$browsers/firefox-$(revision firefox)/firefox"
if [[ ! -x $chromium/chrome-headless-shell || ! -x $firefox/firefox ]]; then
    echo 'Install the browsers first: npx playwright-core@1.66.1 install --only-shell chromium firefox' >&2
    exit 1
fi

# Export the filesystem directly into ext4. No mounting or host installation.
tag="vein-desktop-test:$(basename "$tmp" | tr 'A-Z' 'a-z')"
docker build -q --build-arg "VERSION=$v" -t "$tag" - <tests/desktop/Dockerfile
image=$tag
cid=$(docker create --network none "$image")
docker cp "$cid:/test-kernel" "$tmp/linux"
docker cp "$cid:/test-initrd" "$tmp/initrd"
docker cp "$tmp/fixture/." "$cid:/opt/test"
docker cp "$chromium" "$cid:/opt/test/chromium"
docker cp "$firefox" "$cid:/opt/test/firefox"
cd "$tmp"
truncate -s 4G root.img
docker export "$cid" | mkfs.ext4 -q -F -d - root.img
docker rm "$cid" >/dev/null
cid=
echo office-desk >hostname
printf '%s\n' '127.0.0.1 localhost office-desk' '::1 localhost' >hosts
debugfs -w -f - root.img <<'EOF' >/dev/null 2>&1
rm /.dockerenv
rm /etc/hostname
write hostname /etc/hostname
rm /etc/hosts
write hosts /etc/hosts
set_inode_field /etc/hosts uid 0
set_inode_field /etc/hosts gid 0
set_inode_field /etc/hostname uid 0
set_inode_field /etc/hostname gid 0
EOF
debugfs -R 'cat /etc/hosts' root.img 2>/dev/null | cmp - hosts
debugfs -R 'cat /etc/hostname' root.img 2>/dev/null | cmp - hostname
for family in ipv4 ipv6 dual; do
    result=0
    timeout -k 4 195 qemu-system-x86_64 -nodefaults -no-user-config -machine q35,accel=kvm -cpu host \
        -nic none -serial stdio -monitor none -display none -smp 4 -m 4096 -no-reboot \
        -kernel linux -initrd initrd -snapshot -drive file=root.img,format=raw,if=virtio \
        -append "root=/dev/vda rw console=ttyS0 quiet loglevel=3 panic=1 systemd.show_status=no systemd.mask=serial-getty@ttyS0.service vein.test=$family" \
        >guest.log 2>&1 || result=$?
    if (( result != 0 )) || ! grep -q 'Desktop preview workflow passed' guest.log; then
        sed -E 's/[0-9a-f]{64}/[redacted]/g; s/#[-_a-zA-Z0-9]{20,}/#[redacted]/g' guest.log | tail -60 >&2
        exit 1
    fi
    grep -aE 'Debian 13|discovery|QR confirmation|one click|passed' guest.log | sed -E 's/^.*bash\[[0-9]+\]: //'
done
