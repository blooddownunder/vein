#!/bin/bash
# Run on the workstation. The BusyBox installer inside the bundle owns all
# changes to the device and verifies the previous installation on upgrades.
set -euo pipefail
if [[ $# != 1 || $1 != root@?* ]]; then
    echo "Usage: $0 root@NANOKVM" >&2
    exit 2
fi
# The release job fills these two fields in the downloadable script.
version=@VERSION@
expected=@SHA256@
here=$(cd "$(dirname "$0")" && pwd)
name=vein-nanokvm-2.5.4-riscv64
file=$name.tar.gz
if [[ $expected == @* ]]; then
    cd "$here/../../build/nanokvm"
    read -r expected _ < "$file.sha256"
    version=$(cat "$here/../../VERSION")
elif [[ -f "$here/$file" ]]; then
    cd "$here"
else
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    cd "$tmp"
    curl --fail --location --retry 2 --proto '=https' --proto-redir '=https' \
        "https://github.com/blooddownunder/vein/releases/download/v$version/$file" -o "$file"
fi
if command -v sha256sum >/dev/null; then digest=$(sha256sum "$file"); else digest=$(shasum -a 256 "$file"); fi
[[ $expected =~ ^[a-f0-9]{64}$ && ${digest%% *} == "$expected" ]] || { echo "Package checksum mismatch" >&2; exit 1; }
echo "Verified Vein Remote $version. Installation restarts the NanoKVM services."

# Use a single connection and a private, persistent staging directory.
# Only the locally computed checksum and fixed package name enter shell text.
remote=$(cat <<'REMOTE'
set -eu
[ "$(id -u)" = 0 ] && [ "$(uname -m)" = riscv64 ] && [ "$(cat /kvmapp/version)" = 2.5.4 ] || {
    echo "Expected a RISC-V NanoKVM with application 2.5.4" >&2
    exit 1
}
[ ! -e /kvmapp/kvm_new_app ] || { echo "Finish the pending update first" >&2; exit 1; }
for path in /root /kvmapp; do
    [ "$(df -Pk "$path" | awk 'END {print $4}')" -ge 122880 ] || { echo "Allow 120 MiB free on $path" >&2; exit 1; }
done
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
echo "Open NanoKVM in your browser. Under Settings → Vein Remote, choose Pair a device."
