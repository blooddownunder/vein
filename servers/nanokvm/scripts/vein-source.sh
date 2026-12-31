#!/bin/bash
# Ship the modified GPL application sources alongside every binary. Use
# the index prepared before compilation: no SDK blobs, .git or local caches.
set -euo pipefail
cd "$(dirname "$0")/.."
export LC_ALL=C
out=$PWD/build/vein
name=vein-nanokvm-2.5.4-source
tmp=$(mktemp -d "$out/source.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
src=$tmp/$name
mkdir -p "$src"/{NanoKVM,blood,vein}
git archive "$(git write-tree)" LICENSE VEIN.md VEIN_VERSION server ':!server/dl_lib' web scripts/vein-\* \
    support/sg2002/{additional,build,kvm_vision_test,vein} | tar -xf - -C "$src/NanoKVM"
git -C "$BLOOD_SRC" archive "$(git -C "$BLOOD_SRC" write-tree)" \
    LICENSE THIRD-PARTY-NOTICES.md UNICODE-LICENSE.txt compiler std pkg/binfmt \
    | tar -xf - -C "$src/blood"
(
    cd "$VEIN_SRC"
    cp --parents VERSION LICENSE THIRD-PARTY-NOTICES.md build.sh servers/nanokvm/{README.md,LICENSE-NanoKVM,build.sh,install.sh,patches/*.patch} \
        libs/embedded/*.{blood,c,h} libs/common/*.{h,c} libs/client/*.{h,c} libs/codec/*.blood tests/shim/*/*.h "$src/vein/"
    cd servers/nanokvm
    cp --parents scripts/vein-*.{sh,c,cpp} server/*.go server/{common,router,service/vein}/*.go \
        web/src/api/vein.ts web/src/pages/desktop/menu/settings/vein/index.tsx "$src/vein/servers/nanokvm/"
)
cp "$VEIN_SRC/servers/nanokvm/README.md" "$src/README.md"
(cd server && go mod vendor -o "$src/go")
(cd web && pnpm licenses list --prod --json) > "$tmp/web.json"

# Retain production JavaScript packages, including their notices. Only real
# package files go into the archive, never pnpm's symlinks into other trees.
python3 - "$tmp/web.json" "$src" <<'PY'
import json, pathlib, shutil, sys
src = pathlib.Path(sys.argv[2])
base = pathlib.Path("web/node_modules").resolve()
for packages in json.loads(pathlib.Path(sys.argv[1]).read_text()).values():
    for pkg in packages:
        for location in pkg.pop("paths"):
            root = pathlib.Path(location).resolve()
            root.relative_to(base)
            version = json.loads((root / "package.json").read_text())["version"]
            dest = src / "js" / (pkg["name"] + "@" + version)
            dest.resolve().relative_to(src / "js")
            if not dest.exists():
                shutil.copytree(root, dest, ignore=lambda d, names: [
                    n for n in names if n == "node_modules" or (pathlib.Path(d) / n).is_symlink()])
PY
(
    cd "$src"
    find go js -type f \( -iname 'license*' -o -iname 'licence*' -o -iname 'notice*' -o -iname 'copying*' \) \
        -print0 | sort -z | while IFS= read -r -d '' file; do
            printf '\n--- %s ---\n' "$file"
            cat "$file"
        done > "$out/DEPENDENCY-LICENSES.txt"
)
cd "$out"
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$tmp" -cf - "$name" \
    | gzip -n > "$name.tar.gz"
sha256sum "$name.tar.gz" > "$name.tar.gz.sha256"
