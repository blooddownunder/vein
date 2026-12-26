#!/bin/bash
# Run on the workstation. The BusyBox installer inside the bundle owns all
# changes to the device and verifies the previous installation on upgrades.
set -euo pipefail
if [[ $# != 1 || $1 != root@?* ]]; then
    echo "Usage: $0 root@NANOKVM" >&2
    exit 2
fi
cd "$(dirname "$0")/../../build/nanokvm"
name=vein-nanokvm-2.5.4-riscv64
file=$name.tar.gz
digest=$(sha256sum "$file")
[[ $digest == "$(cat "$file.sha256")" ]] || { echo "Package checksum mismatch" >&2; exit 1; }

# Use a single connection and a private, persistent staging directory.
# Only the locally computed checksum and fixed package name enter shell text.
remote=$(cat <<'REMOTE'
set -eu
[ "$(id -u)" = 0 ] && [ "$(uname -m)" = riscv64 ] && [ "$(cat /kvmapp/version)" = 2.5.4 ] || {
    echo "Expected a RISC-V NanoKVM with application 2.5.4" >&2
    exit 1
}
[ ! -e /kvmapp/kvm_new_app ] || { echo "Finish the pending update first" >&2; exit 1; }
umask 077
stage=$(mktemp -d /root/.vein.XXXXXX)
trap 'rm -rf "$stage"' EXIT
cd "$stage"
cat > bundle.tar.gz
printf '%s  bundle.tar.gz\n' "$1" | sha256sum -c -
gzip -dc bundle.tar.gz | tar -xf -
action=install
if [ -d /kvmapp/.vein-stock-2.5.4 ]; then action=upgrade; fi
sh "$2/install.sh" "$action" </dev/null
REMOTE
)
ssh -T -o ForwardAgent=no -o ClearAllForwardings=yes "$1" \
    "set -- ${digest%% *} $name
$remote" < "$file"
