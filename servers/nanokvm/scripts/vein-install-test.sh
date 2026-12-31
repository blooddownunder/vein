#!/bin/bash
# Exercise the packaged BusyBox installer in a disposable filesystem. Mount
# only the release files and static BusyBox, read-only. No hardware access.
set -euo pipefail
cd "$(dirname "$0")/../build/vein"
name=vein-nanokvm-2.5.4-riscv64.tar.gz
builder=ghcr.io/sipeed/nanokvm-builder@sha256:62eaceeb289a33c1ee4a1e8c53984745fb93df7a94d9b0d6c91e08103d5ab81e
sha256sum -c "$name.sha256"
docker run -i --rm --network=none -u 0:0 \
    -v "$(command -v busybox):/bin/busybox:ro" -v "$PWD/$name:/bundle.tar.gz:ro" \
    --entrypoint /bin/busybox "$builder" sh -seu <<'TEST'
cd /root
gzip -dc /bundle.tar.gz | tar -xf -
cd vein-nanokvm-2.5.4-riscv64
sha256sum -c SHA256SUMS
server=/kvmapp/server
backup=/kvmapp/.vein-stock-2.5.4
mkdir -p "$server/dl_lib" /kvmapp/system/init.d /etc/kvm /run
for f in NanoKVM-Server dl_lib/libkvm.so dl_lib/libkvm_mmf.so; do
    echo "stock $f" > "$server/$f"
done
(cd "$server" && sha256sum NanoKVM-Server dl_lib/libkvm.so dl_lib/libkvm_mmf.so > /stock)
cat > /kvmapp/system/init.d/S95nanokvm <<'SERVICE'
#!/bin/busybox sh
set -eu
[ "$1" = restart ]
[ ! -e /proc/self/fd/8 ]
rm -rf /tmp/server
cp -r /kvmapp/server /tmp/
echo restart >> /run/restarts
if [ -e /run/fail-next ]; then
    rm /run/fail-next
    exit 1
fi
SERVICE
chmod +x /kvmapp/system/init.d/S95nanokvm
# Static BusyBox ash may resolve these applets before PATH.
cat > mocks <<'MOCK'
uname() { echo "${MACHINE:-riscv64}"; }
sleep() { :; }
sync() { :; }
pidof() {
    if [ "$1" = kvm_system ] && [ -e /run/missing ]; then
        rm /run/missing
        return 1
    fi
    return 0
}
MOCK
sed -i '1r mocks' install.sh
reject() {
    if busybox sh "$1" "$2" >/tmp/reject.log 2>&1; then
        echo "Expected rejection: $*" >&2
        exit 1
    fi
}
stock() {
    [ ! -e "$backup" ]
    (cd "$server" && sha256sum -c /stock)
}
echo 2.5.3 > /kvmapp/version
reject install.sh install
echo 2.5.4 > /kvmapp/version
MACHINE=aarch64 reject install.sh install
touch /etc/kvm/vein.json
reject install.sh install
rm /etc/kvm/vein.json
cp SHA256SUMS original
head -n 1 original > SHA256SUMS
reject install.sh install
mv original SHA256SUMS
cp dl_lib/libkvm.so original
echo broken > dl_lib/libkvm.so
reject install.sh install
mv original dl_lib/libkvm.so
stock
[ ! -e /run/restarts ]
busybox sh install.sh install
manifest=$PWD/SHA256SUMS
(cd /tmp/server && sha256sum -c "$manifest")
reject install.sh install
cp "$backup/NanoKVM-Server" original
echo broken > "$backup/NanoKVM-Server"
reject "$backup/install.sh" rollback
(cd "$server" && sha256sum -c "$manifest")
mv original "$backup/NanoKVM-Server"
busybox sh "$backup/install.sh" rollback
stock
for fault in fail-next missing; do
    touch "/run/$fault"
    reject install.sh install
    stock
    (cd /tmp/server && sha256sum -c /stock)
done
[ "$(wc -l < /run/restarts)" -eq 6 ]
# If the restoration also fails its service check, retain the original files
# and recovery command so a later manual rollback is still possible.
touch /run/fail-next /run/missing
reject install.sh install
grep -q 'Restore incomplete' /tmp/reject.log
(cd "$backup" && sha256sum -c /stock)
busybox sh "$backup/install.sh" rollback
stock
[ "$(wc -l < /run/restarts)" -eq 9 ]
reject install.sh upgrade
busybox sh install.sh install
echo test-pair > /etc/kvm/vein.json
touch /etc/kvm/vein-audio
mkdir -p /etc/avahi/services
touch /etc/avahi/services/vein-remote.service
echo upgrade >> NanoKVM-Server
sha256sum NanoKVM-Server dl_lib/libkvm.so dl_lib/libkvm_mmf.so > SHA256SUMS
touch /run/fail-next
reject install.sh upgrade
(cd /tmp/server && sha256sum -c "$backup/installed.sha256")
busybox sh install.sh upgrade
(cd /tmp/server && sha256sum -c "$manifest")
(cd "$backup" && sha256sum -c /stock)
[ "$(cat /etc/kvm/vein.json)" = test-pair ] && [ -f /etc/kvm/vein-audio ]
busybox sh "$backup/install.sh" rollback
stock
[ ! -e /etc/kvm/vein-audio ]
[ ! -e /etc/avahi/services/vein-remote.service ]
echo "Upgrade: failed startup recovery, pairing preservation and stock rollback passed"
echo "BusyBox: preflight, install, rollback, automatic recovery and manual retry passed"
TEST
