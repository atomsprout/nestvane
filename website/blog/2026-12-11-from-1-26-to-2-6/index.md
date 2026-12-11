---
slug: from-1-26-to-2-6
title: "Nestvane 1.26 to 2.6: app stores, Termux, and code that is no longer only interpreted"
description: Fifteen releases. App stores and Termux came first, then an optional JIT, an interpreter four times as fast, a rebuilt Android with ART's fast interpreter, and a main loop that does less while nothing happens.
date: 2026-12-11
authors:
  - name: AtomSprout
    url: https://github.com/atomsprout
tags: [nestvane, android, ios, release, performance]
---

The last post ended at 1.25. Fifteen releases later Nestvane is at 2.6. The first four brought app stores and Termux. Most of the rest went at one weakness from several sides: code that Nestvane cannot translate ahead of time on a Mac, an app's own native libraries above all, was interpreted, 70 to 90 times slower than the rest of Android.

This post goes through them in order, with the measurements, what was released without passing its check, and what is still not explained.

<!-- truncate -->

The short version: F-Droid comes with Android, and microG with Aurora Store can be turned on. Termux runs. On devices with 7 GB of memory or more a JIT translates apps' native code when a debugger is attached. Where there is no JIT, the interpreter is about four times as fast as it was. Installed apps' Java code runs in ART's fast interpreter. An iPad gets a tablet's layout. Android starts in about 5.6 seconds on an iPad Air and an iPhone 17 Pro, and in 7.5 to 8 seconds on an iPhone 14. 97 of the 106 apps tried open, where it was 88 of 104.

## 1.26 to 1.29: stores and a terminal

**microG passes its own check (1.26).** microG, the open-source stand-in for Google's services, has to show apps the signature of Google's own. As in LineageOS, an app that asks for the permission "Spoof package signature" and names a signature in its manifest gets that signature from the package manager, once the person grants it. Nothing has it by default.

**Stores (1.27).** F-Droid is there from the start: no account, nothing sent to Google. A switch in the app's settings, off by default, adds microG and Aurora Store, which installs apps from Google Play. Before it turns on, the app says what that means: once you register the device or sign in to a Google account in microG, details of the device go to Google.

**A warning when the signature is wrong (1.27).** Signed with a free Apple ID, or by a tool that drops a capability, Nestvane cannot run Android's code as translated and interprets all of it. Android then takes a quarter of an hour or more to start, and one person's report looked as if it never would. The app now says so as it opens, and which capability is missing.

**Termux (1.28).** Its shell shows its prompt, `pkg install python` downloads and installs, and Python 3.14 runs. What it took applies to any program Android was not built with:

- Nestvane's Android keeps four registers (x25 to x28) for the runtime, so its `setjmp` does not save them. Programs built elsewhere use them, and Termux's shell crashed after a `longjmp`. Programs without a translation now get a `setjmp` and `longjmp` that keep them.
- A controlling terminal, job control, and Ctrl-C reaching the foreground process group.
- `kill` with ten more signals. Before, any signal but SIGQUIT, SIGKILL and SIGTERM left the sender waiting for good.
- Programs laid out for 4 KB pages (Android here uses 16 KB pages), "#!" scripts, POSIX timers, and symbolic links in an app's own directories.

Everything Termux runs was interpreted, so it was slow: a one-line Python sum to a million took about 15 seconds, and installing Python about 35 minutes.

**F-Droid as an ordinary app (1.29).** In 1.27 and 1.28 F-Droid was part of the system, which Android sets up at every start. On an iPhone 14 that made the start 6 to 15% slower. Now it is installed once, after Android's first start, and can be uninstalled.

## 1.30 and 1.31: address space again

All of Android's processes share the address space iOS gives one app, and it runs out before memory does. 1.20 and 1.23 had app processes share their parent's read-only memory.

**Writable memory is shared until it is written (1.30).** A process gets its own copy of a megabyte only when it writes there. 45 seconds after the start, Android's processes take 22.8 GB of address space on an iPhone 14, where 1.29 took 26.6 GB. An app process takes 0.4 to 0.6 GB, down from 0.7 to 0.8.

It cost about 4% of the start on the iPhone 14, more than the check allowed, and 1.30 was released without passing. More on that below.

**WeChat opens every time (1.31).** An app's own libraries must lie in a part of the address space set aside for them. WeChat's are 47 to 61 MB each and together filled it. When one more did not fit, the whole app fell back to the slow interpreter and stopped at its splash screen. There is now a second part of the same size. WeChat reached its sign-in screen ten times out of ten, on an iPhone 14 and on an iPad Air.

**The first start after installing reads ahead (1.31).** A start reads what it needs from storage ahead of time, from lists the start before it made. The first start after an install had no lists and took 15 to 40 seconds. The lists now come with the app: 6.1 to 7.3 seconds on an iPad Air, against 11.5 to 21.9 without.

## 2.0: an optional JIT

iOS does not let an app make code, which is why Nestvane translates on a Mac. It does allow it once a debugger has attached to the app. 2.0 uses that when there is one: an app's native code is translated on the device, 8 KB at a time, when it is first run.

On an iPad Air, in copies of Android's own crypto and compression libraries that had no translation: SHA-256 of 8 MB in 0.44 s instead of 3.0 to 6.0 s, gzip of 11 MB in 0.87 s instead of 18 s. The results were the same as with the translated libraries in all 24 checks.

It has a price in address space. Each Android process that uses it needs its own view of Nestvane's code table, about 10 GB of contiguous addresses, and at most six processes get one. An iPad Air with 8 GB has room. An iPhone 14 with 6 GB does not once Android has started, so the JIT stays off there.

Without a debugger Nestvane starts as before. The JIT is something extra for those who can set it up, and the rest of this post is mostly about making things faster without it.

## 2.1 and 2.2: the interpreter

**Four times as fast.** 2.1 ran decoded instructions in stretches and found memory through a small cache of pages. 2.2 went further: a stretch of code up to its branch is made into a row of handlers once, each with its instruction already taken apart, and the rows go on to one another without coming back to a loop. A compare and the branch after it are one step. Loads and stores go straight to the page.

| On an iPad Air, a program interpreted as a whole | 2.1's way | 2.2 | |
| --- | --- | --- | --- |
| the benchmark | 1.45 s | 0.39 s | 3.7 times |
| a loop of additions, 20 million rounds | 1.39 s | 0.33 s | 4.2 times |
| a loop of mixed integer work, 20 million rounds | 3.5 s | 0.65 s | 5.4 times |

2.0 took 3.1 to 3.5 s for the same benchmark. Translated ahead of time it takes 0.033 s: translated code is still twelve times faster, and what can be translated should be.

By the figures [Kernarium](https://github.com/imxieyi/Kernarium) publishes for its interpreter, this one is level or ahead. That compares with its published figures; both were not measured on one device.

**The scheduler (2.1).** Choosing the next thread went through all of them, hundreds, each time. There are now lists of those that can run and of those that wait. Of the 44.5 s the main loop worked while an app opened, that had been 3.1 s, and 1.7 s after.

**More cores while an app opens, on iPads (2.1).** All system calls run on one thread, and apps' threads mostly ran on it too. On a device with four fast cores or more, a thread's code now goes to another core whenever another thread could run. WeChat Read's reading page was ready in 15 to 22 s instead of 20 to 30 s. On an iPhone 14 the measurements scattered too much to say, so it stays off there.

**Apps that open now (2.2).** Seven large apps that stopped at their start reach their first screens. The causes were small and unrelated:

- **WPS Office and bilibili:** Android was told it has one processor. WPS makes a pool of "processors − 1" threads and stopped with an exception. Android is now told of two.
- **UC and Quark:** their browser core is built for 4 KB pages and asked for memory protection at an address that is not a whole 16 KB page.
- **Opera:** it asked `epoll` for kinds of events Nestvane did not know, and was left waiting.
- **Zoom and iQIYI** opened with nothing changed for them.

One more: after 62 app processes had ever been started, no app could be started until Android was restarted. Each takes a mount namespace, and there was a limit on how many were ever made.

Two games that iOS does not have were tried for the first time, [Unciv](https://f-droid.org/packages/com.unciv.app/) and [Andor's Trail](https://f-droid.org/packages/com.gpl.rpg.AndorsTrail/), and they open.

## 2.2.1: saving

When an app calls `fsync`, Nestvane commits Android's data volume to its store, at most once every two seconds. Every commit handed the store the bytes of every file to compare, 187 MB with ten apps installed, and Android stood still until it was done.

A commit now takes only the files that changed, and the store is written on a thread of its own. This is the first work of Nestvane's Linux layer that does not run on the main loop.

| On an iPad Air, the 75 s in which WeChat Read is opened | 2.2 | 2.2.1 |
| --- | --- | --- |
| time the main loop spent on commits | 5.5 to 6.3 s | 0.2 s |
| the longest | 1.0 to 1.5 s | 14 ms |

## 2.4: Android, built again

There was no 2.3: what was planned for it is in 2.4.

**Installed apps' Java code.** The apps that come with Android have their Java code compiled ahead of time, and Nestvane translates that. An app you install has none, so ART interprets it. ART's fast interpreter, nterp, is written in assembly and uses the four registers Nestvane keeps for itself, so it had been switched off, and such code ran in ART's slowest interpreter. Android was built again with an nterp that does without those registers.

| On an iPhone 14, the same build | nterp on | nterp off |
| --- | --- | --- |
| Unciv, from its icon to its menu | under 4 s | 4 to 6 s |
| Unciv, from Quickstart to the game | under 4 s | 6 to 8 s, 12 to 14 s |

**A tablet's layout on an iPad.** A taskbar, and two panes in Settings and in apps that have them. It had been an experimental switch, with the home screen's search box lying over the dock. That is fixed, and it is the default on an iPad.

**Cameras.** Photos up to 1920×1080 and video at 1280×720, where both were 640×480.

## 2.5 to 2.5.2: finishing what 2.4 prepared, and the JIT again

**Libraries inside the system's APKs run translated (2.5).** Android loads some native libraries straight out of an APK. Nestvane finds translated code by the address a library is loaded at, and the linker took such addresses by file only. 2.4's linker takes them by file and offset, and 2.5 hands it those: twenty libraries, in the apps that come with Android. What it saves was not measured.

**VP9 goes to the system's decoder (2.5)**, on iOS 26.2 and later, which has one an app may ask for. Tried with one 720p clip on an iPad Air.

**The JIT from StikDebug (2.5.1).** StikDebug starts an app suspended and attaches before it runs, so Nestvane knows at once whether it has a debugger: no switch to turn on first, and no five-second wait for one. On an iPhone 17 Pro:

| 8 MiB of data, libraries with no translation | translated ahead of time | interpreted | JIT |
| --- | --- | --- | --- |
| sha256sum | 33 ms | 725 ms | 80 ms |
| gzip -6 | 190 ms | 1460 ms | 250 ms |

**Programs started from a shell (2.5.2).** The JIT translated only libraries an app loads. A program that a shell starts, as everything in Termux is, had its whole process interpreted, Android's own libraries included. With the JIT such a program is now loaded where the JIT can translate it, and Android's libraries run their translations.

2.5.2 was released without a run on a device with the JIT: neither device that can use it was at hand. What was tested is the loading, on an iPhone 14 with the program's own code interpreted: sha256sum of 8 MiB in 70 to 81 ms instead of 1.5 to 1.7 s.

## 2.6: less work while nothing happens

Left at the home screen, Nestvane's main loop still woke about 450 times a second, and each time looked through every Android thread, about 800, for one whose wait had run out.

Waits with a time limit are now kept in the order of their times, so a look takes those that are due and leaves the rest. And a thread that waits for the host with nothing coming is looked at less often the longer the wait has lasted, up to every 10 ms.

| One minute at the home screen, iPhone 14 | 2.5.2's way | 2.6 |
| --- | --- | --- |
| wake-ups of the main loop per second | 440 to 514 | 133 to 154 |
| threads looked at per look at the timers | about 815 | 2.4 to 6.8 |
| time in these looks | 4.5 to 6.5 s | 0.25 to 0.33 s |

The whole app's processor use and the battery were not measured.

## Start time

![Two bar charts of the median start time for each release from 1.25 to 2.6, on an iPhone 14 and on an iPad Air](./boot.png)

The rule is unchanged: before a release Android is started several times on a test device, and the median, after a first start that is not counted, is compared with the recorded baseline.

On the iPad Air the start went from 7.5 seconds to 5.5 by 1.31 and has been level since. The iPhone 17 Pro went from 6.8 to 5.6 seconds.

The iPhone 14 is a different story. Four releases went out without passing there:

- **1.30:** 5.4 to 7.5% slower. The cause was known, the new sharing of memory, at about 4%.
- **1.31 and 2.0:** 19 to 20% slower. That day the same build took anywhere from 7.4 to 13 seconds on that phone. Alternating old and new builds found no change that was reliably slower. The cause was never found. 2.1 measured 7.5 seconds again.
- **2.5.1:** 14 to 24% slower in three runs. Its change runs only with the JIT, which an iPhone 14 leaves off.

What 2.5.1 did show is that starts on this phone fall into two kinds. In one, about 32,000 pages are read from storage and the start takes about 8 seconds. In the other, iOS no longer holds Nestvane's files in memory, about 60,000 more pages are read, and the start takes 10 to 11 seconds. A run's median depends on how many of the slow kind it happens to meet. What makes iOS drop the files is still not known. Now and then one start takes 20 seconds, which is not explained either.

Two things about the rule did change. A start within 10% of the baseline now counts as level, where it was 5%: on the iPad one build read between 5.5 and 6.3 seconds over a day. And the iPhone 14 is started eleven times instead of six.

## Decided against

A mode for free Apple IDs, a package for TrollStore, and iOS 16 were each asked for. All three were looked at and are not planned.

A free Apple ID does not get the capability that gives an app enough address space, and Android uses about 34 GB of it by the home screen. Fitting into the 5 to 6 GB an app gets without it would mean a different design of memory, one pool shared by all of Android's processes behind a software MMU. Two similar projects already run with a free account. Nestvane stays what it is, a personal research project that needs a paid developer account.

## What is not explained, and what has not changed

- **Android can stand still.** In the forty or so test runs before 2.6, four stopped midway, in two stretches of about 20 minutes, with the old way of looking at the timers as well as the new. The twelve runs after were clean. Whether 2.6 causes it is not known. 2.6 was released with this open.
- **Android's suspend service can stop.** It did with two changes to how waiting threads are woken, in 3 of 10 runs. Those changes are in the code and off.
- **Luanti can stop under the JIT** when it installs a game.
- **System calls still run on one thread.** A design for more is written down, not built. Looked at closely for 2.6, the 1.6 seconds `mmap` takes while an app opens are 75,000 calls of 21 microseconds each, so there is no single slow call to fix.
- **Without the JIT, an app's own native libraries are still interpreted**, four times faster than before. The JIT needs a debugger and a device with 7 GB of memory or more.
- **A paid Apple developer account is still needed.**
- **With many large apps open, those in the background are still ended sooner than on a phone.**
- **Zhihu, NetEase Cloud Music and 12306 do not open.** Bluetooth cannot be turned on. VP8 and AV1 are decoded in software, and VP9 too before iOS 26.2.
- **Most of these releases were tested on one or two devices**, and 2.2 and 2.2.1 on an iPad Air only.

The record of every step, including what did not work, is in [`results/G0.md`](https://github.com/atomsprout/nestvane/blob/main/results/G0.md) (in Chinese), and each release has its notes on [GitHub](https://github.com/atomsprout/nestvane/releases).
