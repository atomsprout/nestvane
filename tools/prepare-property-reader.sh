#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

root=${1:-generated/android17-init-root}
libc="$root/system/lib64/bootstrap/libc.so"
mkdir -p generated
xcrun clang --target=aarch64-linux-android -c fixtures/android17-properties.S -o generated/android17-properties.o
ld.lld -m aarch64elf -pie --dynamic-linker /system/bin/bootstrap/linker64 -z max-page-size=${NESTVANE_PAGE_SIZE:-4096} \
    -e _start --allow-shlib-undefined generated/android17-properties.o "$libc" \
    -o "$root/system/bin/nestvane-get-properties"

xcrun clang --target=aarch64-linux-android -c fixtures/android17-data.S -o generated/android17-data.o
ld.lld -m aarch64elf -pie --dynamic-linker /system/bin/bootstrap/linker64 -z max-page-size=${NESTVANE_PAGE_SIZE:-4096} \
    -e _start --allow-shlib-undefined generated/android17-data.o --no-as-needed "$libc" \
    -o "$root/system/bin/nestvane-guest-data"

if [[ -f "$root/system/bin/cmd" ]]; then
    xcrun clang --target=aarch64-linux-android -std=gnu17 -O2 -Wall -Wextra -Werror \
        -ffreestanding -fno-stack-protector -fPIE -c fixtures/android17-apk-install.c -o generated/android17-apk-install.o
    ld.lld -m aarch64elf -pie --dynamic-linker /system/bin/bootstrap/linker64 -z max-page-size=${NESTVANE_PAGE_SIZE:-4096} \
        -e _start --allow-shlib-undefined generated/android17-apk-install.o --no-as-needed "$libc" \
        -o "$root/system/bin/nestvane-apk-install"
    # The shell commands the image leaves out: getprop and setprop (Android's are in toolbox), pm and am
    # (scripts in Android too), and a logcat that prints the log Nestvane keeps (there is no logd).
    for tool in getprop setprop; do
        define=""
        [[ $tool == setprop ]] && define="-DSETPROP"
        xcrun clang --target=aarch64-linux-android -std=gnu17 -O2 -Wall -Wextra -Werror $define \
            -ffreestanding -fno-stack-protector -fno-builtin -fPIE -c fixtures/android17-getprop.c -o generated/android17-$tool.o
        ld.lld -m aarch64elf -pie --dynamic-linker /system/bin/bootstrap/linker64 -z max-page-size=${NESTVANE_PAGE_SIZE:-4096} \
            -e _start --allow-shlib-undefined generated/android17-$tool.o --no-as-needed "$libc" \
            -o "$root/system/bin/$tool"
    done
    for tool in pm am logcat; do
        cp fixtures/android17-$tool.sh "$root/system/bin/$tool"
        chmod 755 "$root/system/bin/$tool"
    done
    mkdir -p "$root/system/etc/nestvane"
    cp fixtures/android17-apk-ready.sh "$root/system/etc/nestvane/apk-ready.sh"
    cp fixtures/android17-trim.sh "$root/system/etc/nestvane/trim.sh"
    cp fixtures/android17-text.sh "$root/system/etc/nestvane/text.sh"
    cp fixtures/android17-sms.sh "$root/system/etc/nestvane/sms.sh"
    cp fixtures/android17-rotation.sh "$root/system/etc/nestvane/rotation.sh"
    tools/build-sms-broadcast.sh "$root"
    tools/build-clean-background.sh "$root"
    tools/build-app-labels.sh "$root"
    tools/build-rotation-watch.sh "$root"
    tools/build-phone-permissions.sh "$root"
    tools/build-viewer.sh "$root"
    tools/add-store-apps.sh "$root"
    # setjmp and longjmp that keep x25-x28, for programs Android was not built with (fixtures/android17-setjmp.S).
    xcrun clang --target=aarch64-linux-android -c fixtures/android17-setjmp.S -o generated/android17-setjmp.o
    ld.lld -m aarch64elf -shared -soname libnestvane-setjmp.so -z max-page-size=16384 --hash-style=both \
        generated/android17-setjmp.o -o "$root/system/lib64/libnestvane-setjmp.so"
fi
