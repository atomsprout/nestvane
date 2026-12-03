#!/bin/sh
# Builds the stand-in for an app's native code with the Android NDK: generated/app-translate/bench and
# libbench.so (the benchmark of tools/interpreter-bench.c, which runs the same on the Mac), and loops
# and libloops.so (the two loops of tools/interpreter-loops.S).
#   ANDROID_NDK=<ndk directory> experiments/app-translate/build.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out="$root/generated/app-translate"
mkdir -p "$out"
cc="$ANDROID_NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android34-clang"
# The benchmark's functions are put in a Mach-O section of their own for the probes; not here.
sed 's/section("__TEXT,__bench"), //' "$root/tools/interpreter-bench.c" > "$out/interpreter-bench.c"
"$cc" -O2 -fPIC -shared -ffreestanding -fno-builtin -fno-jump-tables -o "$out/libbench.so" "$out/interpreter-bench.c"
"$cc" -O2 -o "$out/bench" "$here/bench-main.c" -L"$out" -lbench -Wl,-rpath,'$ORIGIN'
# The loops, with ELF's names and section.
sed -e 's/^    \.section __TEXT,__bench.*/    .text/' -e 's/_interpreter_loop_/interpreter_loop_/g' "$root/tools/interpreter-loops.S" > "$out/interpreter-loops.S"
"$cc" -shared -o "$out/libloops.so" "$out/interpreter-loops.S"
"$cc" -O2 -o "$out/loops" "$here/loops-main.c" -L"$out" -lloops -Wl,-rpath,'$ORIGIN'
