#!/bin/sh
# Opens WeChat Read in Nestvane on a device, taps its 阅读 tab after 10 s, and prints from Android's log
# how long after its process started the main activity was started and shown, Chromium (its WebView)
# first logged, and the reading page reported itself ready. Keeps the log in the scratch directory given.
#   experiments/app-translate/measure-weread.sh <device udid> <label> <directory> [more environment]
set -eu
device=$1 label=$2 dir=$3 environment=${4:-}
bundle=com.atomsprout.nestvane
for attempt in 1 2 3; do
    xcrun devicectl device process launch --device "$device" --terminate-existing --environment-variables \
        "{\"NESTVANE_TEST_SWIPE\":\"1\",\"NESTVANE_TEST_TAPS\":\"launch:com.tencent.weread:0:10,124:938:100:40\",\"NESTVANE_LOG_ALL\":\"1\"${environment:+,$environment}}" \
        $bundle >/dev/null 2>&1 && break
    sleep 5
done
sleep 120
xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier $bundle \
    --source Documents/boot-progress.txt --destination "$dir/log-$label.txt" >/dev/null 2>&1
python3 - "$dir/log-$label.txt" "$label" <<'PY'
import re, sys
times, died, spent = {}, None, []
for line in open(sys.argv[1], errors="replace"):
    match = re.match(r"\[(\d+) ms\] (.*)", line)
    if not match:
        continue
    ms, text = int(match.group(1)), match.group(2)
    if "Start proc" in text and ":com.tencent.weread/" in text:
        times.setdefault("start", ms)
    elif "START u0" in text and "WeReadFragmentActivity" in text:
        times.setdefault("main started", ms)
    elif "Displayed com.tencent.weread/.WeReadFragmentActivity" in text:
        times.setdefault("main shown", ms)
    elif "reportPageReady" in text:
        times.setdefault("reading page ready", ms)
    elif text.startswith("chromium") and "start" in times:
        times.setdefault("chromium", ms)
    elif "Process com.tencent.weread " in text and "has died" in text:
        died = ms
    elif "InputDispatcher" in text and "com.tencent.weread" in text and " spent " in text:
        spent.append(int(re.search(r" spent (\d+)ms", text).group(1)))
start = times.pop("start", None)
if start is None:
    print(sys.argv[2], "WeChat Read did not start"); sys.exit()
parts = ["%s %.1f s" % (name, (ms - start) / 1000) for name, ms in times.items()]
if spent: parts.append("input events slower than Android allows: %d, longest %.1f s" % (len(spent), max(spent) / 1000))
if died: parts.append("DIED at %.1f s" % ((died - start) / 1000))
print(sys.argv[2] + ": " + ", ".join(parts))
PY
