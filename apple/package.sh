#!/bin/bash
# Run on Apple silicon with Xcode 26+, XcodeGen and Blood 0.0.27.
# mac: build just the two Mac applications and inspect an ad hoc DMG.
# check: compile for all three SDKs, exercise pairing and inspect an ad hoc DMG.
# release: require distribution identities, notarization and an App Store profile.
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-check}
[[ $mode == mac || $mode == check || $mode == release ]] || { echo "Usage: apple/package.sh [mac|check|release]" >&2; exit 2; }
[[ $(uname -sm) == "Darwin arm64" ]] || { echo "Apple silicon and Xcode are required." >&2; exit 1; }
version=$(cat VERSION)
export VEIN_DISTRIBUTION=1 VEIN_BUILD_NUMBER=${VEIN_BUILD_NUMBER:-1}
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && $VEIN_BUILD_NUMBER =~ ^[1-9][0-9]*$ ]]
if [[ $mode == release ]]; then
    : "${VEIN_TEAM:?Apple Developer team required}" "${VEIN_MAC_IDENTITY:?Developer ID Application identity required}"
    : "${VEIN_IOS_PROFILE:?Installed App Store profile UUID required}" "${VEIN_API_KEY:?App Store Connect key path required}"
    : "${VEIN_KEY_ID:?API key ID required}" "${VEIN_ISSUER:?App Store Connect issuer ID required}"
    [[ $VEIN_TEAM =~ ^[A-Z0-9]{10}$ && $VEIN_IOS_PROFILE =~ ^[0-9A-Fa-f-]{36}$ && -s $VEIN_API_KEY ]]
else
    export VEIN_TEAM=
fi
tmp=$(mktemp -d)
mounted=
cleanup() {
    if [[ -n $mounted ]]; then hdiutil detach "$mounted" || return 1; fi
    rm -rf "$tmp"
}
trap cleanup EXIT
# The signing runner protects credentials with umask 077. Apps installed in
# /Applications must be readable by other accounts. The work tree stays private.
umask 022
mkdir -p build
(cd libs/codec && blood test)
./build.sh codec
if [[ $mode != mac ]]; then ./build.sh ios; fi
swiftc libs/apple/Invitation.swift servers/macos/app/Net.swift tests/Invite.swift -o "$tmp/test-invites"
"$tmp/test-invites"
apple/build.sh project
xb=(xcodebuild -project apple/Vein.xcodeproj -derivedDataPath "$tmp/derived")
release=(-configuration Release CODE_SIGNING_ALLOWED=NO)
# Catch SDK and target errors before spending time on a cold simulator.
for scheme in VeinMac VeinServer; do
    "${xb[@]}" -scheme "$scheme" -destination 'platform=macOS,arch=arm64' "${release[@]}" build
done
if [[ $mode == check ]]; then
    "${xb[@]}" -scheme Vein -destination 'generic/platform=iOS' "${release[@]}" build
fi
if [[ $mode != mac && ${VEIN_TEST_SIMULATOR:-0} == 1 ]]; then
    (
        root=$PWD
        mkdir "$tmp/display"
        cd "$tmp/display"
        cc=(clang -std=gnu11 -O2 -Wall -Wextra -DVEIN_RELEASE="\"$version\"" -c
            -I"$root/build" -I"$root/libs/common" -I"$root/libs/server" -I"$root/libs/client")
        link=(swiftc -parse-as-library -O "$root/libs/client/Crypto.swift")
        "${cc[@]}" "$root/tests/display.c" "$root/libs/server/"{server,devices,plat,nv12,videnc_none}.c "$root/libs/common/seal_sys.c"
        "${link[@]}" ./*.o "$root/build/libvein_core.a" -o test-display
        # Run the Mac client core alongside the iPhone, using its own device
        # invitation and actual CryptoKit implementation. Both define now_us.
        "${cc[@]}" -Dnow_us=plat_test_now "$root/libs/server/plat.c" -o test-plat.o
        "${cc[@]}" "$root/tests/access.c" "$root/libs/client/"{VeinCore,Sound,Decode}.c
        "${link[@]}" access.o devices.o test-plat.o VeinCore.o Sound.o Decode.o "$root/build/libvein_core.a" \
            -framework VideoToolbox -framework CoreMedia -framework CoreVideo -o test-access
    )
    python3 tests/simulator.py "$tmp/display/test-display" "${xb[@]}" -scheme Vein
elif [[ $mode != mac ]]; then
    "${xb[@]}" -scheme Vein -destination 'generic/platform=iOS Simulator' -configuration Debug build
fi
inspect() {
    python3 apple/check_bundle.py "$1" "$2" "$version" "$VEIN_BUILD_NUMBER"
    local program="${1%/*}/MacOS/Vein"
    if [[ $2 == co.upcastr.vein ]]; then program="${1%/*}/Vein"; fi
    if [[ $2 == co.upcastr.vein.server ]]; then program+=' Server'; fi
    test -x "$program"
    # Apple's lipo treats all arguments after -verify_arch as architectures.
    lipo "$program" -verify_arch arm64
}
if [[ $mode != mac ]]; then
    inspect "$tmp/derived/Build/Products/Debug-iphonesimulator/Vein.app/Info.plist" co.upcastr.vein
fi
if [[ $mode == check ]]; then
    inspect "$tmp/derived/Build/Products/Release-iphoneos/Vein.app/Info.plist" co.upcastr.vein
fi
folder=$tmp/package
mkdir "$folder"
for scheme in VeinMac VeinServer; do
    name=Vein id=co.upcastr.vein.mac
    if [[ $scheme == VeinServer ]]; then name='Vein Server' id=co.upcastr.vein.server; fi
    app="$folder/$name.app"
    ditto "$tmp/derived/Build/Products/Release/$name.app" "$app"
    inspect "$app/Contents/Info.plist" "$id"
    if [[ $mode == release ]]; then
        codesign --force --options runtime --timestamp --sign "$VEIN_MAC_IDENTITY" "$app"
        details=$(codesign -dv --verbose=4 "$app" 2>&1)
        grep -F 'Authority=Developer ID Application:' <<< "$details"
        grep -Fx "TeamIdentifier=$VEIN_TEAM" <<< "$details"
    else
        codesign --force --sign - "$app"
    fi
    codesign --verify --deep --strict --verbose=2 "$app"
done
cp LICENSE THIRD-PARTY-NOTICES.md assets/fonts/*-OFL.txt "$folder/"
ln -s /Applications "$folder/Applications"
cat > "$folder/Start here.txt" <<'TEXT'
Drag Vein to Applications to connect to other computers.
To share this Mac, drag Vein Server to Applications too. Open it, allow
Screen Recording and Accessibility, then choose Pair a device.
Use a new code for each phone or laptop. Keep Vein on a trusted network.
Help: https://blooddownunder.dev/vein/docs/index.html
TEXT
image=vein-$version-macos-arm64.dmg
if [[ $mode != release ]]; then image=vein-$version-macos-arm64-local.dmg; fi
hdiutil create -fs HFS+ -format UDZO -srcfolder "$folder" -volname "Vein Remote $version" "$tmp/$image"
if [[ $mode == release ]]; then
    codesign --timestamp --sign "$VEIN_MAC_IDENTITY" "$tmp/$image"
    xcrun notarytool submit "$tmp/$image" --key "$VEIN_API_KEY" --key-id "$VEIN_KEY_ID" --issuer "$VEIN_ISSUER" --wait
    xcrun stapler staple "$tmp/$image"
    xcrun stapler validate "$tmp/$image"
    codesign --verify --strict "$tmp/$image"
    spctl --assess --type open --context context:primary-signature "$tmp/$image"
fi
hdiutil verify "$tmp/$image"
mkdir "$tmp/mount"
hdiutil attach -readonly -nobrowse -mountpoint "$tmp/mount" "$tmp/$image"
mounted=$tmp/mount
[[ $(readlink "$mounted/Applications") == /Applications ]]
for file in "$folder"/*.txt "$folder"/*.md "$folder/LICENSE"; do
    cmp "$file" "$mounted/${file##*/}"
done
inspect "$mounted/Vein.app/Contents/Info.plist" co.upcastr.vein.mac
inspect "$mounted/Vein Server.app/Contents/Info.plist" co.upcastr.vein.server
for app in "$mounted"/*.app; do
    codesign --verify --deep --strict --verbose=2 "$app"
done
hdiutil detach "$mounted"
mounted=
if [[ $mode == release ]]; then
    umask 077
    "${xb[@]}" -scheme Vein -configuration Release -destination 'generic/platform=iOS' \
        -archivePath "$tmp/Vein.xcarchive" CODE_SIGN_STYLE=Manual DEVELOPMENT_TEAM="$VEIN_TEAM" \
        CODE_SIGN_IDENTITY='Apple Distribution' PROVISIONING_PROFILE_SPECIFIER="$VEIN_IOS_PROFILE" archive
    cat > "$tmp/export.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>method</key><string>app-store-connect</string>
<key>destination</key><string>export</string>
<key>signingStyle</key><string>manual</string>
<key>signingCertificate</key><string>Apple Distribution</string>
<key>teamID</key><string>$VEIN_TEAM</string>
<key>manageAppVersionAndBuildNumber</key><false/>
<key>provisioningProfiles</key><dict><key>co.upcastr.vein</key><string>$VEIN_IOS_PROFILE</string></dict>
</dict></plist>
PLIST
    xcodebuild -exportArchive -archivePath "$tmp/Vein.xcarchive" -exportPath "$tmp/export" -exportOptionsPlist "$tmp/export.plist"
    ditto -x -k "$tmp/export/Vein.ipa" "$tmp/inspect"
    app="$tmp/inspect/Payload/Vein.app"
    inspect "$app/Info.plist" co.upcastr.vein
    codesign --verify --deep --strict --verbose=2 "$app"
    codesign -dv --verbose=4 "$app" 2>&1 | grep -F 'Authority=Apple Distribution:'
    mkdir -p build/testflight
    mv "$tmp/export/Vein.ipa" "build/testflight/vein-$version-iphone.ipa"
fi
mv "$tmp/$image" "build/$image"
echo "Created $PWD/build/$image"
