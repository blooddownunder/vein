#!/bin/zsh
# On the Mac: builds the signed app in the login session (SSH cannot reach the signing key) and puts it in /Applications.
# usage: deploy-mac.sh [KEYFILE]   saves the key for the default connection in the keychain
set -u
K=${1:+${1:A}}; W=$(mktemp -d); L=co.upcastr.vein.build; H=${0:A:h}; A=/Applications/Vein.app
pgrep -qf "^$A/Contents/MacOS/Vein" && { echo "Vein is running: quit it first"; exit 1; }
cat > $W/job.sh <<X
$H/build.sh mac && rm -rf $A && ditto $H/build/Build/Products/Release/Vein.app $A || exit 1
[ -z "$K" ] || VEIN_IMPORT=1 VEIN_KEY="\$(cat "$K")" $A/Contents/MacOS/Vein
X
cat > $W/job.plist <<X
<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict><key>Label</key><string>$L</string><key>RunAtLoad</key><true/>
<key>ProgramArguments</key><array><string>/bin/zsh</string><string>-lc</string><string>zsh $W/job.sh &gt; $W/log 2&gt;&amp;1; echo \$? &gt; $W/done</string></array></dict></plist>
X
launchctl bootstrap gui/$(id -u) $W/job.plist
for i in {1..300}; do [ -f $W/done ] && break; sleep 1; done
launchctl bootout gui/$(id -u)/$L 2>/dev/null
R=$(cat $W/done 2>/dev/null || echo timeout); grep -E "error:|BUILD" $W/log | tail -5; rm -rf $W
echo "exit $R"; [ "$R" = 0 ]
