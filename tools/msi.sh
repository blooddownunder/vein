#!/bin/sh
# Builds build/vein-VERSION-x64.msi from the programs that tools/windows/deploy.sh made in the development VM.
# usage: msi.sh [--have]     --have: use the programs that are in build/win already, for example signed ones
set -eu
cd "$(dirname "$0")/.."
v=$(cat VERSION) out=vein-$(cat VERSION)-x64.msi d=build/win
mkdir -p "$d"
[ "${1:-}" = --have ] || for f in vein-server.exe Vein.exe vein_core.dll VeinViewer.exe; do python3 tools/windows/get.py "C:\\dev\\vein\\out\\$f" "$d/$f"; done
for f in vein-server.exe Vein.exe vein_core.dll VeinViewer.exe; do test -s "$d/$f" || { echo "Missing $d/$f" >&2; exit 1; }; done
sed 's/$/\r/' LICENSE > "$d/LICENSE.txt"
sed 's/$/\r/' THIRD-PARTY-NOTICES.md assets/fonts/*-OFL.txt > "$d/THIRD-PARTY-NOTICES.txt"
cp servers/windows/app/vein.wxs servers/windows/app/vein.ico tools/windows/sortmsi.py "$d/"
docker image inspect vein-msi >/dev/null 2>&1 || printf 'FROM debian:trixie-slim\nRUN apt-get update && apt-get install -y --no-install-recommends wixl msitools python3-olefile\n' | docker build -t vein-msi -
# wixl cannot place the steps and the removal of the old version, nor run a program that is not installed yet.
cat > "$d/steps.sh" <<'S'
set -eu
cd /w; rm -f v.msi
wixl -a x64 -D VERSION="$1" -o v.msi vein.wxs
q() { msibuild v.msi -q "$1"; }
step() { q "INSERT INTO \`InstallExecuteSequence\` (\`Action\`, \`Condition\`, \`Sequence\`) VALUES ('$1', '$3', $2)"; }
q "INSERT INTO \`LaunchCondition\` (\`Condition\`, \`Description\`) VALUES ('Installed OR (VersionNT64 AND VersionNT >= 603)', 'Vein needs Windows 10 or newer, 64 bit.')"
# Types: 18 a program from this package, 2 one that is not installed yet; 1024 later, with the files in place;
# 2048 as the system; 256 only to undo; 64 go on when it fails; 192 do not wait.
{
    printf 'Action\tType\tSource\tTarget\r\ns72\ti2\tS72\tS255\r\nCustomAction\tAction\r\n'
    printf '%s\t%s\t%s\t%s\r\n' VeinQuit 66 Window --quit VeinInstall 3090 Server install VeinUndoInstall 3410 Server uninstall \
        VeinPause 3154 Server pause VeinUndoPause 3410 Server install VeinRemove 3154 Server uninstall VeinOpen 210 Window --open
} > CustomAction.idt
msibuild v.msi -i CustomAction.idt
q "UPDATE \`InstallExecuteSequence\` SET \`Sequence\` = 1501 WHERE \`Action\` = 'RemoveExistingProducts'"
# The same version again replaces itself too: 513 is "keep the choice of parts" and "up to and with this version".
u=$(msiinfo export v.msi Upgrade | awk -F'\t' '/WIX_UPGRADE_DETECTED/{print $1}' | tr -d '\r')
q "DELETE FROM \`Upgrade\` WHERE \`ActionProperty\` = 'WIX_UPGRADE_DETECTED'"
q "INSERT INTO \`Upgrade\` (\`UpgradeCode\`, \`VersionMax\`, \`Attributes\`, \`ActionProperty\`) VALUES ('$u', '$1', 513, 'WIX_UPGRADE_DETECTED')"
step VeinQuit 1390 ''
step VeinUndoPause 1610 'UPGRADINGPRODUCTCODE OR REINSTALL'
step VeinPause 1611 'UPGRADINGPRODUCTCODE OR REINSTALL'
step VeinRemove 1612 'REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE'
step VeinUndoInstall 5900 'NOT Installed AND NOT WIX_UPGRADE_DETECTED'
step VeinInstall 5901 'NOT REMOVE'
step VeinOpen 6610 'NOT Installed AND UILevel > 2'
python3 sortmsi.py v.msi 7
msiinfo export v.msi Property | grep -F "ProductVersion$(printf '\t')$1" >/dev/null
msiinfo export v.msi Shortcut | grep -F '[VEINDIR]VeinViewer.exe' >/dev/null
msiinfo export v.msi InstallExecuteSequence | grep -F 'VeinInstall' >/dev/null
tmp=$(mktemp -d)
msiextract -C "$tmp" v.msi >/dev/null
for f in vein-server.exe Vein.exe vein_core.dll VeinViewer.exe LICENSE.txt THIRD-PARTY-NOTICES.txt; do
    cmp "$tmp/Vein/$f" "$f"
done
chown "$2" v.msi
S
docker run --rm --network none -v "$PWD/$d:/w" vein-msi sh /w/steps.sh "$v" "$(id -u):$(id -g)"
mv "$d/v.msi" "build/$out"
python3 -m zipfile -c "build/vein-$v-windows-viewer-x64.zip" "$d/VeinViewer.exe" "$d/LICENSE.txt" "$d/THIRD-PARTY-NOTICES.txt"
python3 -m zipfile -t "build/vein-$v-windows-viewer-x64.zip"
ls -l "build/$out" "build/vein-$v-windows-viewer-x64.zip"
