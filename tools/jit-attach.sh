#!/bin/zsh
# Starts the installed app with the optional JIT (runtime/Jit.hpp) and plays the debugger's part from
# this Mac, as StikDebug does on the phone: lldb attaches once; on iOS 26 and later it answers the app's
# request to make its JIT memory executable (experiments/jit-probe/serve.py) and detaches when asked,
# before that it detaches at once.
#
#   tools/jit-attach.sh <device UDID> ['"NAME":"value",...']
#
# The extra settings go to the app's environment, as with tools/boot-check.sh's BOOT_CHECK_ENV. The
# phone has to be unlocked. What the JIT did is in the app's guest-live.txt (the snapshot's native
# execution lines) and in Documents/boot-milestones.txt.
set -uo pipefail
cd "${0:A:h}/.."
device=${1:?usage: jit-attach.sh <device UDID> [extra environment]}
extra=${2:-}
bundle=com.atomsprout.nestvane
out=generated/jit-attach
mkdir -p $out
major=$(xcrun devicectl device info details --device $device 2>/dev/null | sed -n 's/.*OS Version: \([0-9]*\)\..*/\1/p' | head -1)
# lldb on the Mac sometimes crashes while it reads the app's symbols (in Swift's demangler): it reads
# none it does not need, and on a crash the app is started again, up to three times; so is a launch
# whose process devicectl could not find (the one before was still ending).
mode=
[[ -n "$major" && "$major" -lt 26 ]] && mode=plain
for attempt in 1 2 3; do
    xcrun devicectl device process launch --device $device --terminate-existing --json-output $out/launch.json \
        --environment-variables "{\"NESTVANE_JIT\":\"1\",\"NESTVANE_JIT_WAIT\":\"60\",\"NESTVANE_INIT_SNAPSHOT_SECONDS\":\"30\"${extra:+,$extra}}" \
        $bundle > $out/launch.log 2>&1 || { echo "launch failed (is the device unlocked?): see $out/launch.log"; sleep 5; continue; }
    pid=$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))['result']['process']['processIdentifier'])" $out/launch.json)
    echo "iOS $major, pid $pid: attaching${mode:+ and detaching at once}"
    xcrun lldb -o "settings set target.preload-symbols false" -o "settings set symbols.load-on-demand true" \
        -o "device select $device" -o "device process attach -p $pid" -o "script import time; time.sleep(8)" \
        -o "command script import experiments/jit-probe/serve.py" -o "jitserve $mode" -o quit > $out/lldb.log 2>&1
    grep "serve\]" $out/lldb.log && exit 0
    echo "lldb did not get to serve the app (attempt $attempt): see $out/lldb.log"
done
exit 1
