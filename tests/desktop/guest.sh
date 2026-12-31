#!/bin/bash
# Only run as the disposable VM's boot service. Never on a development host.
set -eEuo pipefail
test -f /etc/vein-test-guest
test "$(hostname)" = office-desk
test "$(ip -o l | wc -l)" = 1
family=$(sed -nE 's/.*vein\.test=(ipv4|ipv6|dual)( |$).*/\1/p' /proc/cmdline)
test -n "$family"
echo "$family" >/run/vein-family
cd /opt/test
export LANG=C.UTF-8 LC_ALL=C.UTF-8
runtime=/run/user/1000
desk() {
    runuser -u desktop -- env HOME=/home/desktop XDG_RUNTIME_DIR=$runtime DBUS_SESSION_BUS_ADDRESS=unix:path=$runtime/bus \
       WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 XDG_CURRENT_DESKTOP=sway \
       WAYLAND_DISPLAY="${display:-}" SWAYSOCK="${ipc:-}" "$@"
}
laptop() {
    ip netns exec laptop runuser -u laptop -- env HOME=/home/laptop "$@"
}
fault() {
    echo "Failed on line $1"
    journalctl --no-pager -t vein-server -n 15
    tail -10 /home/desktop/sway-log || :
    tail -10 /home/desktop/bg-log || :
    desk grim -t ppm - | python3 -c 'from collections import Counter; import sys; d=sys.stdin.buffer.read().split(b"\n",3)[-1]; print("ground truth", Counter(zip(d[::3],d[1::3],d[2::3])).most_common(5))'
}
trap 'fault $LINENO' ERR
echo "Debian 13, no external NIC. Desktop and laptop on isolated $family LAN."
ip netns add laptop
ip link add enp0s5 type veth peer name wlan0 netns laptop
ip netns exec laptop ip link set lo up
if test "$family" != ipv6; then
    ip addr add 192.168.100.45/24 dev enp0s5
    ip netns exec laptop ip addr add 192.168.100.46/24 dev wlan0
fi
if test "$family" != ipv4; then
    ip -6 addr add fd00:314::45/64 dev enp0s5 nodad
    ip netns exec laptop ip -6 addr add fd00:314::46/64 dev wlan0 nodad
fi
ip link set enp0s5 multicast on up
ip netns exec laptop ip link set wlan0 multicast on up
ip -br address
ip netns exec laptop ip -br address
test -z "$(ip route show default)"
test -z "$(ip netns exec laptop ip route show default)"
desk bash -seu <<'DESK'
cd "$HOME"
cat >sway.conf <<'SWAY'
xwayland disable
output * mode 800x600
bindsym F8 exec echo key >> /home/desktop/input
bindsym --whole-window button1 exec echo click >> /home/desktop/input
SWAY
touch input
unset WAYLAND_DISPLAY SWAYSOCK
sway -c "$PWD/sway.conf" >sway-log 2>&1 &
DESK
for _ in {1..100}; do
    for f in "$runtime"/wayland-*; do if [[ -S $f ]]; then display=${f##*/}; fi; done
    for f in "$runtime"/sway-ipc.*.sock; do if [[ -S $f ]]; then ipc=$f; fi; done
    if [[ -n ${display:-} && -n ${ipc:-} ]]; then break; fi
    sleep .1
done
test -S "$runtime/$display"
test -S "$ipc"
desk bash -seu <<'DESK'
cd "$HOME"
swaybg -c '#163d85' >bg-log 2>&1 &
systemctl --user import-environment WAYLAND_DISPLAY XDG_CURRENT_DESKTOP
DESK
laptop bash -seu <<'LAPTOP'
cd "$HOME"
test ! -e /usr/bin/vein-setup
time bash /opt/test/vein-setup.sh viewer
test "$(.local/bin/vein-viewer --version)" = "$(cat /opt/test/VERSION)"
test ! -e .local/bin/vein-server
desktop-file-validate .local/share/applications/dev.veinremote.Viewer.desktop
LAPTOP
desk bash -seu <<'DESK'
cd "$HOME"
umask 077
time bash /opt/test/vein-setup.sh desktop > printed
test "$(vein-setup --version)" = "$(cat /opt/test/VERSION)"
vein-setup doctor --json | python3 -c 'import json,sys; data=json.load(sys.stdin); print(data); assert data["service"]["state"]=="ready" and data["service"]["publisher"]=="off"'
grep -q 'within 5 minutes' printed
python3 -B /opt/test/qr.py <printed >primary
vein-setup install --discoverable --no-pair
DESK
desktop-file-validate /usr/share/applications/dev.veinremote.*.desktop
echo 'Standalone viewer, system desktop and initial pairing QR passed.'
for browser in chromium firefox; do
  desk bash -seu <<'DESK'
cd "$HOME"
umask 077
if [[ ! -f primary ]]; then
    vein-setup pair --device 'New device' > printed
    python3 -B /opt/test/qr.py <printed >primary
fi
vein-setup pair --device Laptop --link >second
vein-setup pair --device Observer --link --view-only >observer
vein-setup doctor --json | python3 -c 'import json,sys; data=json.load(sys.stdin); print(data); assert data["service"]["state"]=="ready" and data["service"]["publisher"]=="running"'
python3 - <<'PY'
from pathlib import Path
from urllib.parse import urlsplit, parse_qs
for file in ("primary","second","observer"):
    link=urlsplit(Path(file).read_text().strip())
    expected="fd00:314::45" if Path("/run/vein-family").read_text().strip()=="ipv6" else "192.168.100.45"
    assert link.hostname==expected and link.port==4900, link.hostname
    q=parse_qs(link.query)
    assert q["role"]==["view" if file=="observer" else "control"] and len(q["invite"][0])==64
    assert q["name"]==["office-desk"]
PY
: >input
DESK
  for name in primary second observer; do
    install -m 600 -o laptop -g laptop "/home/desktop/$name" "/home/laptop/$name"
  done
  desk rm /home/desktop/primary
  cd /home/laptop
  laptop mkdir "status-$browser"
  ip netns exec laptop runuser -u laptop -- node /opt/test/check.cjs "$browser" &
  runner=$!
  work="status-$browser"
  for step in first viewing typed larger resized original handed revoked saved reconnected restart offline online restored finish; do
    while ! test -e "$work/$step"; do
      if ! kill -0 "$runner" 2>/dev/null; then wait "$runner"; exit 1; fi
      sleep .06
    done
    case "$step" in
      first|viewing|larger|original|saved|restored)
        desk grim -c -t ppm - | python3 -c 'import sys,hashlib; a,b,c,data=sys.stdin.buffer.read().split(b"\n",3); w,h=map(int,b.split()); assert a==b"P6" and c==b"255" and len(data)==w*h*3; print(hashlib.sha256(data).hexdigest())' >"/run/$browser-$step.rgb"
        chmod 644 "/run/$browser-$step.rgb"
        ;;
    esac
    case "$step" in
      viewing)
        desk vein-setup devices
        if desk vein-setup pair --link --device Blocked >/dev/null 2> /run/reason; then exit 1; fi
        grep -q 'Disconnect all viewers' /run/reason
        test ! -s /home/desktop/input
        ;;
      typed|handed|reconnected|finish)
        for _ in {1..50}; do
          if [[ $(wc -l </home/desktop/input) -ge 2 ]]; then break; fi
          sleep .05
        done
        test "$(grep -c '^key$' /home/desktop/input)" = 1
        test "$(grep -c '^click$' /home/desktop/input)" = 1
        desk truncate -s0 /home/desktop/input
        if test "$step" = typed; then desk swaymsg output HEADLESS-1 mode 1024x768; fi
        ;;
      resized)
        desk swaymsg output HEADLESS-1 mode 800x600
        ;;
      revoked)
        id=$(desk vein-setup devices | awk '/New device$/{print $1}')
        desk vein-setup revoke "$id"
        ;;
      restart)
        desk vein-setup start
        ;;
      offline)
        ip netns exec laptop ip link set wlan0 down
        ;;
      online)
        ip netns exec laptop ip link set wlan0 up
        if test "$family" != ipv4; then ip netns exec laptop ip -6 addr replace fd00:314::46/64 dev wlan0 nodad; fi
        ;;
    esac
    laptop touch "$work/$step.ack"
  done
  wait "$runner"
  desk vein-setup devices | awk '/Laptop$|Observer$/{print $1}' | while read -r id; do desk vein-setup revoke "$id"; done
  cd /opt/test
done
desk vein-setup uninstall
test ! -f /home/desktop/.config/systemd/user/vein-server.service
laptop /home/laptop/.local/bin/vein-setup uninstall
test ! -e /home/laptop/.local/bin/vein-viewer
dpkg --purge vein-remote
echo 'Desktop preview workflow passed'
