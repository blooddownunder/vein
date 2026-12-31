#!/bin/zsh
# On the Mac: makes the project and builds it. usage: build.sh sim|device|mac|mac-debug|server|server-debug
set -eu
cd "${0:h}"
[ -f ../clients/ios/Assets.xcassets/AppIcon.appiconset/icon.png ] || swift icon.swift ../clients/ios/Assets.xcassets/AppIcon.appiconset/icon.png
M=../clients/macos/Assets.xcassets/AppIcon.appiconset
[ -f $M/Contents.json ] || { mkdir -p $M; echo '{"info":{"version":1,"author":"xcode"}}' > ../clients/macos/Assets.xcassets/Contents.json; swift icon.swift --mac $M; }
VEIN_TEAM=${VEIN_TEAM:-} VEIN_HOST= VEIN_NAME=
if [[ -f local.env && ${VEIN_DISTRIBUTION:-0} != 1 ]]; then . ./local.env; fi
VEIN_VERSION_NAME=$(cat ../VERSION)
VEIN_BUILD_NUMBER=${VEIN_BUILD_NUMBER:-1}
export VEIN_TEAM VEIN_HOST VEIN_NAME VEIN_VERSION_NAME VEIN_BUILD_NUMBER
xcodegen generate --quiet
if [ "$1" = project ]; then
  exit 0
elif [ "$1" = sim ]; then
  xcodebuild -project Vein.xcodeproj -scheme Vein -configuration Debug -sdk iphonesimulator -destination "generic/platform=iOS Simulator" -derivedDataPath build build
elif [ "$1" = mac ]; then
  xcodebuild -project Vein.xcodeproj -scheme VeinMac -configuration Release -destination "platform=macOS,arch=arm64" -derivedDataPath build -allowProvisioningUpdates build
elif [ "$1" = server ]; then
  xcodebuild -project Vein.xcodeproj -scheme VeinServer -configuration Release -destination "platform=macOS,arch=arm64" -derivedDataPath build -allowProvisioningUpdates build
elif [ "$1" = server-debug ]; then
  xcodebuild -project Vein.xcodeproj -scheme VeinServer -configuration Debug -destination "platform=macOS,arch=arm64" -derivedDataPath build CODE_SIGN_IDENTITY=- CODE_SIGN_STYLE=Manual DEVELOPMENT_TEAM= build
elif [ "$1" = mac-debug ]; then
  xcodebuild -project Vein.xcodeproj -scheme VeinMac -configuration Debug -destination "platform=macOS,arch=arm64" -derivedDataPath build CODE_SIGN_IDENTITY=- CODE_SIGN_STYLE=Manual DEVELOPMENT_TEAM= build
else
  xcodebuild -project Vein.xcodeproj -scheme Vein -configuration Release -destination "generic/platform=iOS" -derivedDataPath build -allowProvisioningUpdates build
fi
