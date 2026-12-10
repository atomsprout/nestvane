# 使用 Nestvane

这篇讲装好 Nestvane 之后怎么用（怎么装见[安装](installing.md)）：装应用、传文件、菜单、root 和 KernelSU Manager、备份，以及 Android 像是卡住时怎么办。哪些能用、哪些不能用，以及测过的数字，见[现状](status.md)。

## 屏幕和底栏

打开 Nestvane 就会启动 Android；装好后第一次启动比以后慢。Android 画面下面是 Nestvane 的底栏：

| 键 | 作用 |
| --- | --- |
| Back | Android 的返回。 |
| Home | Android 的主屏幕。长按出 **Clear Background Apps**，结束后台的应用、释放内存。 |
| Recent Apps | Android 的最近任务。 |
| More（…） | Nestvane 的菜单，下面说到的命令都在这里。 |

More 菜单里有 **Install APK…**、**Send Text Message…**、**Settings**、**Back Up Android…**、**Restore Android…**、**Submit a Bug…**、**Export Diagnostics…** 和 **Stop Android…**（停下以后是 Start Android）。

## 装应用

Android 应用是 APK 文件。下面任何一种都能装：

- **More → Install APK…**，再选文件。
- 在 iOS 的其他应用里（“文件”、Safari 的下载、隔空投送、聊天应用），分享这个 `.apk`，或者用“用其他应用打开”选 Nestvane。按内容认 APK，换了名字也能装。
- 在 Android 里用 Android 自己的“文件”打开 APK。

系统是 AOSP，没有 Google 的应用。F-Droid 在 Android 第一次启动后自动装上，是普通应用，可以卸载。要用依赖 Google Play 服务的应用，在 Nestvane 的设置里打开 *Google services*：会带上 microG（它们的开源替代）和 Aurora Store（从 Google Play 装应用）。打开前 Nestvane 会说明这会把什么发给 Google；建议用不常用的 Google 账号，或者在 Aurora 里匿名登录。关掉后，下次启动时两样连数据一起移除。

## iOS 和 Android 之间传文件

Android 的共享存储是 iOS“文件”App 里的一个文件夹：**我的 iPhone → Nestvane → Android**，里面就是 Android 的 `Download`、`Pictures`、`Movies` 等。从 iOS 放进去的文件几秒内在 Android 里出现；Android 应用存在这里的文件，iOS 也能打开。图片和视频在 Android 里用 Nestvane 带的小查看器打开。

## 相机

Android 有两个相机：iPhone 的后置和前置，照片最大 1920×1080，录像最大 1280×720（2.4 之前都是 640×480）。
相机应用能拍照、录带声音的视频，存在 `DCIM` 里，所以“文件” App 里也看得到。
应用第一次打开相机时，iOS 会问是否允许 Nestvane 使用相机。
iOS 设置 → 隐私与安全性 → 相机里 Nestvane 关着时，Android 的相机启动失败，到那里打开。
两种相机接口的应用都能用（Camera2，以及 1.14 起 Open Camera 用的旧接口 Camera API 1）。

## 设置

More → Settings 是 Nestvane 自己的设置：版本、共享文件在哪里、**120 Hz**（ProMotion 屏幕上才有，更流畅也更耗电，下次启动 Android 时生效）、**Allow root** 和请求过 root 的应用、**Check for updates**。

iPad 上还有 **Tablet layout**，从 2.4 起默认开着：Android 按平板的方式排版，带任务栏，Settings 和支持的应用分成两栏。关掉后 Android 按手机的方式排版，画面清晰、铺满屏幕。开关从下次启动 Android 起生效。

Android 自己的设置里 Wi-Fi 和蓝牙显示为关着，蓝牙打不开：Nestvane 里没有这些硬件。Android 照样能上网，走的是 iPhone 的 Wi-Fi 或蜂窝。

## JIT（可选，要调试器）

应用自带的原生代码（游戏、Flutter 和 React Native 应用、浏览器内核）平时比 Android 其他部分慢 70 到 90 倍，因为 iOS 不让应用自己生成代码；但 Nestvane 启动时带着调试器就可以。这时 Nestvane 在设备上翻译这些代码，跑出接近原生的速度。

2.5.1 起不用再开开关：从 StikDebug 打开 Nestvane 就用 JIT；照常打开就和以前一样解释执行，也不再多等。More → Settings → Speed 里有：

- **JIT (needs a debugger)**，默认开。从调试器打开、JIT 在用时显示 **Running**，否则显示 **Not opened from a debugger**。关掉后无论怎么打开都不用 JIT。
- **Open with StikDebug**：打开 StikDebug，它问一次（**Enable and Run Script**），然后带着调试器和通用脚本启动 Nestvane。先把 Nestvane 关掉。

iOS 26 及以后要准备的（在 iOS 27.2.1 的 iPhone 17 Pro、StikDebug 3.2.2 上走通）：

1. 装好 StikDebug，放好配对文件，连上 LocalDevVPN。
2. 在“设置 → 通用 → VPN 与设备管理”里信任一次 Nestvane 的开发者：没信任时，由别的 App 启动它会被拒绝（“Untrusted Developer”）。
3. StikDebug 报“Failed to create tunnel … Connection reset by peer”，是它的配对文件设备已经不认了。可以在 Mac 上、手机连着线时用 pymobiledevice3 的 `RemotePairingLockdownService` 重新生成，手机上不弹框；StikDebug 要的键是 `alt_irk`、`identifier`、`private_key`、`public_key`。

在那台 iPhone 17 Pro 上，从 StikDebug 打开时 Nestvane 记下“JIT: iOS 27, 64 MiB made executable by the debugger, which then detached”，6.5 秒到 Android 桌面；照常打开 6.6 秒。之后具体翻译了哪些应用代码，在这台手机上没有查（它的 Android 里没装这类应用）；翻译本身和 2.0 一样，在 iPad Air 上测过。

- 给翻译后的代码留 64 MB，算在占用的内存里。同时最多 6 个 Android 进程用它，前台的优先。
- 2.5.2 起也管应用自己目录里或 `/data/local/tmp` 里用 `execve` 启动的程序，比如 Termux 的程序。这一项发布前没有在带 JIT 的设备上跑过；如果从 shell 启动的程序只在用 JIT 时出问题，关掉 JIT，并告诉我们。
- 每个用它的进程要在地址空间里有自己的一份 Nestvane 代码表，约 10 GB 连续地址。内存不到 7 GB 的设备（比如 iPhone 14）开机后剩不下这么多，所以在上面 JIT 不开。
- iOS 17.0 到 17.3：从 Xcode 启动 Nestvane（或在它启动时用 lldb 附加），再断开。
- iOS 26 及以后用 Xcode 调试 Nestvane 本身时，Xcode 不回应 JIT 的请求，会停在那里：在 scheme 里设 `NESTVANE_JIT=0`。

如果某个应用只在用 JIT 时出问题，关掉它，并告诉我们是哪个应用。

## 在 Mac 上翻译应用的库（实验）

让应用自带的原生代码变快，JIT 是一条路。另一条是事先在 Mac 上把它翻译好（Android 自己的代码就是这么做的），再拷进 Nestvane。之后不需要调试器，iPhone 14 上也能用。

**这条路只适合自己给 Nestvane 签名的人，目前所有用户都是这样装的。** iOS 只加载和应用同一个开发团队签名的代码，所以翻译结果必须用**你自己**签 Nestvane 的那张证书来签。这一步别人代替不了，我们也不能分发别人应用的翻译，在设备上也做不了。如果以后 Nestvane 通过 TestFlight 或 App Store 分发，那一份就用不了这条路。

需要：装有 Xcode 的 Mac、本仓库的一份克隆、应用的 APK，以及在这台 Mac 钥匙串里的签名证书（`security find-identity -v -p codesigning` 能列出来）。如果 Nestvane 是签名服务替你签的，证书在对方手里，这条路用不了。

```sh
unzip -j app.apk 'lib/arm64-v8a/*.so' -d libs
tools/translate-extra.py out myapp libs/*.so --identity "Apple Development: ..." --device <设备 UDID>
```

第二条命令改写这些库，链接成 `out/myapp.dylib`，签名，并拷进设备上 Nestvane 的 `Library/Translations`。Nestvane 下次启动时开始用它。

- 在 iPad Air 上用微信读书试过：95 个库（57 MiB）48 秒翻译完，得到 149 MiB 的文件。
- 翻译是按库的内容找的。应用更新后库变了，旧翻译就不再被用上：用同一个名字再跑一遍命令。
- 只试过安装时由 Android 解压出来的库，没试过应用直接从 APK 里加载的库。应用的 Java 代码不在其内。
- 所有翻译加起来约有 255 MB 地址可用。第二个应用要用 `--first-base` 指定一个高于第一次运行所打印地址的起点。
- 改写器翻译不了的库照旧由解释器执行。

现在还没有把这些合成一条命令，也不会检查翻译是否过期；两样都在计划里。

## root

root 默认关。

1. More → Settings → 打开 **Allow root**。
2. 重新启动 Android：More → **Stop Android…**，再 Start Android（或者关掉 Nestvane 再打开）。这个开关在每次启动 Android 时读。
3. Android 应用运行 `su` 时，iOS 会问是否允许这个应用拿 root，回答会记住。

请求过的应用按名字列在 Settings 的 Allow root 下面，关掉某一个就是以后拒绝它。有 root 的应用能读写 Android 里所有应用的数据，只允许信得过的应用。

## KernelSU Manager

Nestvane 实现了 KernelSU 自己的接口，所以官方的 KernelSU Manager 能管理 root，和 iOS 弹窗一起用。不用刷机，也不用改内核：KernelSU 在内核里的那部分由 Nestvane 的内核层回答。

1. 按上面的方法打开 root。
2. 从 [KernelSU 在 GitHub 上的 Release](https://github.com/tiann/KernelSU/releases) 下载 Manager，文件名像 `KernelSU_v3.3.1_32680-release.apk`。只认 KernelSU 签名的 Manager，其他项目或分支编出来的不认。
3. 装上（上面任何一种方式）并打开。第一次打开要先准备它自己的工具，大约一分钟后才出首页；以后打开就正常了。
4. 首页显示 **Working（已工作）** 和版本号。它还会提示 GKI 模式只适合测试，那是对真手机内核说的，这里不用管。
5. **Superuser（超级用户）** 页列出应用。点开一个，打开 **Superuser** 开关就给它 root，关掉就收回。

回答是同一份：在 Manager 里允许的应用，Nestvane 设置里也显示允许；在 iOS 弹窗里允许过的应用，Manager 里也显示允许。拿到 root 的应用用 KernelSU 的方式（KernelSU 自己的工具就是这样）或者用 `su` 都行，按的是同一份回答。

不能用的：

- **模块。** 模块页是空的，装模块也没有实际作用：Android 启动时没有运行 KernelSU 的 `ksud`，也没有给模块文件用的 overlay 挂载。
- **在 Manager 里安装或修补内核、boot 镜像。** 这里没有内核镜像可改，也用不着。
- **开、关以外的 App Profile**（自定义用户、组或 SELinux 域）：Manager 显示默认配置，root 总是完整的 root。

## 备份和恢复 Android

备份是一个文件，里面有 Android 的应用、应用数据、设置和 root 的回答。共享文件夹不在里面，它本来就在“文件”App 里。iPhone 的备份（iCloud 或电脑）本来就包含 Android 的数据。Nestvane 的备份是为了回到某个时刻（比如用 root 折腾之前），或者只把 Android 挪到另一台设备。

**备份：** More → **Back Up Android…** → Back Up。写文件时 Android 停下，写好后你选放在哪里（我的 iPhone、iCloud 云盘或别的应用），然后 Android 再启动。文件名像 `Nestvane-Backup-2026-11-25-1030.aar`。要留出差不多和 Android 数据一样大的空闲空间，菜单里会写有多大。

**恢复：** More → **Restore Android…** → Choose Backup…，选文件。Android 停下，应用和数据换成备份里的，然后从备份启动。原来的数据一直留着，直到 Android 从备份启动到桌面；在那之前就停了的话，会把原来的放回去。各个应用的 root 回答随备份马上回来；root 开没开也会回来，Android 从备份启动时就生效。

哪个版本的 Nestvane 做的备份，就用同一个或更新的版本恢复。

## Android 像是卡住了

- 先等一会儿：应用自带的原生库是解释执行的，可能很慢；大应用第一次启动也要些时间。
- **More → Export Diagnostics…** 写出一个文本文件，有每个 Android 线程在等什么、内存和 Android 最近的日志，然后打开分享菜单，可以附到问题报告里。里面可能有你的应用和账号的名字，分享前先看一遍。
- **More → Submit a Bug…** 在 GitHub 上开一个新问题，版本信息已经填好。
- **More → Stop Android…** 再 Start Android，重新启动 Android，不会丢东西。

怎样反馈、发到哪里，见[反馈问题](reporting.md)。

## 短信

这里的 Android 没有电话号码，也没有基带。**More → Send Text Message…** 填一个发信人和内容，交给 Android 当作收到的短信：短信应用里能看到，等短信验证码的应用也能收到。不会发给任何人。
