#!/bin/zsh
# On the Mac: builds the signed "Vein Server" in the login session (SSH cannot reach the signing key), puts it in /Applications and opens it.
set -u
W=$(mktemp -d); L=co.upcastr.vein.server.build; H=${0:A:h}; A="/Applications/Vein Server.app"
cat > $W/job.sh <<X
$H/build.sh server || exit 1
osascript -e 'tell application id "co.upcastr.vein.server" to quit' 2>/dev/null; sleep 1
rm -rf "$A" && ditto "$H/build/Build/Products/Release/Vein Server.app" "$A" && open "$A"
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
