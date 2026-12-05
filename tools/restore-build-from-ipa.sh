#!/bin/zsh
# Puts back what a build of the app needs from a released IPA, on a Mac that has none of the build
# products: the guest root, the translated code with its table, the graphics libraries, the notices.
#   restore-build-from-ipa.sh <Nestvane-x.y.ipa>
# Afterwards: xcodegen generate, xcodebuild, tools/embed-ios-graphics.sh (tools/regress-device.sh does
# all three). Enough for changes to the runtime (runtime/, ios/). The translations are the release's:
# with a changed rewriter or a changed root they have to be made again, which takes the tree of
# unpacked APEXes from the AOSP build (tools/build-native-code.py). Do not run
# tools/prepare-ios-native.sh on the result: it removes generated/native-app and translates everything.
set -euo pipefail
ipa=${1:A}
cd "${0:A:h}/.."
for existing in generated/native-app/android17-init-root generated/native-code/ios/lib generated/graphics; do
    [[ ! -e $existing ]] || { echo "$existing exists: move it away first" >&2; exit 1; }
done
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
unzip -q "$ipa" -d "$stage"
app="$stage/Payload/Nestvane.app"
mkdir -p generated/native-code/ios/lib generated/native-app generated/graphics/gfxstream-ios generated/graphics/angle-ios \
    generated/webview generated/guests generated/release
python3 tools/modules-from-app.py "$app/nestvane-native" generated/native-code/modules.c generated/native-code/shipped-addresses.txt
mv "$app"/Frameworks/NestvaneCode*.framework generated/native-code/ios/lib/
mv "$app/android17-init-root" generated/native-app/
cp "$app/Frameworks/NestvaneGfxstream.framework/NestvaneGfxstream" generated/graphics/gfxstream-ios/libgfxstream_backend.dylib
mv "$app/Frameworks/libEGL.framework" "$app/Frameworks/libGLESv2.framework" generated/graphics/angle-ios/
cp "$app/Licenses/NOTICE-WEBVIEW.html" generated/webview/
cp "$app/Licenses/NOTICE-AOSP.txt" generated/release/
for guest in android17-linker64.elf android17-dynamic.elf android17-libc.so android17-libdl.so memory.elf arithmetic.elf; do
    [[ -e generated/guests/$guest ]] || cp "$app/$guest" generated/guests/
done
du -sh generated/native-app generated/native-code generated/graphics
