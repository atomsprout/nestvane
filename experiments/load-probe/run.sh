#!/bin/sh
# Builds the load probe, installs it, copies test libraries into its Documents/libs (after installing,
# so they are not part of the app), launches it and saves what it wrote to generated/load-probe/<device>.txt.
#   LOADPROBE_TEAM=<team id> LOADPROBE_IDENTITY=<SHA-1 of the team's Apple Development identity> \
#     experiments/load-probe/run.sh <device udid> [MiB of code in the big library, default 128]
# The device must be unlocked. Uninstall afterwards:
#   xcrun devicectl device uninstall app --device <udid> dev.nestvane.loadprobe.Probe
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
device=$1
mib=${2:-128}
out="$root/generated/load-probe"
bundle=dev.nestvane.loadprobe.Probe
libs="$out/libs"
mkdir -p "$out"
rm -rf "$libs" "$out/signed"; mkdir -p "$out/signed"
python3 "$here/make-libs.py" "$libs" "$mib" 2>/dev/null
sign() { cp "$libs/$2.dylib" "$out/signed/$1.dylib"; [ -n "$3" ] && codesign -f -s "$3" "$out/signed/$1.dylib" 2>/dev/null; true; }
sign a-team-small small "$LOADPROBE_IDENTITY"
sign b-adhoc-small small -
sign c-unsigned-small small ""
sign d-team-big big "$LOADPROBE_IDENTITY"
(cd "$here" && xcodegen generate --quiet)
xcodebuild -project "$here/LoadProbe.xcodeproj" -scheme Probe -configuration Release -destination generic/platform=iOS \
    -derivedDataPath "$out/build" -allowProvisioningUpdates build -quiet
xcrun devicectl device install app --device "$device" "$out/build/Build/Products/Release-iphoneos/Probe.app" >/dev/null
for f in "$out"/signed/*.dylib; do
    xcrun devicectl device copy to --device "$device" --domain-type appDataContainer --domain-identifier "$bundle" \
        --source "$f" --destination "Documents/libs/$(basename "$f")" >/dev/null
done
xcrun devicectl device process launch --device "$device" --terminate-existing "$bundle" >/dev/null
result="$out/$device.txt"
rm -f "$result"
fetch() {
    xcrun devicectl device copy from --device "$device" --domain-type appDataContainer --domain-identifier "$bundle" \
        --source Documents/probe.txt --destination "$result" >/dev/null 2>&1 || true
}
tries=0
until fetch; grep -q "probe done" "$result" 2>/dev/null; do
    sleep 3; tries=$((tries + 1)); [ $tries -gt 40 ] && break
done
cat "$result"
