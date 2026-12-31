#!/bin/bash
# Standalone setup from the Vein release. The three checksums are filled
# from the tested packages. Local copies work without a GitHub connection.
set -euo pipefail
v=@VERSION@
usage() {
    echo "Vein Remote $v — use only on a trusted network."
    echo "  bash vein-setup.sh desktop [--discoverable] [--device NAME]   Share a Wayland desktop"
    echo "  bash vein-setup.sh viewer                                    Browser viewer, no root needed"
    echo "  bash vein-setup.sh vm VM [--view-only]                       Proxmox or libvirt host"
    echo "  bash vein-setup.sh portable [--discoverable]                 Install in your home folder"
}
case ${1:-} in
    --help|-h) usage; exit 0 ;;
    desktop) file=vein-remote_${v}_amd64.deb; sha=@DESKTOP@ ;;
    viewer|portable) file=vein-$v-linux-x86_64.tar.gz; sha=@ARCHIVE@ ;;
    vm) file=vein_${v}_amd64.deb; sha=@VM@
        if [[ $# -lt 2 || $2 == -* ]]; then usage >&2; exit 2; fi ;;
    *) usage >&2; exit 2 ;;
esac
target=$1
shift
[[ $sha =~ ^[0-9a-f]{64}$ ]] || { echo "Download the setup script from a release." >&2; exit 2; }
[[ $(uname -sm) == 'Linux x86_64' ]] || { echo "This installer needs Linux on x86-64." >&2; exit 1; }
if [[ $target != viewer ]] && ! grep -qw avx2 /proc/cpuinfo; then
    echo "The desktop and VM servers need AVX2." >&2
    exit 1
fi
if [[ $target != vm ]]; then
    (( EUID != 0 )) || { echo "Run as your desktop user without sudo." >&2; exit 1; }
    if [[ $target != desktop && ! -x /usr/bin/python3 ]]; then
        echo "Install Python 3.9 or newer, or run vein-viewer directly from the extracted archive." >&2
        exit 1
    fi
    if [[ $target != viewer && -z ${WAYLAND_DISPLAY:-} ]]; then
        echo "Open a terminal in your Wayland session or choose viewer." >&2
        exit 1
    fi
fi
as_root=()
if [[ $target == desktop || $target == vm ]]; then
    command -v apt-get >/dev/null || { echo "Use Debian, Ubuntu or Proxmox VE, or choose portable." >&2; exit 1; }
    if (( EUID )); then as_root=(sudo); fi
fi
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
if [[ -f $here/$file ]]; then
    cp "$here/$file" "$file"
else
    curl --fail --location --retry 2 --proto '=https' --proto-redir '=https' \
        "https://github.com/blooddownunder/vein/releases/download/v$v/$file" -o "$file"
fi
printf '%s  %s\n' "$sha" "$file" | sha256sum -c - >&2
case $target in
    portable|viewer)
        tar -xzf "$file" --no-same-owner
        if [[ $target == viewer ]]; then set -- --client-only "$@"; fi
        "vein-$v-linux-x86_64/vein-setup" install "$@" ;;
    desktop|vm)
        # Allow apt's unprivileged _apt user to read the public package.
        chmod 644 "$file"
        chmod 711 "$tmp"
        "${as_root[@]}" apt-get install "./$file" >&2
        if [[ $target == desktop ]]; then
            /usr/bin/vein-setup install "$@"
        else
            "${as_root[@]}" /usr/bin/vein setup "$@"
        fi ;;
esac
