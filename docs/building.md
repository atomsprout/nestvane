# Building

This document lists what a build needs and the order of the steps.
The commands are quoted from the scripts' own usage lines; read each script before running it, since several assume a particular machine layout.

A complete build is not self-contained in this repository.
It needs an AOSP checkout and a Linux machine to build it, a reference emulator running the result, and the gfxstream and ANGLE sources.
Each of these is marked below as **not in the repository**.
There is no single command that performs the whole build, and no continuous integration; the steps were run by hand and their results are recorded in [`results/G0.md`](../results/G0.md).

## What is needed

| Requirement | Used for |
| --- | --- |
| macOS with Xcode | Building the app, and the Apple `clang` that assembles the translated code. |
| [XcodeGen](https://github.com/yonaskolb/XcodeGen) | Generating `nestvane.xcodeproj` from [`project.yml`](../project.yml). |
| LLD (`ld.lld` on the `PATH`) | Linking the small guest test programs under [`fixtures/`](../fixtures). |
| Python 3 | The build scripts. |
| The Android SDK build tools (`aapt2`, `zipalign`, `apksigner`, `d8`) | Building the resource overlays and test apps. |
| The Android SDK emulator and `adb` | The reference emulator. |
| A Linux build machine with an AOSP `android-17.0.0_r1` checkout — **not in the repository** | Building Android with reserved registers. The record used a 32-core cloud machine running Ubuntu 24.04. |
| The LLVM sources at the toolchain's revision, `toolchain/llvm_android`, and an NDK — **not in the repository** | Rebuilding the toolchain's prebuilt runtime libraries. |
| gfxstream and ANGLE sources — **not in the repository** | The renderer. |
| An Apple developer team with the Extended Virtual Addressing and Increased Memory Limit capabilities | Signing the app ([`ios/Native.entitlements`](../ios/Native.entitlements)). |
| A device with iOS 17 or later | Running it. |

## Step 1: build Android with reserved registers

On the Linux machine, in the AOSP checkout. The scripts are in [`experiments/aosp/`](../experiments/aosp).

Apply the edits to the tree (29 files change: 23 for the reserved registers and compiling ahead of time, and 6 since 1.16 that change how the system behaves, listed below):

```
usage: patch.py <aosp root>      (safe to run again; every edit checks whether it is already applied)
```

Rebuild the runtime libraries that AOSP takes as prebuilts (compiler-rt builtins, libunwind, libc++, libc++abi, the minimal UBSan runtime) with the same reserved registers, and install them over the prebuilts:

```
build-runtimes.sh <aosp root> <llvm-project at the toolchain's base revision> <llvm_android> <ndk> <clang version>
```

Build. The script selects the product `sdk_phone16k_arm64-cp2a-userdebug`, the 16 KiB-page emulator image, and expects the checkout at `~/aosp` and writes logs to `~/logs`:

```
build.sh <log name> [out directory inside the tree] -- <m targets...>
```

Check the result for code that still names the reserved registers:

```
usage: audit.py <tree> [--top N]
```

The patch also changes the build so that the boot image, the system server and the apps are compiled ahead of time in full (`speed`), because without a JIT a method that was not compiled would be interpreted for good.

Since 1.16 the patch also changes how these files behave:

- `SystemServiceManager`: where `ro.nestvane.late_wifi` is set, the two Wi-Fi services are created as usual, but go through the boot phases and are told of the user once the boot has completed.
- Launcher3's `RotationHelper`: the home screen turns with the device on a phone too. `TaskbarNavButtonController`: a null pointer at the first layout at a tablet's density.
- The H.264 and HEVC decoders of the goldfish codec service: they always take pictures as bytes (the host does not draw into colour buffers), and the memory the service shares with the host is 16 MiB instead of 32.
- Since 1.26, `ComputerEngine.generatePackageInfo`: an app that holds `android.permission.FAKE_PACKAGE_SIGNATURE` and names a signature in its `fake-signature` meta-data is reported with that signature (signature spoofing for microG, which the person installs). The permission is a dangerous one, so the person grants it. It is declared by [`fixtures/permissions`](../fixtures/permissions), an app without code that `tools/build-overlays.sh` puts in the product partition, and not by the framework's manifest, where it would become a field of `android.Manifest` in `framework.jar` and the boot image would have to be built again.

A rebuild after changing only these is short: `build.sh <name> -- droid Launcher3` takes 1 to 8 minutes on the 32-core machine. Only the files that changed are replaced in the root that ships: `system/framework/services.jar`, the compiled code of every system server jar under `system/framework/oat/arm64/` (all of it changes with `services.jar`, because it records the class path's checksums), Launcher3QuickStep's APK and compiled code, and the codec service's program.

### Rebuilding the AOSP tree from nothing

The AOSP checkout and its build output are not kept anywhere but on the build machine, and they do not need to be: everything that differs from stock AOSP comes from this repository.
This was checked on 22 November 2026, so that the build machine can be given up:

- `patch.py`, run on pristine copies of the 23 files it touched then, gives exactly the files of the tree that was built. `repo status` shows no other change to any source project.
- `build-runtimes.sh`, run again for `clang-r584948b`, reproduced the 15 runtime libraries installed in the tree byte for byte, and the five UBSan libraries with the same code and a different build ID.
- The scripts on the machine were the ones in [`experiments/aosp/`](../experiments/aosp).

What a new machine needs, as the one in the record had it:

| | |
| --- | --- |
| Machine | 32 cores, 125 GB of memory, Ubuntu 24.04. A full build from scratch took about 75 minutes. |
| Disk | 500 GB was enough: the checkout takes about 190 GB (84 GB of it `.repo`), a full `out/` 114 GB, the toolchain sources 8 GB. |
| Packages | `git curl zip unzip rsync tmux python3 build-essential bison flex cmake ninja-build openjdk-21-jdk-headless fontconfig xsltproc libxml2-utils zlib1g-dev lib32z1-dev libc6-dev-i386 libx11-dev x11proto-core-dev libgl1-mesa-dev`, and the `repo` tool (v2.73 was used). |
| Source | The manifest `https://android.googlesource.com/platform/manifest` at the tag `android-17.0.0_r1`, checked out shallow (`--depth=1`) into `~/aosp`. |
| Compiler | The release configuration `cp2a` selects `clang-r584948b`. Its runtimes are rebuilt from `llvm-project` at `6d4a0935c850ec3ddfc70c4ba97b98adc35c676e` with `toolchain/llvm_android` at `d0417d2b702f40bd6afb92b159d07f19e2a69112`. |
| Second compiler | The tree also carries `clang-r596125`, whose runtimes were rebuilt the same way from `llvm-project` at `2bc22ea02edda5926f3e53f141def9bf212ac1db` with `llvm_android` at `c48b7b1b29d64f31cfaa84013c93e4861f509179`. Whether the build uses it has not been checked. |
| NDK | r29 (29.0.14206865), for the runtimes' sysroot. |

The order, with the checkout at `~/aosp` and the toolchain sources under `~/tc`:

```sh
python3 patch.py ~/aosp
build-runtimes.sh ~/aosp ~/tc/llvm-6d4a ~/tc/llvm_android-d041 ~/tc/android-ndk-r29 clang-r584948b
build.sh full -- droid Launcher3      # the system, and the launcher the guest uses
build.sh emu -- emu_img_zip           # the image for the reference emulator
```

`llvm-project` and `llvm_android` are the upstream repositories (`https://github.com/llvm/llvm-project`, `https://android.googlesource.com/toolchain/llvm_android`) checked out at the revisions above; `build-runtimes.sh` applies Android's patches to the LLVM sources itself.
`emu_img_zip` writes `sdk-repo-linux-system-images.zip` into the product's output directory; unpacked under the Android SDK's `system-images/android-37/<name>/arm64-v8a/` on the Mac, it is the image of the reference emulator in step 2.
[`experiments/aosp/fetch.sh`](../experiments/aosp/fetch.sh) copies `/system` and the unpacked APEX modules to the Mac for the translation in step 6. It leaves the modules' own apps out (`apex/*/app`, `apex/*/priv-app`). Since 2.5 the libraries stored without compression in an APK of the tree are translated too, so the four module APKs that have such libraries (Tethering, ExtServices, Bluetooth, MediaProvider) belong in the tree at their places; for 2.5 they were taken out of the emulator image of the same build with `adb pull`.

The commands that checked the sources out and installed the packages were not saved as a script: the list above was read from the machine (its installed packages, the checkout's configuration, the build's own log of its targets).

## Step 2: boot the image in the reference emulator

**Not in the repository:** running the built image in the Android emulator on a Mac, with `adb root` available.
The repository has no script for starting the emulator with a custom image.
The same image boots normally there, because on a real kernel the patched dynamic linker finds no address table and behaves as stock.

The emulator serves two purposes: it is where the next two scripts collect files and policy decisions from, and it is the reference for correct behaviour.

## Step 3: collect the boot inputs

[`tools/prepare-init-root.py`](../tools/prepare-init-root.py) pulls from the running emulator what the guest needs to boot: `init`, libraries, property contexts, the init scripts of each partition, the APEX modules, and the SELinux decisions queried from the reference kernel (written under `nestvane-metadata/`).

The script has no usage line of its own; its argument parser takes a positional `serial` and the options `--readelf` (default `llvm-readelf`), `--small-art-heap` and `--output`. The earlier prototype notes ([`results/PROTOTYPE.md`](../results/PROTOTYPE.md), in Chinese) show it run as:

```
tools/prepare-init-root.py emulator-5580
```

`serial` is the emulator's `adb` serial, for example `emulator-5580`. The default output is `generated/android17-init-root`; the output path must not exist yet.

## Step 4: assemble the guest root

[`tools/prepare-boot-image.py`](../tools/prepare-boot-image.py) builds the directory the guest boots from: it adds the framework apps (launcher, SystemUI, Settings, package installer and others), takes the compiled code, adds the services the guest needs and removes declarations of hardware it does not have.

The arguments that matter here, with the help text of the script's argument parser:

```
serial
--root ROOT                  Unpacked boot input used to check the reference build
--output OUTPUT
--framework-diagnostic       Produce a complete offline diagnostic guest root using the compiled image
--framework-apps             Include launcher, SystemUI and package-management apps from the matching reference
--prebuilt-code              The image carries compiled code for its own collector (a build patched by
                             experiments/aosp/patch.py): keep its boot image and take its compiled code
--tethering-loader PATH      Use the output of tools/build-netbpfload.py and run the standard BPF init actions
```

`--prebuilt-code` is the option for an image from step 1; the script requires `--framework-diagnostic` with it, and `--framework-apps` requires `--framework-diagnostic` too.
The header of `prepare-ios-native.sh` names the sequence as "`tools/prepare-init-root.py`, then `tools/prepare-boot-image.py --prebuilt-code`".
The exact command line used for the shipped build is not written down in a script.

[`tools/build-netbpfload.py`](../tools/build-netbpfload.py) builds the loader for Android's network eBPF programs that `--tethering-loader` takes. It fetches sources from the AOSP repository and needs `--serial`, `--toolchain` (an NDK toolchain directory) and `--output`.

[`tools/build-root.sh`](../tools/build-root.sh) `<emulator serial> <output directory> [<product tree>]` runs steps 3 to 5 and the root's part of step 6 in one go, from a running emulator (after `adb root`); [`tools/compare-roots.py`](../tools/compare-roots.py) compares the result with another root file by file (`results/root-regen-compare-2.4.txt` is the comparison with the root of 2.2.1).

## Step 5: build the overlays and the home-screen app

```
usage: build-overlays.sh <root>...   (needs the Android SDK build tools; signs with the debug key)
```

[`tools/build-overlays.sh`](../tools/build-overlays.sh) compiles the resource overlays under `fixtures/overlay-*` and puts them into the guest root as static overlays of the product partition; they change framework settings without rebuilding the framework (for example, the fixed network configuration).
It also builds [`fixtures/home`](../fixtures/home), an app without code that gives the home screen its clock and its default layout, and [`fixtures/permissions`](../fixtures/permissions), an app without code that declares the permissions the framework does not (`FAKE_PACKAGE_SIGNATURE`).

[`tools/add-store-apps.sh`](../tools/add-store-apps.sh) `<root>` puts the app stores into the guest root, as their publishers built them, each checked against a pinned SHA-256: F-Droid, as a file that [`fixtures/android17-stores.sh`](../fixtures/android17-stores.sh) installs as an ordinary app after the first start, and, in the product partition, microG Services, microG Companion and Aurora Store, which the runtime leaves out of the guest unless the person has turned on Google services in the app's settings (`NESTVANE_GOOGLE_SERVICES=1`). [`fixtures/android17-stores.sh`](../fixtures/android17-stores.sh), run after each boot, lets F-Droid install apps and grants microG its signature. `tools/prepare-property-reader.sh` runs both.
The SDK location is taken from `ANDROID_HOME`, or `~/Library/Android/sdk`.

## Step 6: translate the code and generate the Xcode project

```
usage: prepare-ios-native.sh <guest root> [<tree with unpacked APEXes>...]
```

[`tools/prepare-ios-native.sh`](../tools/prepare-ios-native.sh) does, in order:

1. builds the small helper programs that run inside the guest ([`tools/prepare-property-reader.sh`](../tools/prepare-property-reader.sh)), with 16 KiB pages;
2. builds the test fixtures ([`tools/build-fixtures.sh`](../tools/build-fixtures.sh));
3. puts Android System WebView into the guest root ([`tools/add-webview.sh`](../tools/add-webview.sh)): AOSP's prebuilt package, fetched from AOSP and checked against its digest, its library taken out of it, and its license notices written to `generated/webview/NOTICE-WEBVIEW.html`;
4. translates every ELF file of the guest root for iOS devices, and WebView's library for the address the runtime gives it (`--extra`);
5. copies the guest root to `generated/native-app/android17-init-root`, where the app project picks it up as a resource;
6. runs `xcodegen generate --spec project.yml`.

The translation in item 3 is [`tools/build-native-code.py`](../tools/build-native-code.py):

```
usage: build-native-code.py <output directory> <tree>... [--only <substring>]... [--ios] [--used <list>] [--extra <ELF>@<address>]...
```

`--extra` translates a library that is not in the trees for a fixed address, without `--reuse`: WebView's, which lives in its APK and which the runtime maps at `0x1_4000_0000`.

It writes `<output>/modules.c`, `<output>/addresses.txt` and, for iOS, the frameworks `<output>/ios/lib/NestvaneCode<n>.framework`.
The second and later `<tree>` arguments are directories with unpacked APEX modules from the build: the files in them only have to hold the same bytes as the image the guest boots, because modules are matched by content.
Pass the directory of the modules only (`out/target/product/emu64a16k/apex`, as `experiments/aosp/fetch.sh` brings it): with the whole product tree the files of `/system` are counted a second time and the guest addresses set aside for translations (`0x8000_0000` to `0xFFF0_0000`) run out.
Translations are kept between runs while the file, its address and the rewriter stay the same. The script's own comment puts a full translation at a quarter of an hour.

`--used <list>` leaves translations out of the frameworks. The list is made of the lines `native module used: <key> <base> <name>` that the runtime prints when run with `NESTVANE_NATIVE_USED=1`. `prepare-ios-native.sh` does not pass this option; a release is made by running `build-native-code.py` again with it and the same trees. The list of the 2.4 release is `results/used-modules-2.4.txt` (two sessions on an iPhone 14; a session on an iPad Air in the tablet layout added nothing): 1296 of 2094 translations stay.

## Step 7: build the renderer

**Not in the repository:** the gfxstream and ANGLE sources and their builds.
What the repository holds is:

- the patches for gfxstream in [`tools/patches/`](../tools/patches), which the record says are applied in the order they were added;
- the GN arguments for an ANGLE build for iOS devices with only the Metal backend, [`tools/angle-iphoneos.gn`](../tools/angle-iphoneos.gn);
- the revisions and commands that were used, in [`results/P2-network.md`](../results/P2-network.md) (in Chinese).

## Step 8: build the app and embed the renderer

Open `nestvane.xcodeproj` and build the `nestvane-native` scheme for a device, choosing a development team in Xcode.
The target links the 12 `NestvaneCode` frameworks and carries the guest root as a resource.
(The other target, `nestvane`, is the earlier validation app that interprets everything.)

Then add the renderer frameworks to the built app and sign it again:

```
Usage: embed-ios-graphics.sh input.app gfxstream.dylib angle-build-directory output.app
```

[`tools/embed-ios-graphics.sh`](../tools/embed-ios-graphics.sh) checks that the frameworks' minimum iOS version does not exceed the app's, wraps the gfxstream library as `NestvaneGfxstream.framework`, copies ANGLE's `libEGL` and `libGLESv2` frameworks, and signs everything with the Apple Development identity the input app was signed with. The output path must end in `.app` and must not exist.

When `generated/boot-lists` holds boot lists, it also puts them into the app's `BootLists/`: the first start after installing or updating then reads ahead as later starts do. [`tools/boot-lists.sh`](../tools/boot-lists.sh) `<device UDID>` fetches them from a test device that has started the same build twice; fetch them again whenever the translated code or the code table's layout changes, then embed again.

`tools/package-ipa.sh <app> <ipa> <NOTICE.txt of the AOSP build>` packs the app, with the licenses it is distributed under (WebView's from `generated/webview/NOTICE-WEBVIEW.html`), into the unsigned IPA that a release carries. Installing on a device and producing TestFlight builds are not scripted in the repository.

Before every release, [`tools/boot-check.sh`](../tools/boot-check.sh) `<device UDID> [--record]` measures Android's start on a test device with the build installed: six starts, the median of the last five against the baseline of that kind of device in [`results/boot-baseline.txt`](../results/boot-baseline.txt). A release may only make the start faster: a slower median fails the check, and the cause is found and fixed before releasing. The device has to be cooled down (the script refuses to measure a hot one) and have the same apps installed as when the baseline was taken. `--record` adds the result as the new baseline.

## Checking the runtime on the Mac

```
tools/validate-host.sh
```

[`tools/validate-host.sh`](../tools/validate-host.sh) takes no arguments. It builds the fixtures and then compiles and runs three test programs on the Mac: the interpreter validation, the kernel layer's interface tests ([`tools/validate-boot-abi.cpp`](../tools/validate-boot-abi.cpp)), the tests of the guest address space ([`tools/validate-guest-space.cpp`](../tools/validate-guest-space.cpp)), and the rewriter's tests ([`tools/validate-rewriter.py`](../tools/validate-rewriter.py)): instructions that name x25-x28, each run as written and as translated on the Mac's processor. `tools/validate-rewriter.py <work directory> <ELF> <count>` does the same for a random sample of a library's instructions.
It needs only Xcode's command-line tools and `ld.lld`, and is the quickest way to check a change to the runtime.

## Useful environment variables

These are read by the runtime or the app and are mentioned in the record.

| Variable | Effect |
| --- | --- |
| `NESTVANE_NATIVE_USED=1` | Lists the translations a session mapped, for `build-native-code.py --used`. |
| `NESTVANE_NATIVE_WORKERS=<n>` | The number of host threads that run native code beside the main loop; 0 for none. The default is 3. |
| `NESTVANE_DISPLAY_HZ=<n>` | The rate at which the guest composes and the app looks for frames. |
| `NESTVANE_DISPLAY_RATE=1` | Writes the composed and shown frames per second to `display-rate.txt`. |
| `NESTVANE_TRACE_DENIED=1` | Logs system calls that end in "permission denied", with where the path leads. |
| `NESTVANE_NO_SOUND=1` | Runs without the sound device. |
