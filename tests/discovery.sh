#!/bin/bash
# Run the packaged viewer and VM publisher on private, disposable LANs.
set -euo pipefail
cd "$(dirname "$0")/.."
v=$(cat VERSION)
packages=${1:-build}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
chmod 755 "$tmp"
dpkg-deb -x "$packages/vein_${v}_amd64.deb" "$tmp"
dpkg-deb -x "$packages/vein-remote_${v}_amd64.deb" "$tmp"
install -m 644 tests/discovery.py "$tmp/"
image=$(docker build -q - <<'DOCKER'
FROM debian:bookworm-slim
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    avahi-daemon avahi-utils dbus-daemon iproute2 libssl3 python3-websockets \
    >/dev/null && rm -rf /var/lib/apt/lists/*
DOCKER
)
for family in ipv4 ipv6 dual; do
    docker run --rm -i --network none --hostname vein-fixture --cap-add NET_ADMIN \
        --sysctl net.ipv6.conf.all.disable_ipv6=0 --sysctl net.ipv6.conf.default.disable_ipv6=0 \
        -v "$tmp:/fixture:ro" -e FAMILY="$family" -e VERSION="$v" "$image" bash -seu <<'CHECK'
ip link add vein0 type veth peer name sink
ip link set sink addrgenmode none
ip link set sink up
ip link set vein0 up multicast on
if [ "$FAMILY" != ipv6 ]; then
    ip address add 192.0.2.2/32 dev vein0
    ip address add 192.0.2.42/32 dev vein0
fi
if [ "$FAMILY" != ipv4 ]; then
    ip -6 address add fd00::3/64 dev vein0 nodad
else
    sed -i 's/^use-ipv6=.*/use-ipv6=no/' /etc/avahi/avahi-daemon.conf
fi
mkdir -p /run/dbus
dbus-uuidgen --ensure=/etc/machine-id
dbus-daemon --system --fork
avahi-daemon --no-chroot --daemonize
install -d -m 700 -o nobody /home/viewer
runuser -u nobody -- env HOME=/home/viewer timeout 35s python3 -B /fixture/discovery.py
CHECK
done
