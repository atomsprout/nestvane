#!/bin/sh
# Opens WeChat Read in Nestvane on a device (as measure-weread.sh) and records a Time Profiler trace of
# Nestvane for 60 s from its start.
#   experiments/app-translate/profile-weread.sh <device udid> <output .trace> [more environment]
set -eu
device=$1 output=$2 environment=${3:-}
bundle=com.atomsprout.nestvane
for attempt in 1 2 3; do
    xcrun devicectl device process launch --device "$device" --terminate-existing --environment-variables \
        "{\"NESTVANE_TEST_SWIPE\":\"1\",\"NESTVANE_TEST_TAPS\":\"launch:com.tencent.weread:0:10,124:938:100:40\",\"NESTVANE_LOG_ALL\":\"1\"${environment:+,$environment}}" \
        $bundle >/dev/null 2>&1 && break
    sleep 5
done
pid=$(xcrun devicectl device info processes --device "$device" 2>/dev/null | awk '/nestvane-native.app\/nestvane-native/ {print $1; exit}')
xcrun xctrace record --template "Time Profiler" --device "$device" --attach "$pid" --time-limit 60s --output "$output" 2>&1 | tail -1
