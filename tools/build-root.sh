#!/bin/zsh
# Makes the guest root again from an Android build, on the Mac: the steps that were run by hand over
# the releases, in their order (results/G0.md has when each came and why).
#   build-root.sh <emulator serial> <new output directory> [<the build's product tree>]
# The emulator runs the image of the build the root is for (experiments/aosp/build.sh emu, installed as
# an SDK system image) and has finished booting; adb reaches it as root (adb root). What the steps
# download (WebView, the app stores, AOSP's test keys) they check against digests in the scripts.
#
# The product tree (experiments/aosp/fetch.sh: system/ and apex/ with the modules unpacked) gives
# Android's software codecs and the media helper services. Without it the root has neither, and
# differs from a release's in that (tools/compare-roots.py lists the differences).
#
# Not done here:
# - Files of later builds than the emulator image, where the image is older than the release: they
#   were copied in from the build machine (services.jar and its compiled code, Launcher3, the goldfish
#   codec service).
set -euo pipefail
serial=${1:?usage: build-root.sh <emulator serial> <new output directory> [<product tree>]}
output=${2:A}
tree=()
[[ -z ${3:-} ]] || tree=(--build-tree ${3:A})
cd "${0:A:h}/.."
[[ ! -e $output ]] || { echo "$output exists" >&2; exit 1; }
mkdir -p "$output"
readelf=$(ls -d ~/Library/Android/sdk/ndk/*/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf | tail -1)

# 1. What init, the linker and the first processes need, and the SELinux decisions, from the emulator.
python3 tools/prepare-init-root.py "$serial" --readelf "$readelf" --output "$output/init-root" > "$output/init-root.log" 2>&1
# 2. The network module's BPF loader, built for running without a kernel that loads programs.
[[ -s generated/android17r-netbpfload.elf ]] || python3 tools/build-netbpfload.py --serial "$serial" \
    --toolchain "${readelf:h:h}" --output generated/android17r-netbpfload.elf
# 3. The framework, its apps and the compiled code the image carries.
python3 tools/prepare-boot-image.py "$serial" --root "$output/init-root" --output "$output/root" \
    --framework-diagnostic --framework-apps --prebuilt-code --tethering-loader generated/android17r-netbpfload.elf $tree \
    > "$output/boot-image.log" 2>&1
# 4. Overlays, the clock widget's home app and the permissions app.
tools/build-overlays.sh "$output/root"
# 5. The command-line tools, the small services and their jars, the app stores, the setjmp library.
NESTVANE_PAGE_SIZE=16384 tools/prepare-property-reader.sh "$output/root"
# 6. Android System WebView.
tools/add-webview.sh "$output/root"
# 7. Compiled code of apps in modules for hardware the guest does not have: a release leaves it out.
# Not their service jars' (@javalib@): the system server loads every one of those, and without its
# compiled code it stopped while starting (2026-12-05).
for module in adservices bt healthfitness nfcservices ondevicepersonalization rkpd webapp wifi; do
    find "$output/root/system/framework/oat/arm64" -name "apex@com.android.$module@*.odex" ! -name "*@javalib@*" -delete
done
du -sh "$output/root"
