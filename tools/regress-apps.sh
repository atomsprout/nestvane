#!/bin/zsh
# The regression with apps, the "25/25" of the release notes: seven apps opened in turn for three rounds,
# Settings before each round and at the end, and after each start the app that Android says is in front.
#
#   tools/regress-apps.sh <device UDID> [more environment, as '"NAME":"value",...']
#
# The installed build is used as it is (tools/regress-device.sh builds and installs). The seven apps have
# to be installed in Android: Fossify Clock, Feeder, AntennaPod, Element, Telegram (the web build),
# Wikipedia and the WebView test app (dev.nestvane.webview). The device has to be unlocked and has to
# stay so; the run takes about eight minutes. Prints how many of the 25 checks found the right app in
# front, the apps Nestvane ended for lack of address space, and fatal signals, exceptions and ANRs from
# Android's log. Results are left in generated/regress-apps/, or in $NESTVANE_REGRESS_OUT (to run two devices at once).
# Exit 0: all 25 right. 1: not all. 2: the run is not valid, as iOS put the app in the background meanwhile.
set -uo pipefail
cd "${0:A:h}/.."
device=${1:?usage: regress-apps.sh <device UDID> [more environment]}
more=${2:-}
bundle=com.atomsprout.nestvane
out=${NESTVANE_REGRESS_OUT:-generated/regress-apps}
rm -rf $out && mkdir -p $out
apps=(org.fossify.clock com.nononsenseapps.feeder de.danoeh.antennapod im.vector.app org.telegram.messenger.web org.wikipedia dev.nestvane.webview)
taps="home:0:0:8"
for round in 1 2 3; do
    taps+=",launch:com.android.settings:0:8,shell1:0:0:2"
    for app in $apps; do taps+=",launch:$app:0:12,shell1:0:0:2"; done
done
taps+=",launch:com.android.settings:0:8,shell1:0:0:2"
environment=$(python3 -c 'import json, sys
settings = {"NESTVANE_TEST_SWIPE": "1", "NESTVANE_INIT_SNAPSHOT_SECONDS": "405",
            "NESTVANE_LOG_MATCH": "Nestvane: ended,Nestvane: the index,Fatal signal,FATAL EXCEPTION,ANR in,Displayed",
            "NESTVANE_TEST_TAPS": sys.argv[1],
            "NESTVANE_TEST_SHELL1": "dumpsys activity activities | grep -m1 topResumedActivity >> /data/media/0/nestvane-test/fg.txt"}
if sys.argv[2]: settings.update(json.loads("{" + sys.argv[2] + "}"))
print(json.dumps(settings))' "$taps" "$more")
# The list of apps in front starts empty.
xcrun devicectl device copy to --device $device --domain-type appDataContainer --domain-identifier $bundle \
    --source /dev/null --destination Documents/Android/nestvane-test/fg.txt >/dev/null 2>&1
# guest-live.txt is written 405 s in: an old one must not pass for this run's.
xcrun devicectl device copy to --device $device --domain-type appDataContainer --domain-identifier $bundle \
    --source /dev/null --destination Documents/guest-live.txt >/dev/null 2>&1
# $NESTVANE_REGRESS_ARGS: arguments for the app, such as "-TabletLayout NO".
# devicectl now and then says it could not determine the process identifier, and then the app is not
# running (an iPad Air, 2026-12-05, each time the app had just been ended after a long session):
# the start is made again.
for try in 1 2 3; do
    xcrun devicectl device process launch --device $device --terminate-existing --environment-variables "$environment" \
        -- $bundle ${=NESTVANE_REGRESS_ARGS:-} > $out/launch.log 2>&1 && break
    grep -q "could not be determined" $out/launch.log && [[ $try -lt 3 ]] && { sleep 5; continue; }
    echo "launch failed (is the device unlocked?): see $out/launch.log"; exit 1
done
sleep 420
for file in boot-progress.txt boot-milestones.txt guest-live.txt app-state.txt Android/nestvane-test/fg.txt; do
    xcrun devicectl device copy from --device $device --domain-type appDataContainer --domain-identifier $bundle \
        --source Documents/$file --destination $out/${file:t} >/dev/null 2>&1
done
expected=()
for round in 1 2 3; do expected+=(com.android.settings $apps); done
expected+=(com.android.settings)
checked=0 right=0
while read -r line; do
    checked=$((checked + 1))
    want=${expected[$checked]:-}
    if [[ -n "$want" && "$line" == *"$want/"* ]]; then right=$((right + 1)); else echo "check $checked: wanted $want, got: ${line:0:140}"; fi
done < $out/fg.txt
echo "in front: $right/${#expected} (lines $checked)"
# The app's memory 405 s in, with the last apps open, and the most it had (guest-live.txt).
awk '/iOS physical footprint bytes/ && !/peak/ { now = $NF } /peak iOS physical footprint/ { peak = $NF }
     /limit remaining/ { left = $NF }
     END { if (peak) printf "memory: %.2f GB at the end, %.2f GB at most, %.2f GB below the limit of iOS\n", now / 1e9, peak / 1e9, left / 1e9 }' $out/guest-live.txt 2>/dev/null
# What iOS did to the app meanwhile (left the foreground, suspended): a run that stops with that is not Android's.
[[ $(grep -c "" $out/app-state.txt 2>/dev/null) -gt 1 ]] && { echo "the app's state changed during the run:"; sed 1d $out/app-state.txt; }
# In the background iOS suspends the app, and Android with it: such a run says nothing about Nestvane
# (another app was started on the device, or somebody used it). Exit 2, to be run again.
if [[ $right -ne ${#expected} ]] && grep -q "in the background" $out/app-state.txt 2>/dev/null; then
    echo "NOT VALID: the app was put in the background during the run, and stopped there. Run it again with the device left alone."
    exit 2
fi
echo "ended by Nestvane: $(grep -a -c 'Nestvane: ended' $out/boot-progress.txt)"
grep -a 'Nestvane: ended' $out/boot-progress.txt | cut -c1-160
echo "index of waiting threads wrong: $(grep -a -c 'Nestvane: the index' $out/boot-progress.txt)"
echo "fatal signals, exceptions, ANRs: $(grep -a -c 'Fatal signal\|FATAL EXCEPTION\|ANR in' $out/boot-progress.txt)"
grep -a 'Fatal signal\|FATAL EXCEPTION\|ANR in' $out/boot-progress.txt | cut -c1-160 | head
[[ $right -eq ${#expected} ]]
