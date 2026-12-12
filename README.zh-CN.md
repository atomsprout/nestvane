<p align="center">
  <img src="docs/images/icon.png" width="120" height="120" alt="Nestvane 图标">
</p>

<h1 align="center">Nestvane</h1>

<p align="center">
  <strong>在 iPhone 的一个 App 里运行 Android 17。</strong><br>
  不用 JIT，不越狱，不用虚拟化。
</p>

<p align="center">
  <a href="https://atomsprout.com/nestvane/">网站</a> ·
  <a href="https://github.com/atomsprout/nestvane/releases">下载</a> ·
  <a href="docs/zh-CN/README.md">文档</a> ·
  <a href="https://discord.gg/eGzEaP6TzR">Discord</a> ·
  <a href="https://t.me/atomsprout">Telegram</a> ·
  <a href="README.md">English</a>
</p>

<p align="center">
  <img alt="状态：早期版本" src="https://img.shields.io/badge/status-early%20release-ff7a59">
  <img alt="Android 17" src="https://img.shields.io/badge/Android-17-3fe0b0">
  <img alt="iOS 17 及以上" src="https://img.shields.io/badge/iOS-17%2B-5aa9ff">
  <img alt="arm64" src="https://img.shields.io/badge/arch-arm64-9b7bff">
  <a href="LICENSE"><img alt="许可证：Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-f2c14e"></a>
</p>

<p align="center">
  <img src="docs/images/app-start.png" width="190" alt="Nestvane 的启动画面，显示 Starting Android">
  <img src="docs/images/android-home.jpg" width="190" alt="Nestvane 里的 Android 桌面，有时钟、Files 和 Settings">
  <img src="docs/images/android-wikipedia.png" width="190" alt="Android 版 Wikipedia 在 Nestvane 里显示首页">
  <img src="docs/images/app-settings.png" width="190" alt="Nestvane 的设置页">
</p>

<p align="center">
  <a href="https://www.youtube.com/shorts/wDVr3-UY1Ec"><img src="docs/images/video.jpg" width="190" alt="播放视频：一台 iPhone 在 Nestvane 里显示 Android 桌面"></a><br>
  <a href="https://www.youtube.com/shorts/wDVr3-UY1Ec">▶ 观看 Nestvane 运行的视频（YouTube）</a>
</p>

---

Nestvane 在一个普通的 iOS App 里启动完整的 Android 17 系统（由 Android 开源项目 AOSP 构建）。你可以从 F-Droid、
通过 Aurora Store 从 Google Play，或者用 APK 文件安装 Android 应用，用触摸操作它们，应用的数据在两次启动之间保留。

iOS 不允许 App 创建可执行内存，所以运行另一个系统的代码的常规办法——即时编译（JIT）或虚拟化——都走不通。
Nestvane 走的是剩下的那条路：**把 Android 重新构建并提前翻译**，翻译好的代码随 App 一起签名发布；再由一层
**专为这个 App 写的 Linux 内核层**，给这些代码提供它们所期待的系统。

> **感谢两个同类项目。** [两仪（Twoyi）](https://twoyi.app/)证明了不用 JIT、只靠提前翻译，Android 就能在 iPhone 上可用，
> Nestvane 走的是这个思路。[Kernarium](https://github.com/imxieyi/Kernarium) 以开源的方式在 iOS 上运行真正的 Linux 内核，
> 是可以学习的那个系统。Nestvane 没有使用它们的任何代码，是从零写的；[三者的对比见这里](docs/zh-CN/comparison.md)。

> **目前 Nestvane 只有开发者能用。** 唯一的办法是用付费的 Apple Developer Program 会员（每年 99 美元）给 IPA 签名，再侧载安装。没有 App Store 版本，也没有 TestFlight 版本；没有开发者账号的普通用户现在还用不了。见 [docs/zh-CN/installing.md](docs/zh-CN/installing.md)。

## 现在能做什么

- **Android 17 启动到桌面**：约 7 秒，安装或更新后的第一次约 15 到 17 秒。运行的是原版的 `init`、`zygote`、`system_server`、
  SurfaceFlinger、Launcher3、Settings 和 Files。
- **安装并运行 APK**：从别的 App 用 Nestvane 打开 APK，或者在 Nestvane 里选 *Install APK…*。
- **Termux**：命令行、`pkg` 和它装的包都能用，`pkg install python` 装上 Python 3.14 并能运行。Ctrl-C 能打断命令，shell 有作业控制。Termux 跑的东西全是解释执行，所以慢（见下）。
- **应用商店**：F-Droid（自由开源应用的商店）在 Android 第一次启动后自动装上，是普通应用，可以卸载。在 Nestvane 的设置里打开 *Google services*，还会带上 microG（Google Play 服务的开源替代）和 Aurora Store（从 Google Play 装应用），两者都不是 Google 做的。这里的 Android 支持签名伪装，microG 自检能通过，也已经用它登录过 Google 账号。建议用不常用的账号：Google 可能限制这样使用的账号。
- **联网**：Android 应用使用 iPhone 的 Wi-Fi 或蜂窝网络。
- **共享文件**：Android 的共享存储是“文件”App 里的一个真实文件夹（*我的 iPhone → Nestvane → Android*）。
- **桌面小组件**，手机的电量和时区，触摸输入。
- **GPU 图形**：经 gfxstream 和 ANGLE 走 Metal，60 Hz；在 ProMotion 屏幕上可以在 Nestvane 的 Settings 里打开 120 Hz。
- **自己写的短信**：用 *Send Text Message…* 给 Android 一个发件人和一段文字，Messaging 应用把它显示成一条收到的短信。
  等短信的应用（比如读验证码的）也能收到。不会发给任何人：Android 里没有电话号码，也没有射频。
- **更新提示**：Nestvane 每天一次向 GitHub 询问最新的 Release，有新版时提示。
- **视频和声音**：H.264 和 HEVC 视频用 iPhone 的硬件解码器，到 4K 约每秒 29 帧，声音从手机放出来；VP9 在 iOS 26.2 及以后交给 iOS 的解码器（2.5），AV1 是软件解码。NewPipe 能播放 YouTube 的视频流。
- **横屏**：转动设备，Android 里的应用跟着转；要求横屏的应用显示方向正确，桌面也跟着转。
- **相机**：前后两个相机能拍照、录像，画面是 640×480。
- **麦克风**：在 iOS 里允许之后，录音的 Android 应用拿到的是设备的麦克风。新功能，目前只看到 Android 开始录音这一步。
- **应用里的网页**：系统里带了 AOSP 的 Android System WebView 128，和其他部分一样预先翻译。WebView 里打开一篇 Wikipedia 文章 4 到 8 秒。JavaScript 不用 JIT。
- **内置 root，需要时打开**：默认关，在 Nestvane 的设置里打开；之后应用执行 `su` 时，iOS 弹窗问你是否允许，允许后拿到 root，回答可以在设置里改。官方的 KernelSU Manager 也能用：显示 KernelSU 已工作，能给每个应用授权或拒绝 root，和 iOS 里的回答是同一份。它的模块还不能用。
- **备份 Android**：More 菜单里的“Back Up Android”把 Android 的应用、应用数据和设置存成一个文件，放在你选的地方；“Restore Android”再放回去。
- **清理后台**：长按 Nestvane 底栏的 Home 键，结束后台的应用、释放内存。
- **设备的存储**：Android 的“存储空间”显示 Nestvane 所在卷的大小和剩余空间。
- **可选的 JIT，给应用自带的原生代码用**（2.0；2.5.1 起不用开关）：在内存不少于 7 GB 的设备上（iPad Air M3、iPhone 17 Pro）从 StikDebug 打开 Nestvane，或者带着调试器启动，应用自带的原生代码就在设备上翻译，不再解释执行。照常打开则一切照旧。详见 [docs/zh-CN/using.md](docs/zh-CN/using.md)。
- **停住时留下报告**（2.7）：Android 停住超过 5 秒，Nestvane 会写下停在哪里，下次打开时可以分享这份报告。
- **没事可做时少干活**（2.6）：停在桌面时，iPhone 14 上主循环每秒醒约 140 次，原来约 450 次。
- **iPad 上的平板布局**：在 iPad 上 Android 按平板的方式排版，带任务栏，Settings 分两栏；App 的 Settings 里有开关可以换回手机的布局。

## 现在还不能做什么

- **iOS 26.2 之前的 VP9、VP8 和 AV1 交给系统解码，以及所有硬件编码**：这些仍是软件做的。
- **Google 自己的应用和 Play 服务**不带，这是 AOSP。打开 microG 后它可以替代 Play 服务，依赖它的应用有可能用起来，试过的还不多。
- **Termux 装的程序很慢**：它们都没有翻译，全部解释执行。一行 Python 从 0 加到一百万要约 15 秒；用 `pkg` 装 Python 约 35 分钟，大半是 Python 编译它自己的库。
- **自带大量原生代码的应用很慢**：应用自己的原生库是解释执行的，比以前快了约一倍，也能用上单独的核，但离原生的速度还很远。内存不少于 7 GB 的设备上可以用上面说的可选 JIT 来翻译。

完整的清单和背后的测量数据见 [docs/zh-CN/status.md](docs/zh-CN/status.md)。

## 工作原理

<p align="center">
  <img src="docs/images/architecture.svg" alt="Nestvane 架构：Android 应用运行在 Android 17 用户空间之上，代码要么是提前翻译好的原生代码，要么由解释器执行；它们下面是 App 里的 Linux 内核层，再通过图形、存储、网络、声音和输入的桥接到达 iPhone" width="100%">
</p>

| 部分 | 做什么 | 在哪里 |
| --- | --- | --- |
| **重新构建的 AOSP** | 编译 Android 时把寄存器 `x18` 和 `x25`–`x28` 空出来，让翻译后的代码有地方放自己的状态 | [`experiments/aosp/patch.py`](experiments/aosp/patch.py) |
| **静态改写器** | 把客体的每个 ARM64 ELF 变成固定客体地址上的 Mach-O 代码。普通指令原样执行；系统调用和间接跳转经运行时出去 | [`experiments/g0/e3/rewrite.py`](experiments/g0/e3/rewrite.py)、[`tools/build-native-code.py`](tools/build-native-code.py) |
| **Linux 内核层** | Android 看到的内核，运行在用户空间：任务、系统调用、文件与挂载、Binder、信号、套接字、SELinux 表、seccomp | [`runtime/ProbeLinux.cpp`](runtime/ProbeLinux.cpp)、[`runtime/ProbeBinder.cpp`](runtime/ProbeBinder.cpp) |
| **解释器** | 执行没有翻译的 ARM64 代码，比如 APK 里自带的原生库 | [`runtime/AArch64.cpp`](runtime/AArch64.cpp) |
| **通往手机的桥接** | 图形、存储、网络、声音、电量、时区和触摸 | [`ios/`](ios)、[`runtime/HostSocket.hpp`](runtime/HostSocket.hpp)、[`runtime/ProbeData.cpp`](runtime/ProbeData.cpp) |

更多内容见文档：

- [架构](docs/zh-CN/architecture.md)——一篇读完整个系统
- [静态改写](docs/zh-CN/static-rewriting.md)——从 ELF 到 iOS 肯执行的代码
- [内核层](docs/zh-CN/kernel-layer.md)——用户空间里的 Linux 内核
- [设备](docs/zh-CN/devices.md)——图形、存储、网络和声音
- [设计笔记](docs/zh-CN/design-notes.md)——做过的取舍，和最有教益的那些问题
- [构建](docs/zh-CN/building.md)与[现状](docs/zh-CN/status.md)
- [安装发布版](docs/zh-CN/installing.md)、[数字里的 Nestvane](docs/zh-CN/measurements.md)、[试过的应用](docs/zh-CN/compatibility.md)、
  [Nestvane、两仪和 Andarium](docs/zh-CN/comparison.md)
- [四天是怎么做出来的](https://atomsprout.com/nestvane/blog/android-17-inside-an-iphone-app/)（博客，英文）

## 测量数据

1.25 版，除特别说明外均在 iPhone 14（iOS 17.3.1）上测得。逐项的实验记录在 [`results/G0.md`](results/G0.md)。

| | |
| --- | --- |
| 启动到 Android 桌面 | 7.2 秒（五次的中位数）；iOS 已经不留着 App 的文件时 8.4 秒 |
| 同上，iPhone 17 Pro，装 24 个应用 | 6.8 秒；从旧版更新后的第一次约 17 秒 |
| 同上，iPad Air（M3），装 37 个应用 | 7.5 秒；从旧版更新后的第一次约 40 秒 |
| 内存占用 | 2.5 GB；iPhone 17 Pro 上装 24 个应用时 2.7 GB；iPad Air 上装 37 个应用时 3.3 GB |
| App 下载大小 | 1.42 GB（1.27，带了应用商店） |
| 手指持续拖动列表 | 每秒 58–60 帧；打开 120 Hz 后 111–120 帧（iPhone 17 Pro） |
| 播放 H.264、HEVC 视频（硬件解码） | 1080p 和 4K 都约每秒 29 帧 |
| 翻译的模块 | 约 1230 个，分在 12 个 framework 里 |
| 用 APK 装上的 106 个应用里能打开的 | 90 个 |

1.26 和 1.27 测出来和这些持平：iPhone 14 上 7.3 秒到桌面（1.26），iPad Air 上 7.6 秒（1.27）。1.28 在 iPad Air 上更快：6.5 秒（6504 毫秒，装 38 个应用）。

之后按 `tools/boot-check.sh` 测（第一次之后各次的中位数，每次发版要过的线在 [`results/boot-baseline.txt`](results/boot-baseline.txt)）：iPhone 14 上 7.5 秒（2.1），iPad Air 上 5.6 秒（2.0），iPhone 17 Pro 上 5.6 秒（2.4）。2.6 在 iPhone 14 上是 8.0 秒，在 10% 以内算持平；到桌面时内存 2.3 GB，轮流开七个应用时最多 3.0 GB。下载大小 1.46 GB（2.6）。

## 运行要求

- iOS 17 及以上，内存不少于 6 GB 的 iPhone 或 iPad。在 iPhone 14（iOS 17）、iPhone 17 Pro 和 iPad Air（M3）上测试；iPhone 15 Pro 测到 1.25。
- Android 需要约 2.3–3 GB 内存，超过 iPhone 11 给单个 App 的上限。
- 开机时间：iPhone 17 Pro 和 iPad Air（M3）上约 5.6 秒，iPhone 14 上 7.5–8 秒（2.x）；iPhone 15 Pro 上一次测是约 8 秒，在更早的版本上。
- [Releases](https://github.com/atomsprout/nestvane/releases) 里有一个不带签名的 IPA，需要用你自己的 Apple 开发者身份签名，
  做法和可用的侧载工具见 [docs/zh-CN/installing.md](docs/zh-CN/installing.md)。Nestvane 没有上架 App Store。
- **需要付费的 Apple Developer Program 会员（每年 99 美元）。** App 签名时必须带上两项能力：Extended Virtual Addressing
  和 Increased Memory Limit。前一项免费的 Apple ID 拿不到；没有它，Android 启动要五分钟以上，1.27 起 App 一打开就会提示。没有开发者账号的人运行 Nestvane 的办法不打算做了（2026 年 12 月决定）：不做免费 Apple ID 模式，不发 TrollStore 包，不支持 iOS 16。

## 构建

构建 Nestvane 需要一台装有 Xcode 和 XcodeGen 的 Mac、Android SDK 的构建工具，以及在 Linux 机器上用本项目的
补丁构建出来的 AOSP。[docs/zh-CN/building.md](docs/zh-CN/building.md) 逐步说明，并指出哪些步骤依赖本仓库之外
的东西。

```sh
tools/validate-host.sh        # 宿主机上的测试集：每次提交前运行
```

## 仓库结构

```
runtime/       内核层、解释器，以及进入翻译后代码的入口
ios/           iOS App：显示、触摸、音频、设置
experiments/   AOSP 补丁和静态改写器
tools/         构建客体镜像和翻译后的代码；验证
fixtures/      客体里的脚本、资源覆盖包和几个小测试应用
results/       实验记录：测了什么、在哪台设备上
docs/          文档，English 与简体中文
website/       网站和博客（Docusaurus，英文），文档内容取自 docs/
```

## 社区

- 网站：<https://atomsprout.com/nestvane/>
- Discord：<https://discord.gg/eGzEaP6TzR>
- Telegram：<https://t.me/atomsprout>
- 邮箱：<atomsprout@gmail.com>

哪些应用能用、哪些不能用，是你能给我们的最有用的反馈。

## 许可证

Nestvane 以 [Apache License 2.0](LICENSE) 发布，与 Android 开源项目本身使用的许可证相同。另见 [NOTICE](NOTICE)。

这份许可证覆盖的是本仓库里的内容。构建出来的 App 里包含的 Android 系统、gfxstream、ANGLE 和 SQLite 是各自独立的
作品，适用它们自己的许可证。

## 致谢

[两仪](https://twoyi.app/)和 [Kernarium](https://github.com/imxieyi/Kernarium) 走在前面；Nestvane 从它们那里得到了什么，
写在 [docs/zh-CN/comparison.md](docs/zh-CN/comparison.md) 里。

Nestvane 是一个人指挥编码智能体写出来的，用了 2026 年 11 月的五天：前两天用 Codex（GPT-6.2 Sol），停在靠解释器开机约十分钟；
之后两天用 Claude Fable 5.2，做到了现在的样子。

Nestvane 建立在 [Android 开源项目](https://source.android.com/)之上，图形使用
[gfxstream](https://android.googlesource.com/platform/hardware/google/gfxstream/) 和
[ANGLE](https://chromium.googlesource.com/angle/angle)，数据使用 SQLite。

Android 是 Google LLC 的商标。Nestvane 与 Google 没有隶属关系，也未获其认可。
