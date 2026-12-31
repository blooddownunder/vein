#!/bin/bash
# Exercise the real Debian packages and standalone installer in isolation.
# The test container has no network or access to a host systemd or hypervisor.
set -euo pipefail
cd "$(dirname "$0")/.."
v=$(cat VERSION)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
install -m 644 build/{vein-remote_"$v"_amd64.deb,vein_"$v"_amd64.deb,vein-"$v"-linux-x86_64.tar.gz,vein-setup.sh} "$tmp/"
install -m 644 tests/portal.py "$tmp/"
chmod 755 "$tmp"
docker run --rm -i --network none -v "$tmp:/packages:ro" -e V="$v" vein-desktop-build bash -seu <<'CHECK'
cd /packages
dpkg -i ./*.deb
for bin in vein vein-client vein-viewer vein-server vein-setup /usr/lib/vein/veind; do
    test "$("$bin" --version)" = "$V"
done
test "$(stat -c %a /etc/vein)" = 700
test "$(stat -c %a /var/lib/vein)" = 700
systemd-analyze verify vein@sample.service vein@sample.socket vein-discovery@sample.service vein-sync.service
getent passwd vein-discovery | grep -q ':/nonexistent:/usr/sbin/nologin$'
runuser -u vein-discovery -- test ! -r /etc/vein
runuser -u vein-discovery -- /usr/lib/vein/veind --publish-only --port 5900 --video off
# Root must be able to manage the DynamicUser-owned private file while the
# display keeps reading it, even after replacement and an in-place upgrade.
install -d -m 700 -o nobody -g nogroup /state
daemon=/usr/lib/vein/veind
"$daemon" --devices /state invite 'Phone' >/dev/null
runuser -u nobody -- "$daemon" --devices /state --view-only invite 'Laptop' >/dev/null
test "$(stat -c %U:%G:%a /state/devices.db)" = nobody:nogroup:600
id=$("$daemon" --devices /state devices | awk '/Phone$/ {print $1}')
"$daemon" --devices /state revoke "$id"
test "$(stat -c %U:%G:%a /state/devices.db)" = nobody:nogroup:600
dpkg -i ./*.deb
runuser -u nobody -- "$daemon" --devices /state devices | grep -q 'view .*Laptop'
grep -Fxq 'Exec=/usr/bin/vein-viewer' /usr/share/applications/dev.veinremote.Viewer.desktop
grep -Fxq 'Exec=/usr/bin/vein-setup menu' /usr/share/applications/dev.veinremote.Setup.desktop
install -d -m 700 -o nobody -g nogroup '/home/Test User'
runuser -u nobody -- env HOME='/home/Test User' V="$V" bash -seu <<'USER'
cd "$HOME"
mkdir -p mock
cat >mock/systemctl <<'MOCK'
#!/bin/sh
test "$1" = --user || exit 1
case "$2" in
  show) echo 1234 ;;
  restart) echo "1234 $V 5999 portal ${STATE:-ready} 192.0.2.22 ${PUBLISHER:-off}" >"$HOME/.config/vein/pairing/status" ;;
esac
MOCK
chmod +x mock/systemctl
export PATH="$HOME/mock:$PATH" WAYLAND_DISPLAY=wayland-test DBUS_SESSION_BUS_ADDRESS=unix:path=/dev/null
vein-setup install --no-pair --port 5999 --listen 192.0.2.22 --output 'Lab "DP" 10% $screen'
unit=$HOME/.config/systemd/user/vein-server.service
grep -q '/usr/lib/vein-remote/vein-server' "$unit"
# An upgrade or a single setting change must not widen a restricted listener.
cp "$unit" first.service
vein-setup install --no-pair
cmp "$unit" first.service
vein-setup install --no-pair --discoverable
grep -q '"--discoverable"' "$unit"
vein-setup install --no-pair --no-discovery
cmp "$unit" first.service
vein-server install --listen=192.0.2.22 --port 5999 --video off --threads 3 --stats
vein-setup install --no-pair --output DP-1
for setting in '"--listen" "192.0.2.22"' '"--port" "5999"' '"--video" "off"' '"--threads" "3"' '"--stats"' '"--output" "DP-1"'; do
    grep -Fq -- "$setting" "$unit"
done
vein-server key >/dev/null
vein-server install --key-file "$HOME/.config/vein/key" --listen 127.0.0.1
cp "$unit" custom.service
if vein-setup install --no-pair 2>error; then exit 1; fi
grep -q -- '--key-file' error
cmp "$unit" custom.service
vein-setup install --reset-options --port 5999 --listen 192.0.2.22 --no-pair
if grep -q -- '--key-file' "$unit"; then exit 1; fi
vein-setup doctor --json | python3 -c 'import json,sys; d=json.load(sys.stdin)["service"]; assert (d["port"],d["listen"],d["publisher"])==(5999,"192.0.2.22","off")'
vein-setup pair --device Handheld --link | grep -Eq '^vein://192\.0\.2\.22:5999\?name=.*&invite=[a-f0-9]{64}&role=control$'
vein-setup pair --link --address ::1 --device Phone | grep -Eq '^vein://\[::1\]:5999\?name=.*&invite=[a-f0-9]{64}&role=control$'
vein-setup pair --address lab.local --device 'Laptop' --view-only | grep -q 'Scan with Camera'
vein-setup devices | grep -q 'view .*Laptop'
# Check both interactive setup and the noninteractive diagnostics used by
# the desktop menu. The portal can deny a request or grant only pictures.
for state in waiting-permission restoring locked permission-denied portal-unavailable stopped; do
    STATE="$state" vein-setup start
    if vein-setup doctor --json >report; then exit 1; fi
    python3 -c 'import json,sys; d=json.load(open("report")); assert d["service"]["state"]==sys.argv[1] and d["advice"]' "$state"
    if vein-setup pair --link --device Blocked >link 2>error; then exit 1; fi
    test ! -s link
    test -s error
done
if vein-setup devices | grep -q Blocked; then exit 1; fi
if STATE=permission-denied vein-setup install --link >link 2>error; then exit 1; fi
test ! -s link
grep -q 'denied.*vein-setup start' error
STATE=limited-input PUBLISHER=unavailable vein-setup install --discoverable --link --view-only --device Guest >link 2>error
grep -q '^vein://192\.0\.2\.22:5999?.*role=view$' link
grep -q 'Discovery unavailable' error
grep -q 'Remote Interaction' error
vein-setup doctor --json | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["service"]["publisher"]=="unavailable" and any("avahi-daemon" in a for a in d["advice"])'
PUBLISHER=running vein-setup start
vein-setup doctor --json | python3 -c 'import json,sys; d=json.load(sys.stdin)["service"]; assert (d["state"],d["publisher"])==("ready","running")'
id=$(vein-setup devices | awk '/Phone$/ {print $1}')
vein-setup revoke "$id"
vein-setup revoke legacy
if vein-server key >/dev/null 2>&1; then exit 1; fi
vein-setup uninstall
test ! -e "$unit"
test -s "$HOME/.config/vein/pairing/devices.db"
bin=$HOME/.local/bin
# The viewer-only option must not install or remove any sharing service.
vein-setup install --no-pair --port 5999
bash /packages/vein-setup.sh viewer
test "$("$bin/vein-viewer" --version)" = "$V"
test "$("$bin/vein-setup" --version)" = "$V"
test ! -e "$bin/vein-server"
test ! -e "$bin/vein-client"
test ! -f "$HOME/.local/share/applications/dev.veinremote.Setup.desktop"
test -f "$HOME/.local/share/applications/dev.veinremote.Viewer.desktop"
# A desktop login commonly puts ~/.local/bin before /usr/bin. Adding the
# per-user viewer must not hide the system package's sharing controls.
(
    export PATH="$bin:$PATH"
    test "$(command -v vein-setup)" = "$bin/vein-setup"
    cp "$unit" before.service
    if vein-setup >/dev/null 2>&1; then exit 1; fi
    vein-setup install --client-only
    cmp "$unit" before.service
    vein-setup doctor --json | python3 -c 'import json,sys; assert json.load(sys.stdin)["service"]["port"]==5999'
    vein-setup devices | grep -q 'view .*Laptop'
    vein-setup pair --link --view-only --device Second | grep -q 'role=view$'
    id=$(vein-setup devices | awk '/Second$/ {print $1}')
    vein-setup revoke "$id"
    vein-setup menu <<<'q' | grep -q 'Vein Sharing'
    cmp "$unit" before.service
)
"$bin/vein-setup" uninstall
grep -q '/usr/lib/vein-remote/vein-server' "$unit"
test ! -e "$bin/vein-viewer"
vein-setup uninstall
test ! -e "$unit"
bash /packages/vein-setup.sh viewer
bash /packages/vein-setup.sh portable --listen 127.0.0.1 --port 5999 --no-pair
grep -q '/home/Test User/.local/lib/vein/vein-server' "$unit"
cp "$unit" portable.service
bash /packages/vein-setup.sh portable --no-pair
cmp "$unit" portable.service
"$bin/vein-setup" devices | grep -q 'view .*Laptop'
"$bin/vein-setup" uninstall
test ! -e "$unit"
test ! -e "$bin/vein-viewer"
test ! -e "$HOME/.local/lib/vein"
test -s "$HOME/.config/vein/pairing/devices.db"
cp /packages/vein-setup.sh .
echo damaged > "vein-$V-linux-x86_64.tar.gz"
if bash vein-setup.sh viewer >/dev/null 2>&1; then exit 1; fi
test ! -e "$bin/vein-viewer"
USER
dpkg --purge vein-remote vein
test ! -e /usr/bin/vein
test ! -e /usr/bin/vein-viewer
echo 'Debian and per-user setup, upgrade, pairing, permissions, removal and checksum checks passed.'
CHECK

# Exercise the shipped binaries on Debian 13's PipeWire 1.4. In particular,
# capture must restart after the last viewer leaves, even on versions with
# different thread-loop locking behaviour from the CI host.
image=$(docker build -q - <<'DOCKER'
FROM debian:trixie-slim
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    libssl3t64 libsystemd0 libwayland-client0 libxkbcommon0 libsdl2-2.0-0 libeis1 \
    libpipewire-0.3-0t64 libpipewire-0.3-modules pipewire-bin dbus-daemon python3-dbus python3-gi \
    >/dev/null && rm -rf /var/lib/apt/lists/*
DOCKER
)
docker run --rm -i --network none -v "$tmp:/packages:ro" -e V="$v" "$image" bash -seu <<'CHECK'
dpkg -i "/packages/vein-remote_${V}_amd64.deb"
install -d -m 700 -o nobody /home/portal
cd /home/portal
ln -s /usr/lib/vein-remote build
runuser -u nobody -- env HOME="$PWD" XDG_RUNTIME_DIR="$PWD" XDG_CONFIG_HOME="$PWD" \
    WAYLAND_DISPLAY=absent PIPEWIRE_REMOTE=absent SDL_VIDEODRIVER=dummy VEIN_PRIVATE_BUS_TEST=1 VEIN_TEST_EIS=1 \
    timeout 35 dbus-run-session -- python3 -B /packages/portal.py
echo 'Packaged portal permission, emulated input, stop and reconnect checks passed.'
CHECK
