#!/bin/sh
# Print a launchd agent plist that runs the driver at login and keeps it running.
# Usage: make-plist.sh LABEL BINARY LOGFILE [driver options...]
set -eu
label=$1 bin=$2 log=$3
shift 3

xml() { printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g'; }

cat <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key>
    <string>$(xml "$label")</string>
    <key>ProgramArguments</key>
    <array>
        <string>$(xml "$bin")</string>
EOF
for arg in "$@"; do
    printf '        <string>%s</string>\n' "$(xml "$arg")"
done
cat <<EOF
    </array>
    <key>RunAtLoad</key>
    <true/>
    <key>KeepAlive</key>
    <true/>
    <key>ThrottleInterval</key>
    <integer>10</integer>
    <key>ProcessType</key>
    <string>Interactive</string>
    <key>StandardOutPath</key>
    <string>$(xml "$log")</string>
    <key>StandardErrorPath</key>
    <string>$(xml "$log")</string>
</dict>
</plist>
EOF
