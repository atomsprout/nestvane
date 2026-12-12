<p align="center">
  <img src="docs/images/icon.png" width="120" height="120" alt="Nestvane icon">
</p>

<h1 align="center">Nestvane</h1>

<p align="center">
  <strong>Android 17, running inside an app on an iPhone.</strong><br>
  No JIT, no jailbreak, no hypervisor.
</p>

<p align="center">
  <a href="https://atomsprout.com/nestvane/">Website</a> ·
  <a href="https://github.com/atomsprout/nestvane/releases">Download</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="https://discord.gg/eGzEaP6TzR">Discord</a> ·
  <a href="https://t.me/atomsprout">Telegram</a> ·
  <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <img alt="Status: early release" src="https://img.shields.io/badge/status-early%20release-ff7a59">
  <img alt="Android 17" src="https://img.shields.io/badge/Android-17-3fe0b0">
  <img alt="iOS 17 or later" src="https://img.shields.io/badge/iOS-17%2B-5aa9ff">
  <img alt="arm64" src="https://img.shields.io/badge/arch-arm64-9b7bff">
  <a href="LICENSE"><img alt="License: Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-f2c14e"></a>
</p>

<p align="center">
  <img src="docs/images/app-start.png" width="190" alt="Nestvane's start screen with the words Starting Android">
  <img src="docs/images/android-home.jpg" width="190" alt="The Android home screen inside Nestvane, with a clock, Files and Settings">
  <img src="docs/images/android-wikipedia.png" width="190" alt="The Wikipedia app for Android showing its front page inside Nestvane">
  <img src="docs/images/app-settings.png" width="190" alt="Nestvane's settings screen">
</p>

<p align="center">
  <a href="https://www.youtube.com/shorts/wDVr3-UY1Ec"><img src="docs/images/video.jpg" width="190" alt="Play the video: an iPhone showing the Android home screen inside Nestvane"></a><br>
  <a href="https://www.youtube.com/shorts/wDVr3-UY1Ec">▶ Watch Nestvane run (YouTube)</a>
</p>

---

Nestvane starts a full Android 17 system, built from the Android Open Source Project, inside an ordinary iOS
app. You install Android apps from F-Droid, from Google Play through Aurora Store, or from APK files, use them with
touch, and keep their data between launches.

iOS does not let an app create executable memory, so the usual ways to run another system's code — a
just-in-time compiler, or a hypervisor — are closed. Nestvane takes the remaining road: **Android is rebuilt and
translated ahead of time**, the translated code ships signed inside the app, and a **Linux kernel layer written
for the app** gives that code the system it expects.

> **With thanks to two similar projects.** [Twoyi](https://twoyi.app/) showed that Android translated ahead of time, with
> no JIT, is usable on an iPhone, and Nestvane follows that idea. [Kernarium](https://github.com/imxieyi/Kernarium)
> runs a real Linux kernel on iOS in the open, and was the system to learn from. Nestvane shares no code with
> either and was written from nothing; [how the three compare](docs/comparison.md).

> **For now Nestvane is for developers only.** The only way to run it is to sign the IPA with a paid Apple Developer Program membership (US$99 a year) and sideload it. There is no App Store or TestFlight version, and people without a developer account cannot use it yet. See [docs/installing.md](docs/installing.md).

## What works today

- **Android 17 boots to its launcher** in about 7 seconds, and 15 to 17 the first time after installing or updating: the real `init`, `zygote`,
  `system_server`, SurfaceFlinger, Launcher3, Settings and Files.
- **APK files install and run.** Open an APK with Nestvane from another app, or choose *Install APK…*.
- **Termux.** Its command line, `pkg` and the packages it installs work: `pkg install python` installs Python 3.14,
  which runs. Ctrl-C interrupts a command, and the shell has job control. Everything Termux runs is interpreted, so it is
  slow (see below).
- **App stores.** F-Droid, the store of free and open-source apps, is installed after Android's first start, as an
  ordinary app you can remove. Turn on *Google services*
  in Nestvane's Settings and microG, an open-source stand-in for Google Play services, and Aurora Store, which installs
  apps from Google Play, come too; neither is made by Google. Android here supports signature spoofing, so microG passes
  its own checks, and a Google account has signed in through it. Use an account you do not rely on: Google may
  restrict one used this way.
- **Network.** Android apps use the iPhone's Wi-Fi or cellular connection.
- **Shared files.** Android's shared storage is a real folder in the Files app
  (*On My iPhone → Nestvane → Android*).
- **Home-screen widgets**, the phone's battery level and time zone, touch input.
- **Graphics on the GPU** through gfxstream and ANGLE on Metal, at 60 Hz, or at 120 Hz on a ProMotion screen when you
  turn that on in Nestvane's Settings.
- **Text messages you write yourself.** *Send Text Message…* hands Android a sender and a text, and the Messaging app
  shows it as an incoming message. Apps that wait for an SMS, to read a code for example, receive it too. Nothing is
  sent to anyone: Android has no phone number and no radio.
- **An update notice.** Once a day Nestvane asks GitHub which release is the latest and tells you when there is a newer one.
- **Video and sound.** H.264 and HEVC video is decoded by the iPhone's own decoders, up to 4K at about 29 frames
  a second, and the sound comes out of the phone; VP9 goes to iOS's decoder on iOS 26.2 and later (2.5), AV1 is decoded in software. NewPipe plays a YouTube stream.
- **Landscape.** Turn the device and Android's apps turn with it; an app that asks for landscape is shown the
  right way up, and the home screen turns too.
- **The cameras.** Front and back, for pictures and video, at 640×480.
- **The microphone.** An Android app that records is given the device's microphone, once you allow it in iOS.
  New, and so far only seen as far as Android starting to record.
- **Web pages inside apps.** Android System WebView 128 from AOSP is part of the system, translated ahead of time
  like the rest: a Wikipedia article loads in a WebView in 4 to 8 seconds. JavaScript runs without a JIT.
- **Root, when you want it.** Off unless you turn it on in Nestvane's Settings; then an app that runs `su` gets root
  once you allow it in an iOS prompt, and the answer can be changed in Settings. The official KernelSU Manager works
  too: it shows KernelSU as working and allows or refuses root for each app, with the same answers. Its modules do not.
- **Backing up Android.** Back Up Android in the More menu saves Android's apps, their data and its settings in one
  file you keep where you like; Restore Android puts one back.
- **The device's storage.** Android's Storage page shows the size of the volume Nestvane is on and what is free on it.
- **Clearing background apps.** Touch and hold Home in Nestvane's bar to close the apps in the background.
- **An optional JIT for apps' own native code** (2.0, and without a switch since 2.5.1). Open Nestvane from StikDebug, or with
  a debugger attached, on a device with at least 7 GB of memory (iPad Air M3, iPhone 17 Pro), and the native code
  an app brings is translated on the device instead of interpreted. Opened as usual, nothing changes.
  [docs/using.md](docs/using.md#jit-optional-needs-a-debugger) has the details.
- **A stall leaves a report** (2.7). If Android stands still for more than 5 s, Nestvane writes down where, and the
  next time it is opened it offers the report to share.
- **Little work while nothing happens** (2.6). Left at the home screen, Nestvane's main loop wakes about 140 times
  a second on an iPhone 14, down from about 450.
- **A tablet's layout on an iPad.** Android is laid out as on a tablet there, with a taskbar and two panes in Settings;
  a switch in the app's Settings gives the phone's layout instead.

## What does not work yet

- **Decoding VP9 before iOS 26.2, VP8 and AV1 by the system, and all hardware encoding.** These are still done in software.
- **Google's own apps and Play services** are not included; this is AOSP. microG stands in for Play services when you
  turn it on, and apps that need them may work through it; few have been tried.
- **Programs that Termux installs are slow**: none of them is translated, so all of their code is interpreted. A
  one-line Python sum to a million takes about 15 seconds; installing Python with `pkg` took about 35 minutes, most of it
  Python compiling its own library.
- **Apps with heavy native code are slow**: an app's own native libraries are interpreted, now about twice as fast
  as before and on a core of their own, but still far from native speed. The optional JIT (above) translates them
  on devices with at least 7 GB of memory.

[docs/status.md](docs/status.md) has the full list with the measurements behind it.

## How it works

<p align="center">
  <img src="docs/images/architecture.svg" alt="Nestvane architecture: Android apps on Android 17 user space, running as ahead-of-time translated code or in an interpreter, on a Linux kernel layer inside the app, with bridges to the iPhone for graphics, storage, network, sound and input" width="100%">
</p>

| Piece | What it does | Where |
| --- | --- | --- |
| **Rebuilt AOSP** | Android compiled with registers `x18` and `x25`–`x28` kept free, so translated code has room for its own state | [`experiments/aosp/patch.py`](experiments/aosp/patch.py) |
| **Static rewriter** | Turns every guest ARM64 ELF into Mach-O code at a fixed guest address. Ordinary instructions run as they are; system calls and indirect branches leave through the runtime | [`experiments/g0/e3/rewrite.py`](experiments/g0/e3/rewrite.py), [`tools/build-native-code.py`](tools/build-native-code.py) |
| **Linux kernel layer** | The kernel Android sees, in user space: tasks, system calls, files and mounts, Binder, signals, sockets, SELinux tables, seccomp | [`runtime/ProbeLinux.cpp`](runtime/ProbeLinux.cpp), [`runtime/ProbeBinder.cpp`](runtime/ProbeBinder.cpp) |
| **Interpreter** | Runs ARM64 code that has no translation, such as the native libraries inside APKs | [`runtime/AArch64.cpp`](runtime/AArch64.cpp) |
| **Bridges to the phone** | Graphics, storage, network, sound, battery, time zone and touch | [`ios/`](ios), [`runtime/HostSocket.hpp`](runtime/HostSocket.hpp), [`runtime/ProbeData.cpp`](runtime/ProbeData.cpp) |

Read more in the documentation:

- [Architecture](docs/architecture.md) — the whole system in one read
- [Static rewriting](docs/static-rewriting.md) — from ELF to code iOS will run
- [The kernel layer](docs/kernel-layer.md) — a Linux kernel in user space
- [Devices](docs/devices.md) — graphics, storage, network and sound
- [Design notes](docs/design-notes.md) — decisions, and the problems that taught the most
- [Building](docs/building.md) and [Status](docs/status.md)
- [Installing the release](docs/installing.md), [Nestvane in numbers](docs/measurements.md), [apps that were tried](docs/compatibility.md), and
  [Nestvane, Twoyi and Andarium](docs/comparison.md)
- [How it was built in four days](https://atomsprout.com/nestvane/blog/android-17-inside-an-iphone-app/), on the blog

## Measured

Version 1.25, on an iPhone 14 (iOS 17.3.1) unless noted. The running record, with every measurement, is [`results/G0.md`](results/G0.md)
(in Chinese).

| | |
| --- | --- |
| Boot to the Android launcher | 7.2 s (median of five starts); 8.4 s when iOS no longer holds the app's files in memory |
| The same on an iPhone 17 Pro with 24 apps | 6.8 s; about 17 s the first time after updating from an old version |
| The same on an iPad Air (M3) with 37 apps | 7.5 s; about 40 s the first time after updating from an old version |
| Memory footprint | 2.5 GB; 2.7 GB on the iPhone 17 Pro with 24 apps; 3.3 GB on the iPad Air with 37 apps |
| App download | 1.42 GB (1.27, with the app stores) |
| A finger kept moving on a list | 58–60 frames a second; with 120 Hz on, 111–120 (iPhone 17 Pro) |
| Playing H.264 and HEVC video (hardware decoding) | about 29 frames a second, at 1080p and at 4K |
| Translated modules | about 1,230, in 12 frameworks |
| Apps that open, of 106 installed from APK | 90 |

1.26 and 1.27 measured level with these: 7.3 s to the launcher on the iPhone 14 (1.26), 7.6 s on the iPad Air (1.27).
1.28 is faster on the iPad Air: 6.5 s (6504 ms, with 38 apps).

Since then, by `tools/boot-check.sh` (the median of the starts after the first; the bar each release has to clear is in
[`results/boot-baseline.txt`](results/boot-baseline.txt)): 7.5 s on the iPhone 14 (2.1), 5.6 s on the iPad Air (2.0) and
5.6 s on the iPhone 17 Pro (2.4). 2.6 measured 8.0 s on the iPhone 14, which counts as level (within 10%), with 2.3 GB
of memory at the home screen and up to 3.0 GB with seven apps opened in turn. The download is 1.46 GB (2.6).

## Requirements

- iOS 17 or later, on an iPhone or iPad with at least 6 GB of memory. Tested on iPhone 14 (iOS 17), iPhone 17 Pro and iPad Air (M3); the iPhone 15 Pro was tested up to 1.25.
- Android needs about 2.3–3 GB of memory, more than an iPhone 11 gives one app.
- Start times: about 5.6 seconds on an iPhone 17 Pro and on an iPad Air (M3), and 7.5 to 8 on an iPhone 14 (2.x); the iPhone 15 Pro was last measured at about 8 seconds, on an earlier version.
- The [releases](https://github.com/atomsprout/nestvane/releases) carry an IPA with no signature. You sign it
  with your own Apple developer identity; [docs/installing.md](docs/installing.md) says how, and which
  sideloading tools there are. Nestvane is not on the App Store.
- **A paid Apple Developer Program membership (US$99 a year) is needed.** The app must be signed with two
  capabilities, Extended Virtual Addressing and Increased Memory Limit. A free Apple ID does not get the first;
  without it Android takes more than five minutes to start, and since 1.27 the app says so when it opens. A way for people without a developer account to run
  Nestvane is not planned (decided in December 2026): no free-Apple-ID mode, no TrollStore package and no iOS 16.

## Building

Building Nestvane needs a Mac with Xcode and XcodeGen, the Android SDK build tools, and an AOSP build made with
the project's patch on a Linux machine. [docs/building.md](docs/building.md) walks through the steps and says
which parts depend on things outside this repository.

```sh
tools/validate-host.sh        # the host test suite: run it before every commit
```

## Repository layout

```
runtime/       the kernel layer, the interpreter, and the entry to translated code
ios/           the iOS app: display, touch, audio, settings
experiments/   the AOSP patch and the static rewriter
tools/         building the guest image and the translated code; validation
fixtures/      guest-side scripts, resource overlays and small test apps
results/       the lab record: what was measured, on which device
docs/          documentation, in English and 简体中文
website/       the website and its blog (Docusaurus, in English); its documents come from docs/
```

## Community

- Website: <https://atomsprout.com/nestvane/>
- Discord: <https://discord.gg/eGzEaP6TzR>
- Telegram: <https://t.me/atomsprout>
- Email: <atomsprout@gmail.com>

Reports of apps that work, and of apps that do not, are the most useful thing you can send.

## License

Nestvane is released under the [Apache License, Version 2.0](LICENSE), the license the Android Open Source
Project itself uses. See [NOTICE](NOTICE).

The license covers what is in this repository. The Android system, gfxstream, ANGLE and SQLite that a built app
contains are separate works under their own licenses.

## Acknowledgements

[Twoyi](https://twoyi.app/) and [Kernarium](https://github.com/imxieyi/Kernarium) came first; what Nestvane owes
them is in [docs/comparison.md](docs/comparison.md).

Nestvane was written by coding agents directed by one person, over five days in November 2026: two days with Codex
(GPT-6.2 Sol), which ended at a ten-minute boot on an interpreter, and two with Claude Fable 5.2, which brought it
to where it is.

Nestvane stands on the [Android Open Source Project](https://source.android.com/), on
[gfxstream](https://android.googlesource.com/platform/hardware/google/gfxstream/) and
[ANGLE](https://chromium.googlesource.com/angle/angle) for graphics, and on SQLite for its data.

Android is a trademark of Google LLC. Nestvane is not affiliated with or endorsed by Google.
