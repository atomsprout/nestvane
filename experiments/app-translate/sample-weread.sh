#!/bin/sh
# As measure-weread.sh, with Nestvane's own sampler on: prints the times, and from the snapshot at 75 s
# (Documents/guest-live.txt) how many guest instructions ran and how often translated code faulted and
# was left to the interpreter.
#   experiments/app-translate/sample-weread.sh <device udid> <label> <directory>
set -eu
device=$1 label=$2 dir=$3
bundle=com.atomsprout.nestvane
here=$(cd "$(dirname "$0")" && pwd)
for attempt in 1 2 3; do
    xcrun devicectl device process launch --device "$device" --terminate-existing --environment-variables \
        '{"NESTVANE_TEST_SWIPE":"1","NESTVANE_TEST_TAPS":"launch:com.tencent.weread:0:10,124:938:100:5,374:938:100:5,124:938:100:40","NESTVANE_LOG_ALL":"1","NESTVANE_INIT_SAMPLE_CODE":"1","NESTVANE_INIT_SNAPSHOT_SECONDS":"25"}' \
        $bundle >/dev/null 2>&1 && break
    sleep 5
done
sleep 79
xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier $bundle \
    --source Documents/guest-live.txt --destination "$dir/live-$label.txt" >/dev/null 2>&1
sleep 35
xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier $bundle \
    --source Documents/boot-progress.txt --destination "$dir/log-$label.txt" >/dev/null 2>&1
sed -n '/^python3 - /,/^PY$/p' "$here/measure-weread.sh" | sed '1d;$d' > "$dir/parse.py"
python3 "$dir/parse.py" "$dir/log-$label.txt" "$label"
for pattern in "Android init at [0-9]* ms, [0-9]* guest instructions" "memory given on first touch [0-9]*" \
    "interpreted after a fault [0-9]*" "native faults: null [0-9]*, across runs [0-9]*, not mapped [0-9]*, in a run [0-9]*, no guest memory [0-9]*" \
    "native execution time: [0-9]* ms in guest code"; do
    grep -o "$pattern" "$dir/live-$label.txt" | head -1
done
