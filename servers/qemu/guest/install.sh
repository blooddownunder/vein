#!/bin/sh
# Installs the clipboard agent in a VM. Run as root in the VM. Needs a Wayland desktop with data-control
# (Hyprland, Sway, KDE), wl-clipboard and Python 3. Sound needs nothing.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
cd "$(dirname "$0")"
install -m 755 vein-agent /usr/local/bin/vein-agent
install -m 644 vein-agent.service /etc/systemd/user/vein-agent.service
install -m 644 70-vein.rules /etc/udev/rules.d/70-vein.rules
udevadm control --reload
udevadm trigger --subsystem-match=virtio-ports || true
systemctl --global enable vein-agent.service
echo "done: log out and in, or run: systemctl --user start vein-agent"
