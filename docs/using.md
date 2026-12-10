# Using Nestvane

This page is for using Nestvane once it is installed ([installing.md](installing.md) says how to install it).
It goes through installing apps, files, the menu, root and KernelSU Manager, backups, and what to do when Android seems stuck.
What works and what does not, with numbers, is in [status.md](status.md).

## The screen and the bar

Nestvane starts Android when you open it; the first start after installing takes longer than the next ones.
Below Android's screen is Nestvane's bar:

| Key | What it does |
| --- | --- |
| Back | Android's Back. |
| Home | Android's Home. Touch and hold it for **Clear Background Apps**, which closes the apps in the background and frees their memory. |
| Recent Apps | Android's recent apps. |
| More (…) | Nestvane's menu: the commands below. |

The More menu has **Install APK…**, **Send Text Message…**, **Settings**, **Back Up Android…**, **Restore Android…**, **Submit a Bug…**, **Export Diagnostics…** and **Stop Android…** (Start Android when it is stopped).

## Installing apps

Android apps come as APK files. Any of these installs one:

- **More → Install APK…**, then choose the file.
- In another iOS app (Files, Safari's downloads, AirDrop, a chat), share the `.apk` file or use *Open in…* and choose Nestvane. The file is judged by its content, so an APK with another name works too.
- Inside Android, open the APK in Android's own Files app.

The system is AOSP, without Google's apps. F-Droid is installed after Android's first start, as an ordinary app you can remove. For apps that need Google Play services, turn on
*Google services* in Nestvane's Settings: it adds microG, an open-source stand-in for them, and Aurora Store, which installs
apps from Google Play. Nestvane tells you first what that sends to Google; use a Google account you do not rely on, or
sign in to Aurora Store anonymously. Turned off, both leave Android with their data at its next start.

## Files between iOS and Android

Android's shared storage is a folder in the iOS Files app: **On My iPhone → Nestvane → Android**.
Its folders are Android's `Download`, `Pictures`, `Movies` and so on.
A file you put there from iOS appears in Android within a few seconds, and a file an Android app saves there can be opened from iOS.
Pictures and videos open in Android with Nestvane's small viewer.

## Camera

Android has two cameras, the iPhone's back camera and its front one, each with photos up to 1920×1080 and video up to 1280×720 (640×480 before 2.4).
Camera apps take photos and record video with sound; what they save goes into `DCIM` and so appears in the Files app too.
The first time an app opens a camera, iOS asks whether Nestvane may use it.
If Camera is off for Nestvane in iOS Settings → Privacy & Security → Camera, Android's camera fails to start: turn it on there.
Apps that use either camera interface work (Camera2, and since 1.14 the older Camera API 1, which Open Camera uses).

## Settings

More → Settings has Nestvane's own settings: its version, where the shared files are, **120 Hz** on a ProMotion screen (smoother, uses more battery; it applies from the next start of Android), **Allow root** and the apps that asked for it, and **Check for updates**.

On an iPad there is also **Tablet layout**, on at first since 2.4: Android lays its screens out as on a tablet, with a taskbar, and with two panes in Settings and in apps that have them. Turned off, Android is laid out as on a phone, sharp and filling the screen. The switch takes effect the next time Android starts.

Android's own Settings show Wi-Fi and Bluetooth as off, and Bluetooth cannot be turned on: there is no such hardware inside Nestvane. Android is online all the same, over the iPhone's Wi-Fi or cellular connection.

## JIT (optional, needs a debugger)

Apps' own native code (games, Flutter and React Native apps, browsers' engines) normally runs 70 to 90 times slower than the rest of Android, because iOS does not let an app make code of its own. It may when Nestvane was started with a debugger attached. Nestvane then translates such code on the device and it runs at nearly full speed.

Since 2.5.1 this needs no switch: open Nestvane from StikDebug and the JIT is used; open it as usual and Nestvane interprets that code as before, with no wait. More → Settings → Speed has:

- **JIT (needs a debugger)**, on at first. The row shows **Running** when Nestvane was opened with a debugger and the JIT is in use, and **Not opened from a debugger** otherwise. Turned off, the JIT is never used.
- **Open with StikDebug**: opens StikDebug, which asks once (**Enable and Run Script**) and then starts Nestvane with its debugger and its universal script. Close Nestvane first.

What it takes on iOS 26 and later (tried on an iPhone 17 Pro with iOS 27.2.1 and StikDebug 3.2.2):

1. StikDebug installed, with a pairing file, and the LocalDevVPN app connected.
2. The developer of Nestvane trusted once, in Settings → General → VPN & Device Management: an app that another app starts is refused until then ("Untrusted Developer").
3. If StikDebug says "Failed to create tunnel … Connection reset by peer", its pairing file is one the device no longer accepts. A new one can be made on a Mac with the phone on its cable, without a prompt on the phone, with pymobiledevice3's `RemotePairingLockdownService`; StikDebug wants the keys `alt_irk`, `identifier`, `private_key` and `public_key`.

On that iPhone 17 Pro, opened from StikDebug, Nestvane reported "JIT: iOS 27, 64 MiB made executable by the debugger, which then detached" and reached Android's home screen in 6.5 s; opened as usual, 6.6 s. Which app code it then translated was not checked on that phone (its Android has no apps of that kind installed); the translation itself is the one of 2.0, tested on an iPad Air.

- Since 2.5.2 it also covers a program started with `execve` from an app's own files or from `/data/local/tmp`, such as Termux's programs. This was released without a run on a device with the JIT; if a program started from a shell misbehaves only with the JIT, turn the JIT off and tell us.
- It sets aside 64 MB for translated code, which counts as memory in use. At most six Android processes use it at a time; the one in front comes first.
- Each process that uses it needs its own copy of Nestvane's code table in the address space, about 10 GB of contiguous addresses. A device with less than 7 GB of memory, such as an iPhone 14, does not have that much left once Android has started, so there the JIT stays off.
- iOS 17.0 to 17.3: start Nestvane from Xcode (or attach lldb to it as it starts) and detach again.
- Xcode on iOS 26 and later does not answer the JIT's request and stops at it: set `NESTVANE_JIT=0` in the scheme when debugging Nestvane itself.

If an app misbehaves only with the JIT, turn it off and tell us which app.

## Translating an app's libraries on a Mac (experimental)

The JIT is one way to make an app's own native code fast. The other is to translate it on a Mac beforehand, as Android's own code is, and copy the result into Nestvane. No debugger is needed afterwards, and it works on an iPhone 14 too.

**This is for people who sign Nestvane themselves, which today is everyone who runs it.** iOS loads code into an app only when the same developer team signed both, so the translation has to be signed with the certificate *you* signed Nestvane with. Nobody else can do that step for you, we cannot ship translations of other people's apps, and it cannot be done on the device. If Nestvane ever comes from TestFlight or the App Store, this way will not work with that copy.

You need a Mac with Xcode, a clone of the repository, the app's APK, and your signing certificate in the Mac's keychain (`security find-identity -v -p codesigning` lists it). If a signing service signed Nestvane for you, the certificate is theirs and you cannot use this.

```sh
unzip -j app.apk 'lib/arm64-v8a/*.so' -d libs
tools/translate-extra.py out myapp libs/*.so --identity "Apple Development: ..." --device <device UDID>
```

The second command rewrites the libraries, links them into `out/myapp.dylib`, signs it and copies it into Nestvane's `Library/Translations` on the device. Nestvane uses it from its next start.

- Tried with WeChat Read on an iPad Air: 95 libraries (57 MiB) translated in 48 seconds into a 149 MiB file.
- A translation is found by the content of the library. When the app is updated its libraries change and the translation is no longer used: run the command again with the same name.
- Only libraries that Android unpacks when it installs the app were tried, not ones an app loads straight from its APK. The app's Java code is not covered.
- All translations together have about 255 MB of addresses. A second app needs `--first-base` set above the addresses the first run printed.
- A library the rewriter cannot translate is left to the interpreter, as before.

There is no single command for all of this yet and no check for stale translations; both are planned.

## Root

Root is off until you turn it on.

1. More → Settings → **Allow root**.
2. Start Android again: More → **Stop Android…**, then Start Android (or close Nestvane and open it). The switch is read each time Android starts.
3. When an Android app runs `su`, iOS asks whether that app may have root. Your answer is kept.

The apps that have asked are listed under Allow root in Settings, by name; turn one off to refuse it from then on.
An app with root can read and change every app's data in Android, so allow only apps you trust.

## KernelSU Manager

Nestvane answers KernelSU's own interface, so the official KernelSU Manager can manage root instead of (and together with) the iOS prompt.
There is nothing to flash and no kernel to patch: the part of KernelSU that lives in the kernel is answered by Nestvane's kernel layer.

1. Turn on root as above.
2. Download the Manager from [KernelSU's releases on GitHub](https://github.com/tiann/KernelSU/releases): the file named like `KernelSU_v3.3.1_32680-release.apk`. Only the Manager signed by KernelSU is recognized; builds from other projects or forks are not.
3. Install it (any of the ways above) and open it. The first time, it sets up its tools for about a minute before its first screen; after that it opens normally.
4. Its home screen says **Working**, with the version. It also says GKI mode is meant for testing; that note is about real phones' kernels and does not apply here.
5. The **Superuser** tab lists your apps. Open one and turn on **Superuser** to give it root, or off to take it away.

The answers are shared: an app you allow in the Manager is allowed in Nestvane's Settings, and an app you allowed in the iOS prompt shows as allowed in the Manager.
An app with root can use KernelSU's way (as KernelSU's own tools do) or `su`; both follow the same answers.

What does not work:

- **Modules.** The Module tab lists none and installing one does nothing useful: nothing runs KernelSU's `ksud` while Android starts, and there are no overlay mounts for a module's files.
- **Installing or patching a kernel or boot image** from the Manager. There is no kernel image to change, and nothing needs one.
- App Profiles beyond on and off (a custom user, groups or SELinux domain): the Manager shows the default profile, and root is always full root.

## Backing up and restoring Android

A backup is one file with Android's apps, their data, its settings and your root answers.
The shared folder is not in it: it is in the Files app already.
An iPhone backup (iCloud or a computer) already includes Android's data. A Nestvane backup is for going back to a moment, before trying something with root for example, or for moving only Android to another device.

**To back up:** More → **Back Up Android…** → Back Up. Android stops while the file is written, then you choose where to keep it (On My iPhone, iCloud Drive, or another app), and Android starts again. The file is named like `Nestvane-Backup-2026-11-25-1030.aar`. Make sure there is about as much free space as Android's data takes; the menu says how much.

**To restore:** More → **Restore Android…** → Choose Backup…, and pick the file. Android stops, its apps and data are replaced by the backup's, and it starts from the backup.
What Android had before is kept until Android reaches its home screen from the backup; if it stops before that, the previous Android is put back.
The apps' root answers come back with the backup at once. Whether root is on comes back too, and applies as Android starts from the backup.

A backup made by one version of Nestvane is meant to be restored by the same or a later version.

## When Android seems stuck

- Wait a little: apps' own native code is interpreted and can be slow, and the first start of a large app takes time.
- **More → Export Diagnostics…** writes one text file with what every Android thread is waiting for, memory and Android's recent log, and opens the share sheet. Attach it to a bug report. It can name your apps and accounts, so read it before you share it.
- **More → Submit a Bug…** opens a new GitHub issue with the versions filled in.
- **More → Stop Android…** and then Start Android starts Android again without losing anything.

How to report it, and where, is in [reporting.md](reporting.md).

## Text messages

Android here has no phone number and no radio. **More → Send Text Message…** takes a sender and a text and hands them to Android as a message it received: Messaging shows it, and an app that waits for a code by SMS receives it. Nothing is sent to anyone.
