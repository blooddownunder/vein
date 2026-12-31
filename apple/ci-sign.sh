#!/bin/bash
# A disposable GitHub-hosted Mac only. No personal login keychain, local.env
# or unencrypted iPhone package is exported by this job.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ ${VEIN_RUNNER:-} == github-hosted && ${GITHUB_REF:-} == refs/heads/main &&
   ${GITHUB_REPOSITORY:-} == blooddownunder/vein && ${GITHUB_EVENT_NAME:-} == workflow_dispatch ]]
: "${VEIN_APPLE_P12:?Missing signing identities}" "${VEIN_APPLE_PASSWORD:?Missing P12 password}"
: "${VEIN_APPLE_PROFILE:?Missing provisioning profile}" "${VEIN_APPLE_API_KEY:?Missing App Store Connect key}"
: "${VEIN_IPA_RECIPIENT:?Set an age recipient for the private iPhone package}"
[[ $VEIN_IPA_RECIPIENT == age1* && $VEIN_KEY_ID =~ ^[A-Z0-9]+$ ]]
umask 077
tmp=$(mktemp -d)
chain=$tmp/build.keychain-db
profile=
ipa="build/testflight/vein-$(cat VERSION)-iphone.ipa"
cleanup() {
    security delete-keychain "$chain" >/dev/null 2>&1 || true
    if [[ -n $profile ]]; then rm -f "$profile"; fi
    rm -f "$ipa"
    rm -rf "$tmp"
}
trap cleanup EXIT
export VEIN_API_KEY="$tmp/AuthKey_$VEIN_KEY_ID.p8"
printf '%s' "$VEIN_APPLE_P12" | base64 -D > "$tmp/cert.p12"
printf '%s' "$VEIN_APPLE_PROFILE" | base64 -D > "$tmp/profile.mobileprovision"
printf '%s' "$VEIN_APPLE_API_KEY" | base64 -D > "$VEIN_API_KEY"
unset VEIN_APPLE_P12 VEIN_APPLE_PROFILE VEIN_APPLE_API_KEY
password=$(openssl rand -hex 32)
security create-keychain -p "$password" "$chain"
security set-keychain-settings -lut 14400 "$chain"
security unlock-keychain -p "$password" "$chain"
security import "$tmp/cert.p12" -k "$chain" -P "$VEIN_APPLE_PASSWORD" -T /usr/bin/codesign -T /usr/bin/security
unset VEIN_APPLE_PASSWORD
security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$password" "$chain" >/dev/null
security list-keychains -d user -s "$chain"
security cms -D -i "$tmp/profile.mobileprovision" > "$tmp/profile.plist"
plist() { /usr/libexec/PlistBuddy -c "Print :$1" "$tmp/profile.plist"; }
VEIN_IOS_PROFILE=$(plist UUID)
[[ $VEIN_IOS_PROFILE =~ ^[0-9A-Fa-f-]{36}$ && $(plist TeamIdentifier:0) == "$VEIN_TEAM" ]]
[[ $(plist Entitlements:application-identifier) == *.co.upcastr.vein && $(plist Entitlements:get-task-allow) == false ]]
export VEIN_IOS_PROFILE
dir="$HOME/Library/Developer/Xcode/UserData/Provisioning Profiles"
mkdir -p "$dir"
[[ ! -e "$dir/$VEIN_IOS_PROFILE.mobileprovision" ]]
profile=$dir/$VEIN_IOS_PROFILE.mobileprovision
cp "$tmp/profile.mobileprovision" "$profile"
apple/package.sh release
age --recipient "$VEIN_IPA_RECIPIENT" --output "$ipa.age" "$ipa"
test -s "$ipa.age"
