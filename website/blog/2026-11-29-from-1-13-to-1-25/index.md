---
slug: from-1-13-to-1-25
title: "Nestvane 1.13 to 1.25: more apps, then less of everything"
description: Thirteen releases. The first five made more apps work and rebuilt Android; the last eight cut address space, memory and start time. Android now starts in about 7 seconds on an iPhone 14.
date: 2026-11-29
authors:
  - name: AtomSprout
    url: https://github.com/atomsprout
tags: [nestvane, android, ios, release, performance]
---

The last post ended at 1.12. Thirteen releases later Nestvane is at 1.25, and the work changed character halfway. Up to 1.17 it was still about what Android apps need: cameras, more apps, a rebuilt Android with hardware video decoding. From 1.18 on, every release was about using less: less address space, less memory, less time to start.

This post goes through both halves, with the measurements, and what was measured and then not done.

<!-- truncate -->

The short version, on an iPhone 14: Android starts in 7.2 seconds where 1.12 took 8.5, uses 2.48 GB of memory, plays 4K video with the phone's own decoder, and no longer ends apps in the background in the test that used to end eleven. 88 of the 104 apps tried open.

## 1.13 to 1.17: what apps needed

**Cameras** (issue #5, item 14). 1.13 lists a front and a back camera, and photos and video are saved to the gallery. 1.14 added the old camera interface that apps like Open Camera still use. Pictures are 640×480.

**Fifty more apps.** 1.13 tried fifty mainstream apps, 104 in all. Opening many of them one after another showed problems one app never does: iOS ending Nestvane, Android coming to a stop, WebView hanging. Each was fixed. Apps that use JNA or Rust libraries now run natively instead of falling back to the interpreter.

**WebView no longer crashes after a few seconds.** Chromium's renderer locks and unlocks memory it can discard, through two requests of Android's shared-memory driver that Nestvane's Linux layer refused. Chromium then freed memory that was still in use. 1.14 answers them.

**More of Settings opens.** 1.15 added the providers for contacts, calendar, blocked numbers and the user dictionary, and Safety & emergency opens. Four more pages (Network & internet, Connected devices, Sound & vibration, Accessibility) still stopped, because Android had no Wi-Fi or Bluetooth service at all.

**Android, rebuilt.** Some things cannot be fixed from the app's side. 1.16 rebuilt Android: it has a Wi-Fi and a Bluetooth service now (both report "off", but they exist, and those four pages open), the home screen turns with the device, and H.264 and HEVC video up to 1080p goes to the iPhone's own decoder. Playing 1080p at 30 frames a second, the app went from 166% of one core to 42%.

1.17 finished what 1.16 left: airplane mode really cuts the network, and the built-in keyboard's number row types numbers.

## 1.18: it was never memory

With many apps installed Nestvane misbehaved in ways that looked like running out of memory. It was not memory. It was address space.

All of Android's processes and Nestvane itself share about 63 GB of address space, and each app process took 1.1 to 1.3 GB of it. When it is used up, iOS gives no more, however much memory is free.

1.18 always keeps 2 GB of address space back, and when it runs short, the Linux layer has Android end a cached app instead of waiting for iOS to end everything. That also made 4K possible: handing 4K video to the hardware decoder used to push the app over, and now H.264 and HEVC play at 4K at about 29 frames a second, where software managed 8.8.

1.19 removed one process that used to run all the time, about 0.9 GB of address space, and a shader that cannot be built no longer ends the app.

## 1.20 and 1.23: sharing what nobody writes

Every Android app process starts as a copy of one parent, zygote. Nestvane keeps a table per process, one entry per megabyte, that says where each megabyte of Android's address space really is.

![Left: one process's table, each megabyte of Android's address space pointing at memory on the iPhone or nowhere. Right: after fork, read-only megabytes are shared and writable ones are separate](./memory.png)

Until 1.20 a new app process got its own copy of every megabyte. 1.20 shares the megabytes that hold only read-only mappings of files between parent and child, about 300 MB less address space for each app. In the same test (seven apps opened in turn for three rounds), the number of background apps ended went from 11 to 2.

1.23 counts read-only anonymous memory too. Android's processes together went from 31.7 GB of address space to 26.4 GB.

One step further was measured and not taken: sharing by page instead of by megabyte, for the megabytes that have something writable in them. In zygote those hold 175 MiB of writable mappings against 135 MiB of read-only ones. More than half would still be private, and the whole table would have to change from megabytes to pages, for at most 135 MiB per app. Not worth it.

## 1.21: a file replaced from outside

A small release. When a file in the shared folder was replaced or cut short from the Files app while Android had it mapped, the next read of a missing page ended the whole app. Such a page now reads as zeros, and Android sees the new file when it opens it again. The release package also no longer carries paths from the build machine.

## 1.22: the lookup table, built ahead

Translated code finds where to jump through a table: for every instruction of Android's code, where its translation is. The table was made page by page as code was first reached.

Profiling on the phone showed the thread that runs Android spending a tenth of the start on exactly that. 1.22 records which pages a start needed, and on the next start another thread builds them ahead. The start went from 8.4 to 7.7 seconds, 8.2% faster.

## 1.24: a start that finds nothing in memory

The start times above are for when iOS still holds the app's files in memory. After an update, after a restart of the phone, or when the phone has been busy, it does not, and a start has to read about 1.4 GB from storage.

![Bars: no reading ahead 12.4 s; 1.23's reading ahead 9.8 to 10.5 s; 1.24's 8.3 to 8.8 s; 1.25 cold 8.4 s and warm 7.2 s](./cold.png)

1.24 reads ahead in the order of need: translated code in the order the last start used it, system files in the order Android first opened them, Android's own data as well, and all of it beginning in `main()`, before anything is on the screen. A cold start went from 9.3–9.8 seconds to 8.3–8.8.

Two things were tried and dropped. Asking the system to read ranges ahead was slower than touching the pages ourselves. More threads did not help either: the limit is how fast the storage reads.

The same release fixed two faults that showed only now and then, both met while testing:

- **A `write` could lose its data.** When the bytes happened to lie across two separate pieces of memory, the call failed. This was also why some `dumpsys` commands printed nothing.
- **A video could play without sound.** Android's audio service uses a lock with priority inheritance. The Linux layer changed that lock's word in two steps instead of one, and now and then taking the lock failed with an error that should be impossible, and the service stopped.

And what an app writes is now saved within seconds, whether or not the app asks.

## 1.25: not copying

Before changing anything, the Linux layer counted how often it set up a mapping by copying bytes. In one start: 24,146 times, 1,685 MiB.

Most of it, 1,250 MiB, was zeros. When Android asked for memory it would use later, a thread's stack or a region for its allocator, the Linux layer made a zeroed block and copied it into place, so every thread's megabyte of stack was written once before it was ever used. New memory is zero already. Nothing needs writing.

The other 433 MiB was file content: the last page of each file, an app's own libraries, and the code of every program as it starts. These are now shared, a process getting its own copy of a page only when it writes there. 54 MiB of copying is left.

The start is about 0.3 seconds shorter, and the app uses 2.48 GB where 1.24 used 2.93 GB. In the regression test no background app was ended, in three runs.

**Signal opens every time.** Testing more apps for this release, Signal opened about one time in seven. It was not the new changes: with them turned off it failed the same way. An app's untranslated libraries have to lie within 1 GiB of Android's own code, so that native code can jump to them, and that gigabyte was nearly full of address space that was only reserved, never used, most of it the 16 MiB guard Android keeps for each thread. Those reservations can be anywhere. With them moved out, Signal opened five times of five.

## Start time

![Bar chart of the median start time on an iPhone 14 for each version from 1.6 to 1.25](./boot.png)

The rule is unchanged: before a release, six starts on the same iPhone 14, and the median of the last five is compared with the recorded baseline.

Ten releases in the middle were a little slower than the baseline. They added features, and starts of one build differ by a few per cent anyway; when a release looked slower, old and new were installed in turn on the same phone. The rule now says so plainly: within 5% of the baseline counts as level, and a result that is level but slower is not recorded, so the bar does not creep.

## On other devices

After the release, the same package went onto an iPhone 17 Pro that still had 1.7 and 24 Android apps on it.

| | 1.7 | 1.25 |
| --- | --- | --- |
| Start, median of five | 7.3 s | 6.8 s |
| Memory after the start | 3.35 GB | 2.71 GB |

A cold start there takes about as long as a warm one (6.5 s): its storage is fast enough that reading ahead finishes in 1.7 seconds. The first start after updating straight from 1.7 took 17 seconds, since there was no record yet of what to read ahead. And starts vary more on that phone, mostly between 5.7 and 7.4 seconds, with two of about fifteen at 9.1 and 11.6.

A day later it went onto an iPad Air (M3) that had 1.8 and 37 Android apps. The median of five starts is 7.5 seconds, level with 1.7's 7.6 there, and memory is 3.32 GB: more apps, and a display with more pixels. Starts vary most on this iPad, from 6.4 to 12.4 seconds; the slow ones are those where iOS had dropped the app's files from memory. The first start after updating took 40 seconds. 1080p video plays at 28 frames a second.

The tablet layout, an experimental switch in the app's Settings since 1.16, was tried on a real iPad for the first time. Android starts as fast with it, and Settings, Telegram (in its own tablet layout), Element and a clock app show, in landscape and in portrait. One thing is wrong: the home screen's search box lies over the icons of the dock. The switch stays off by default.

## What has not changed

- **Running Nestvane still needs a paid Apple developer account**, for the capability that gives it enough address space.
- **An app's own native libraries are still interpreted.** Apps whose work is there are slow or do not open; 16 of the 104 tried do not.
- **WeChat opens some times and not others.** Its own libraries are 47 to 61 MB each and nearly fill that same gigabyte. This is the next thing to do.
- **With many large apps open, those in the background are still ended sooner than on a phone.**
- **The cameras give 640×480**, VP9 and AV1 are decoded in software, and there is no Bluetooth.
- **These eight releases were tested mainly on one iPhone 14.** 1.25 was also run on an iPhone 17 Pro and an iPad Air. In the tablet layout the home screen's search box lies over the dock's icons, and split screen, drag and drop, a keyboard and a mouse were not tried.

The record of every step, including what did not work, is in [`results/G0.md`](https://github.com/atomsprout/nestvane/blob/main/results/G0.md) (in Chinese), and each release has its notes on [GitHub](https://github.com/atomsprout/nestvane/releases).
