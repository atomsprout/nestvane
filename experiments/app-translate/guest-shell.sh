#!/bin/sh
# Starts Nestvane on a device, runs one command in Android as the shell user once the launcher is up,
# and prints its output (Documents/Android/nestvane-test/shell.txt). Android's apps and data are kept.
#   experiments/app-translate/guest-shell.sh <device udid> <command> [seconds to wait, default 120] [more environment]
set -eu
device=$1 command=$2 wait=${3:-120} environment=${4:-}
bundle=com.atomsprout.nestvane
out=$(mktemp -d)
escaped=$(printf "%s" "$command" | sed 's/\\/\\\\/g; s/"/\\"/g')
for attempt in 1 2 3; do
    xcrun devicectl device process launch --device "$device" --terminate-existing \
        --environment-variables "{\"NESTVANE_TEST_SWIPE\":\"1\",\"NESTVANE_TEST_TAPS\":\"shell1:0:0:$wait\",\"NESTVANE_TEST_SHELL1\":\"$escaped\"${environment:+,$environment}}" \
        $bundle >/dev/null 2>&1 && break
    sleep 5
done
sleep $((wait + 40))
xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier $bundle \
    --source Documents/Android/nestvane-test/shell.txt --destination "$out/shell.txt" >/dev/null 2>&1 || true
cat "$out/shell.txt" 2>/dev/null || echo "no shell.txt"
rm -rf "$out"
