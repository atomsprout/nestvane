#!/bin/zsh
# Fetches the boot lists that the installed build wrote at its last start on a test device into
# generated/boot-lists, for tools/embed-ios-graphics.sh to put into the app: the pages of translated
# code and of the system image a start reads, and the pages of the code table it makes. The first start
# after installing or updating then reads ahead as later ones do (ios/App.mm, ShippedBootLists). The
# lists name the translated code's frameworks by name and size and the files by their place in the app,
# so they are good for any device and for every build with the same translated code.
#
#   tools/boot-lists.sh <device UDID>
#
# Start the build on the device twice first (the second start's lists are the ones a start uses).
set -euo pipefail
cd "${0:A:h}/.."
device=${1:?usage: boot-lists.sh <device UDID>}
out=generated/boot-lists
mkdir -p $out
for name in boot-lists-124 boot-lists-124-files boot-lists-124-table; do
    rm -f $out/$name
    xcrun devicectl device copy from --device $device --domain-type appDataContainer --domain-identifier com.atomsprout.nestvane \
        --source Library/Caches/$name --destination $out/$name > /dev/null 2>&1 || { echo "no $name on the device"; exit 1; }
done
ls -l $out | awk 'NR > 1 {print $5, $9}'
