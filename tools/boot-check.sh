#!/bin/zsh
# The check that comes before every release: Android's start must not get slower.
#
#   tools/boot-check.sh <device UDID> [--record]
#
# Starts the installed app six times, an iPhone 14 eleven times (its starts differ more, and now and then
# one takes half as long again: with five of them two such starts decide the result; BOOT_CHECK_STARTS
# sets another number). The first start may be a cold one and is only reported; the median of the
# others, from launch to the Android home screen, is compared with the baseline of the same
# kind of device in results/boot-baseline.txt. Starts of one build differ by a few per cent, so a median
# within 10% of the baseline counts as level with it and passes; 10% or more slower fails (exit status 1).
# With --record a result that is not slower than the baseline becomes the new baseline; one that is
# level but slower passes and is not recorded, so the bar does not creep up a few per cent at a time.
# A device that is not thermally nominal
# is not measured: numbers from a hot device say nothing. It rests a minute between starts; the whole
# check takes about ten minutes, twenty with eleven starts.
#
# BOOT_CHECK_ENV='"NAME":"value",...' adds settings to every start, for comparing one change on and off
# with the same build; such a run is not a release check and is never recorded.
# BOOT_CHECK_ARGS='-TabletLayout NO' gives the app arguments, for the same purpose; do not record such a run.
#
# Compare like with like: the same device, the same apps installed (more apps, slower start), the device
# cooled down and left alone during the run. Build and install the app first (tools/regress-device.sh
# does both). The phone has to be unlocked and has to stay so.
set -uo pipefail
cd "${0:A:h}/.."
device=${1:?usage: boot-check.sh <device UDID> [--record]}
record=${2:-}
bundle=com.atomsprout.nestvane
out=${NESTVANE_BOOT_CHECK_OUT:-generated/boot-check}
baseline=results/boot-baseline.txt
mkdir -p $out

model=$(xcrun devicectl list devices 2>/dev/null | grep "$device" | grep -o '([A-Za-z]*[0-9]*,[0-9]*)' | tr -d '()')
[[ -n "$model" ]] || { echo "device $device not found"; exit 2; }
version=$(grep 'MARKETING_VERSION:' project.yml | tail -1 | sed 's/.*"\(.*\)".*/\1/')
commit=$(git rev-parse --short HEAD)

starts=${BOOT_CHECK_STARTS:-$([[ $model == iPhone14,7 ]] && echo 11 || echo 6)}
times=() memories=()
for start in $(seq 1 $starts); do
    # A rest between starts, with the app ended: an iPhone 14 gets warm after four starts in a row.
    if (( start > 1 )); then
        ${0:A:h}/end-app.sh $device $bundle
        sleep 60
    fi
    # A start with the screen off leaves the app behind the lock screen, where it is given less of the
    # processor: that start woke the screen, so it is made again, twice at most, and not counted.
    # An app that stays "not active" through that has something of the system's over it (after a
    # restart of the phone, an alert that only its owner can answer): it is in front all the same and
    # runs as fast, so the start is measured and the line says so. One in the background is not measured.
    for attempt in 1 2 3; do
        # devicectl now and then says it could not determine the process identifier of an app it did
        # start (an iPad Air, 2026-12-05): that start is made again.
        for try in 1 2 3; do
            xcrun devicectl device process launch --device $device --terminate-existing \
                --environment-variables "{\"NESTVANE_INIT_SNAPSHOT_SECONDS\":\"25\"${BOOT_CHECK_ENV:+,$BOOT_CHECK_ENV}}" -- $bundle ${=BOOT_CHECK_ARGS:-} > $out/launch.log 2>&1 && break
            grep -q "could not be determined" $out/launch.log && [[ $try -lt 3 ]] && { sleep 3; continue; }
            echo "launch failed (is the device unlocked?): see $out/launch.log"; exit 2
        done
        sleep 6
        rm -f $out/boot-milestones.txt
        xcrun devicectl device copy from --device $device --domain-type appDataContainer --domain-identifier $bundle \
            --source Documents/boot-milestones.txt --destination $out/boot-milestones.txt > /dev/null 2>&1
        head -1 $out/boot-milestones.txt 2>/dev/null | grep -q 'app not active\|app in the background' || break
        [[ -n "${covered:-}" ]] && break
        (( attempt == 3 )) && { covered=1; break; }
        echo "start $start: the app was not in front (screen off?); starting it again"
        ${0:A:h}/end-app.sh $device $bundle
        sleep 20
    done
    sleep 30
    for file in boot-milestones.txt guest-live.txt; do
        rm -f $out/$file
        xcrun devicectl device copy from --device $device --domain-type appDataContainer --domain-identifier $bundle \
            --source Documents/$file --destination $out/$file > /dev/null 2>&1
    done
    if head -1 $out/boot-milestones.txt 2>/dev/null | grep -q 'low power mode'; then
        echo "start $start: the device is in Low Power Mode, which slows it; turn that off and run this again"
        exit 2
    fi
    if head -1 $out/boot-milestones.txt 2>/dev/null | grep -q 'app in the background'; then
        echo "start $start: the app is in the background; bring it to the front and run this again"
        exit 2
    fi
    note=""
    head -1 $out/boot-milestones.txt 2>/dev/null | grep -q 'app not active' && note=" (the app was not active: something of the system's is over it)"
    thermal=$(head -1 $out/boot-milestones.txt 2>/dev/null | sed 's/.*thermal //; s/ | pages read.*//; s/ | app not active//')
    pages=$(head -1 $out/boot-milestones.txt 2>/dev/null | sed -n 's/.*pages read from storage \([0-9]*\).*/\1/p')
    if [[ "$thermal" != "nominal → nominal" ]]; then
        echo "start $start: thermal state '$thermal'; let the device cool down and run this again"
        exit 2
    fi
    home=$(grep -a 'Displayed com.android.launcher3' $out/boot-milestones.txt | tail -1 | sed 's/^\[\([0-9]*\) ms\].*/\1/')
    memory=$(grep -a 'iOS physical footprint bytes' $out/guest-live.txt 2>/dev/null | head -1 | awk '{printf "%.2f", $NF / 1e9}')
    [[ -n "$home" ]] || { echo "start $start: the home screen was not reached within 36 s"; exit 1; }
    echo "start $start: $home ms to the home screen, $memory GB${pages:+, $pages pages read from storage}$note"
    # A start far slower than the others (20 s on an iPhone 14 now and then) leaves what it logged.
    if (( home > 15000 )); then
        cp $out/boot-milestones.txt $out/slow-start-$start-milestones.txt
        cp $out/guest-live.txt $out/slow-start-$start-live.txt 2>/dev/null || true
    fi
    if (( start > 1 )); then times+=($home); memories+=($memory); fi
done

# The middle one, or the mean of the two in the middle.
middle() { sort -n | awk -v f="$1" '{ v[NR] = $1 } END { printf f, NR % 2 ? v[(NR + 1) / 2] : (v[NR / 2] + v[NR / 2 + 1]) / 2 }'; }
median=$(printf '%s\n' $times | middle '%.0f')
memory=$(printf '%s\n' $memories | middle '%.2f')
echo "$model, version $version ($commit): median of starts 2-$starts is $median ms, $memory GB"
previous=$(grep -v '^#' $baseline 2>/dev/null | awk -v model=$model '$1 == model' | tail -1)
if [[ -n "$previous" ]]; then
    best=$(echo $previous | awk '{print $3}')
    echo "baseline: $previous"
    percent=$(awk -v m=$median -v b=$best 'BEGIN { printf "%+.1f", (m - b) * 100 / b }')
    if (( median * 100 >= best * 110 )); then
        echo "FAILED: $median ms is $percent% against the baseline's $best ms, 10% or more slower. Find out why before releasing."
        exit 1
    fi
    if (( median > best )); then
        echo "passed: level with the baseline ($median ms against $best ms, $percent%; within 10% counts as the same)"
        level=1
    else
        echo "passed: not slower than the baseline ($median ms against $best ms, $percent%)"
    fi
else
    echo "no baseline for $model yet"
fi
if [[ -n "${BOOT_CHECK_ENV:-}" ]]; then
    echo "with $BOOT_CHECK_ENV: not recorded"
elif [[ "$record" == "--record" && -n "${level:-}" ]]; then
    echo "not recorded: the baseline stays at $best ms"
elif [[ "$record" == "--record" ]]; then
    echo "$model $version $median $memory $(date +%Y-%m-%d) $commit" >> $baseline
    echo "recorded in $baseline"
fi
