#!/bin/sh
# Builds the development build of Nestvane and installs it on a device, with the graphics libraries.
#   experiments/app-translate/install-dev.sh <device udid> <development team id>
set -eu
cd "$(dirname "$0")/../.."
xcodebuild -project nestvane.xcodeproj -scheme nestvane-native -configuration Release -destination "id=$1" \
    -derivedDataPath generated/native-derived -allowProvisioningUpdates DEVELOPMENT_TEAM="$2" build 2>&1 | grep -E "error:|BUILD" | tail -5
rm -rf generated/native-app-graphics/nestvane-native.app
tools/embed-ios-graphics.sh generated/native-derived/Build/Products/Release-iphoneos/nestvane-native.app \
    generated/graphics/gfxstream-ios/libgfxstream_backend.dylib generated/graphics/angle-ios \
    generated/native-app-graphics/nestvane-native.app >/dev/null 2>&1
xcrun devicectl device install app --device "$1" generated/native-app-graphics/nestvane-native.app 2>&1 | grep -E "App installed|rror" | head -2
