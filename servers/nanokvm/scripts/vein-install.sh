#!/bin/sh
# BusyBox on stock NanoKVM 2.5.4. The running processes use copies under /tmp.
set -eu
cd "$(dirname "$0")"
app=/kvmapp
server=$app/server
backup=$app/.vein-stock-2.5.4
service=$app/system/init.d/S95nanokvm
files="NanoKVM-Server dl_lib/libkvm.so dl_lib/libkvm_mmf.so"

fail() { echo "$*" >&2; exit 1; }
case "${1:-}" in
    install|upgrade|rollback) action=$1 ;;
    *) fail "Usage: sh install.sh install|upgrade|rollback" ;;
esac
[ "$(id -u)" = 0 ] || fail "Run on the NanoKVM as root"
[ "$(uname -m)" = riscv64 ] || fail "Only SG2002 RISC-V NanoKVM is supported"
[ "$(cat "$app/version")" = 2.5.4 ] || fail "Requires application version 2.5.4"
[ -x "$service" ] && [ ! -e "$app/kvm_new_app" ] || fail "Finish the stock application update first"
[ ! -L "$server" ] && [ ! -L "$server/dl_lib" ] || fail "Unexpected server directory symlink"
exec 8>/run/nanokvm-vein.lock
flock -n 8 || fail "Another Vein install or rollback is running"
umask 077
work=$(mktemp -d "$app/.vein-stage.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

copy_set() {
    mkdir -p "$2/dl_lib" || return 1
    for f in $files; do
        [ -f "$1/$f" ] && [ ! -L "$1/$f" ] || return 1
        cp -p "$1/$f" "$2/$f" || return 1
    done
}

verify_set() {
    # Require all three hashes, including when a manifest was truncated.
    (cd "$1" && sha256sum $files > "$work/actual") || return 1
    cmp "$work/actual" "$2" || fail "File verification failed: $1"
}

activate() {
    # Same filesystem: each replacement is a rename. Only restart after all
    # three files have landed. Never put the backup in the RAM copy of server/.
    for f in $files; do
        mv -f "$1/$f" "$server/$f" || return 1
    done
    sync
    # Preserve normal permissions for future files created by both daemons.
    (cd / && umask 022 && "$service" restart 8>&- </dev/null >/dev/console 2>&1) || return 1
    sleep 3
    pidof NanoKVM-Server >/dev/null && pidof kvm_system >/dev/null
}

if [ "$action" = upgrade ]; then
    [ -d "$backup" ] && [ ! -L "$backup" ] || fail "No stock backup"
    verify_set "$backup" "$backup/SHA256SUMS"
    previous=$backup/installed.sha256
    if [ ! -f "$previous" ]; then
        # The first web pairing release predates installed.sha256.
        previous=$work/previous
        cat > "$previous" <<'WEB'
975da668b11b10174080977c004c8de0fe2d45b763a5b287bd161cc00078d5b1  NanoKVM-Server
80ef653634f1de9ad656b320dd7f6443dd19a11286001a02fa11bc69dc7d4b61  dl_lib/libkvm.so
424e7728b3dbc15ce628e2409c06afface02568895de70ff4494df55bd91c810  dl_lib/libkvm_mmf.so
WEB
    fi
    copy_set "$server" "$work/restore"
    verify_set "$work/restore" "$previous"
    copy_set . "$work/new"
    verify_set "$work/new" "$PWD/SHA256SUMS"
    cp install.sh "$work/installer"
    cp SHA256SUMS "$work/installed"
    if activate "$work/new"; then
        mv -f "$work/installed" "$backup/installed.sha256"
        mv -f "$work/installer" "$backup/install.sh"
        sync
        echo "Upgraded. Original stock backup and pairing retained."
        exit 0
    fi
    echo "Upgrade failed; restoring previous Vein build" >&2
    activate "$work/restore" || fail "Restore incomplete. Stock backup retained in $backup"
    exit 1
elif [ "$action" = install ]; then
    [ ! -e "$backup" ] && [ ! -L "$backup" ] || fail "Backup already exists; roll back before installing again"
    [ ! -e /etc/kvm/vein.json ] || fail "Remove the previous pairing before installing"
    copy_set . "$work/new"
    verify_set "$work/new" "$PWD/SHA256SUMS"
    copy_set "$server" "$work/stock"
    (cd "$server" && sha256sum $files > "$work/stock/SHA256SUMS")
    verify_set "$work/stock" "$work/stock/SHA256SUMS"
    cp install.sh "$work/stock/"
    cp SHA256SUMS "$work/stock/installed.sha256"
    # Reserve recovery space before the first rename, even on a nearly full SD card.
    copy_set "$work/stock" "$work/restore"
    verify_set "$work/restore" "$work/stock/SHA256SUMS"
    mv "$work/stock" "$backup"
    sync
    if activate "$work/new"; then
        echo "Installed. To restore: sh $backup/install.sh rollback"
        exit 0
    fi
    echo "Install failed; restoring the saved files" >&2
else
    [ -d "$backup" ] && [ ! -L "$backup" ] || fail "No stock backup"
    copy_set "$backup" "$work/restore"
    verify_set "$work/restore" "$backup/SHA256SUMS"
fi

activate "$work/restore" || fail "Restore incomplete. Backup retained in $backup"
rm -f /etc/kvm/vein-audio /etc/avahi/services/vein-remote.service
if [ -L /sys/kernel/config/usb_gadget/g0/configs/c.1/uac1.vein ]; then
    echo "USB audio is still attached. Reboot the board to restore the stock USB configuration."
fi
cd /
mv "$backup" "$work/restored"
echo "Restored the original NanoKVM files. Remove /etc/kvm/vein.json to discard any pairing."
[ "$action" = rollback ]
