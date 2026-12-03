#!/bin/sh
# Runs the stand-in for an app's native code (build.sh) in Android on a device with Nestvane installed,
# three times, and prints the times: interpreted, unless its translation (tools/translate-extra.py) is
# in Nestvane's Library/Translations. Android's apps and data are kept.
#   experiments/app-translate/run.sh <device udid> [scale, default 2000] [seconds to wait, default 120]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
device=$1
scale=${2:-2000}
wait=${3:-120}
out="$root/generated/app-translate"
bundle=com.atomsprout.nestvane
put() {
    xcrun devicectl device copy to --device "$device" --domain-type appDataContainer --domain-identifier $bundle \
        --source "$out/$1" --destination "Documents/Android/nestvane-test/$1" >/dev/null
}
put bench
put libbench.so
command="cd /data/local/tmp && cp /data/media/0/nestvane-test/bench /data/media/0/nestvane-test/libbench.so . && chmod 755 bench libbench.so && for i in 1 2 3; do ./bench $scale; done"
xcrun devicectl device process launch --device "$device" --terminate-existing \
    --environment-variables "{\"NESTVANE_TEST_SWIPE\":\"1\",\"NESTVANE_TEST_TAPS\":\"shell1:0:0:$wait\",\"NESTVANE_TEST_SHELL1\":\"$command\"}" \
    $bundle >/dev/null
sleep $((wait + 40))
rm -f "$out/shell.txt"
xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier $bundle \
    --source Documents/Android/nestvane-test/shell.txt --destination "$out/shell.txt" >/dev/null 2>&1 || true
cat "$out/shell.txt" 2>/dev/null || echo "no shell.txt"
