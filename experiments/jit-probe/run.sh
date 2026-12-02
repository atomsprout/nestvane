#!/bin/sh
# Builds the JIT probe, runs it on a connected device, attaches the Mac's lldb once, and saves what the
# probe wrote to generated/jit-probe/<device>.txt. Before iOS 26 lldb attaches and detaches; from
# iOS 26 it answers the probe's `brk #0xf00d` requests (serve.py) and detaches when asked.
#   JITPROBE_TEAM=<team id> experiments/jit-probe/run.sh <device udid>
# The device must be unlocked. Uninstall afterwards: xcrun devicectl device uninstall app --device <udid> dev.nestvane.jitprobe.Probe
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
device=$1
out="$root/generated/jit-probe"
bundle=dev.nestvane.jitprobe.Probe
mkdir -p "$out"
(cd "$here" && xcodegen generate --quiet)
xcodebuild -project "$here/JITProbe.xcodeproj" -scheme Probe -configuration Release -destination generic/platform=iOS \
    -derivedDataPath "$out/build" -allowProvisioningUpdates build -quiet
xcrun devicectl device install app --device "$device" "$out/build/Build/Products/Release-iphoneos/Probe.app" >/dev/null
xcrun devicectl device process launch --device "$device" --terminate-existing --json-output "$out/launch.json" "$bundle" >/dev/null
pid=$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))['result']['process']['processIdentifier'])" "$out/launch.json")
result="$out/$device.txt"
fetch() {
    xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier "$bundle" \
        --source Documents/probe.txt --destination "$result" >/dev/null 2>&1 || true
}
until fetch; grep -q "waiting for a debugger" "$result" 2>/dev/null; do sleep 5; done
major=$(sed -n 's/.*iOS \([0-9]*\)\..*/\1/p' "$result" | head -1)
mode=; [ "$major" -lt 26 ] && mode=plain
xcrun lldb -o "device select $device" -o "device process attach -p $pid" -o "script import time; time.sleep(8)" \
    -o "command script import $here/serve.py" -o "jitserve $mode" -o quit 2>&1 | grep "serve\]" || true
until fetch; grep -q "probe done\|no debugger" "$result" 2>/dev/null; do sleep 5; done
cat "$result"
