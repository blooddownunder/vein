#!/bin/bash
# One self-contained viewer: local UDP bridge, browser UI and Blood decoder.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
dir=$root/build/web
mkdir -p "$dir/static"
cp clients/web/{*.go,go.mod,go.sum} "$dir/"
cp clients/web/static/* "$dir/static/"
cp assets/fonts/{Anton-Regular,OpenMono-Medium}.ttf "$dir/static/"
if [[ -z ${BLOOD_WASM_LD:-} ]]; then
    for ld in wasm-ld wasm-ld-22 wasm-ld-21 wasm-ld-20 wasm-ld-19 wasm-ld-18; do
        if command -v "$ld" >/dev/null; then export BLOOD_WASM_LD=$(command -v "$ld"); break; fi
    done
fi
(
    cd libs/codec
    blood build vein --target wasm32 --emit cdylib --opt 3 -o "$dir/static/vein.wasm"
)
cd "$dir"
os=${GOOS:-$(go env GOOS)}
flags="-s -w -X main.release=$(cat "$root/VERSION")"
file=vein-viewer
if [[ $os == windows ]]; then
    flags+=" -H=windowsgui"
    file=VeinViewer.exe
fi
CGO_ENABLED=0 go build -trimpath -mod=readonly -ldflags "$flags" -o "$root/build/$file" .
echo "Built build/$file for $os"
