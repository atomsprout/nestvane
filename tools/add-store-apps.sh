#!/bin/zsh
# Puts the app stores Nestvane comes with into the guest root:
#   F-Droid, which fixtures/android17-stores.sh installs as an ordinary app after the first start;
#   microG Services, microG Companion and Aurora Store, which the runtime leaves out of the guest unless
#   the person has turned on Google services in the app's settings (NESTVANE_GOOGLE_SERVICES=1).
# Each is the publisher's own build, checked against the hash pinned here (F-Droid's and microG's indexes
# give the same). Their native libraries for arm64 are unpacked beside them, as a system app needs.
# fixtures/android17-stores.sh grants what they need after each boot.
#   add-store-apps.sh <guest root>
set -euo pipefail
root=${1:?usage: add-store-apps.sh <guest root>}
root=${root:A}
cd "${0:A:h}/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

add() {
    local name=$1 url=$2 sum=$3
    curl -sSfL -o "$work/$name.apk" "$url"
    echo "$sum  $work/$name.apk" | shasum -a 256 -c --quiet
    local directory="$root/product/app/$name"
    rm -rf "$directory"
    mkdir -p "$directory"
    cp "$work/$name.apk" "$directory/$name.apk"
    if unzip -l "$work/$name.apk" 'lib/arm64-v8a/*' > /dev/null 2>&1; then
        mkdir -p "$directory/lib/arm64"
        unzip -q -j "$work/$name.apk" 'lib/arm64-v8a/*' -d "$directory/lib/arm64"
    fi
    echo "$name: $(stat -f %z "$work/$name.apk") bytes"
}

# F-Droid 2.0.3 (GPL-3.0-or-later; source at https://gitlab.com/fdroid/fdroidclient). Not a system app:
# as one it cost the iPhone 14 a few hundred milliseconds at every start (1.28). fixtures/android17-stores.sh
# installs it as an ordinary app after the first start, which stays stopped until the person opens it.
curl -sSfL -o "$work/FDroid.apk" https://f-droid.org/repo/org.fdroid.fdroid_2000053.apk
echo "dac55a0d17b1edf7e7286b48cfbd70c7c52fbb32a00af062c68830a437c47959  $work/FDroid.apk" | shasum -a 256 -c --quiet
rm -rf "$root/product/app/FDroid"
mkdir -p "$root/system/etc/nestvane"
cp "$work/FDroid.apk" "$root/system/etc/nestvane/FDroid.apk"
echo "FDroid: $(stat -f %z "$work/FDroid.apk") bytes, installed after the first start"
# microG Services and Companion 0.3.18 (Apache-2.0; source at https://github.com/microg/GmsCore).
add MicroGServices https://microg.org/fdroid/repo/com.google.android.gms-252432036.apk \
    1094fa60ace2367ac52bd08d1bd4f33fa8144ba930e355121b28234b8ebbf382
add MicroGCompanion https://microg.org/fdroid/repo/com.android.vending-84022636.apk \
    3f1bde2f72bca746fbb53b61a32c2a85fcb026f886ee96d6fe9a05de9a6c6d5b
# Aurora Store 4.8.4 (GPL-3.0; source at https://gitlab.com/AuroraOSS/AuroraStore).
add AuroraStore https://f-droid.org/repo/com.aurora.store_76.apk \
    fd9c75d90d0f4a7c132b9b4a5a2cf1992a45e03b8d8ff988b7dcfbc0db2c4d11

mkdir -p "$root/system/etc/nestvane"
cp fixtures/android17-stores.sh "$root/system/etc/nestvane/stores.sh"
