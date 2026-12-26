#!/bin/sh
# Makes build/vein_VERSION_amd64.deb for QEMU hosts: Debian 12+, Ubuntu 24.04+, Proxmox VE 8+.
# Needs Docker, which compiles against Debian 12, and build/libvein_core.a from "build.sh codec".
set -eu; umask 022
cd "$(dirname "$0")/.."
v=$(cat VERSION) t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
chmod 755 "$t"; r=$t/root; mkdir "$t/src" "$r"
docker build -q -t vein-build - <<'D' >/dev/null
FROM debian:bookworm-slim
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends gcc libc6-dev libssl-dev >/dev/null
D
mkdir -p "$t/src/build" && cp -r libs servers third_party build.sh "$t/src/" && cp build/libvein_core.a build/vein_core.h "$t/src/build/"
docker run --rm --network none -u "$(id -u):$(id -g)" -v "$t/src:/w" -w /w vein-build ./build.sh qemu
strip "$t/src/build/veind"
install -D -m 755 "$t/src/build/veind" "$r/usr/lib/vein/veind"
install -d "$r/usr/bin" && sed "s/@VERSION@/$v/" servers/qemu/package/vein > "$r/usr/bin/vein" && chmod 755 "$r/usr/bin/vein"
for u in vein@.socket vein@.service vein-sync.service; do install -D -m 644 "servers/qemu/package/$u" "$r/usr/lib/systemd/system/$u"; done
install -D -m 644 servers/qemu/package/apparmor "$r/etc/apparmor.d/abstractions/libvirt-qemu.d/vein"
install -D -m 644 servers/qemu/package/sysctl.conf "$r/usr/lib/sysctl.d/60-vein.conf"
install -d "$r/usr/share/doc/vein" && cat LICENSE THIRD-PARTY-NOTICES.md > "$r/usr/share/doc/vein/copyright" && chmod 644 "$r/usr/share/doc/vein/copyright"
install -d "$r/DEBIAN"
for s in postinst prerm postrm; do install -m 755 "servers/qemu/package/deb/$s" "$r/DEBIAN/$s"; done
echo /etc/apparmor.d/abstractions/libvirt-qemu.d/vein > "$r/DEBIAN/conffiles"
cat > "$r/DEBIAN/control" <<C
Package: vein
Version: $v
Architecture: amd64
Maintainer: Upcastr <hello@blooddownunder.dev>
Homepage: https://blooddownunder.dev/vein/
Section: admin
Priority: optional
Installed-Size: $(du -sk "$r" | cut -f1)
Depends: libc6 (>= 2.36), libssl3 | libssl3t64, python3 (>= 3.9), systemd (>= 250)
Recommends: libva-drm2
Enhances: qemu-server, libvirt-daemon-system
Description: fast remote display for QEMU virtual machines
 Vein gives a VM on this host a display, keyboard, mouse and sound that you
 use from the Vein app on another computer or phone. It works with Proxmox VE
 and with libvirt, and needs no change to QEMU.
 .
 Start with: vein attach VM
C
mkdir -p build && dpkg-deb --root-owner-group -Zxz --build "$r" "build/vein_${v}_amd64.deb"
