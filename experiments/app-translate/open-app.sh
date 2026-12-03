#!/bin/sh
# Opens an installed Android app in Nestvane on a device and saves the screen every few seconds, to see
# when its first screen is drawn: generated/app-translate/<label>-<seconds>.png, and Android's log lines
# about the package in <label>-log.txt.
#   experiments/app-translate/open-app.sh <device udid> <package> <label> [step seconds, default 2] [steps, default 15]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
device=$1 package=$2 label=$3 step=${4:-2} steps=${5:-15}
out="$root/generated/app-translate"
bundle=com.atomsprout.nestvane
mkdir -p "$out"
taps="launch:$package:0:0"
i=0
while [ $i -lt $steps ]; do taps="$taps,shell2:0:0:$step"; i=$((i + 1)); done
taps="$taps,shell1:0:0:1"
command="logcat -d -v time | grep -E 'Displayed|Start proc .*$package|$package.*(FATAL|ANR)' > /data/media/0/nestvane-test/applog.txt"
xcrun devicectl device process launch --device "$device" --terminate-existing \
    --environment-variables "{\"NESTVANE_TEST_SWIPE\":\"1\",\"NESTVANE_TEST_TAPS\":\"$taps\",\"NESTVANE_TEST_SHELL1\":\"$command\",\"NESTVANE_TEST_SHELL2\":\"true\"}" \
    $bundle >/dev/null
sleep $((step * steps + 90))
fetch() {
    xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier $bundle \
        --source "$1" --destination "$2" >/dev/null 2>&1 || true
}
i=1
while [ $i -le $((steps + 1)) ]; do fetch "Documents/touch-tap-$((i + 1)).png" "$out/$label-$((i * step)).png"; i=$((i + 1)); done
fetch Documents/Android/nestvane-test/applog.txt "$out/$label-log.txt"
cat "$out/$label-log.txt" 2>/dev/null | tail -5
