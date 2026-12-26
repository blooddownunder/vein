#!/bin/zsh
# On the Mac: builds in the login session (SSH cannot reach the signing key) and installs over Wi-Fi. usage: deploy.sh DEVICE-UDID
set -u
D=$1; W=$(mktemp -d); L=co.upcastr.vein.build; H=${0:A:h}
cat > $W/job.plist <<X
<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict><key>Label</key><string>$L</string><key>RunAtLoad</key><true/>
<key>ProgramArguments</key><array><string>/bin/zsh</string><string>-lc</string><string>$H/build.sh device &gt; $W/log 2&gt;&amp;1; echo \$? &gt; $W/done</string></array></dict></plist>
X
launchctl bootstrap gui/$(id -u) $W/job.plist
for i in {1..300}; do [ -f $W/done ] && break; sleep 1; done
launchctl bootout gui/$(id -u)/$L 2>/dev/null
R=$(cat $W/done 2>/dev/null || echo timeout); grep -E "error:|BUILD" $W/log | tail -5; rm -rf $W
[ "$R" = 0 ] || exit 1
xcrun devicectl device install app --device $D $H/build/Build/Products/Release-iphoneos/Vein.app 2>&1 | grep -E "App installed|bundleID|ERROR|error"
