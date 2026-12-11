# 安装发布版

**目前 Nestvane 只有开发者能用。** 唯一的办法是用付费的 Apple Developer Program 会员（每年 99 美元）给 IPA 签名，再侧载安装。没有 App Store 版本，也没有 TestFlight 版本；没有开发者账号的普通用户现在还用不了。

每个 [Release](https://github.com/atomsprout/nestvane/releases) 里都有 `Nestvane-<版本>.ipa`。
这个 IPA 里没有签名，也没有描述文件，iOS 不会直接安装它。
你要先用自己的 Apple 开发者身份给它签名。本页说明做法，以及哪些试过、哪些没试过。

## 需要什么

- 一台 iOS 17 及以上、内存不少于 6 GB 的 iPhone 或 iPad。在 iPhone 14（6 GB，iOS 17.3）、iPhone 15 Pro 和 iPhone 17 Pro（8 GB 和 12 GB）上测试过。
  Android 的内存占用约 2.3–2.7 GB；iPhone 11 的单个 App 上限约 2.3 GB，放不下。
- 手机越新，Android 跑得越快：iPhone 17 Pro 上开机约 7 秒，iPhone 15 Pro 上约 8 秒，iPhone 14 上 9–13 秒。
- 约 6 GB 的可用存储。IPA 约 1.5 GB，装好的 App 约 4.2 GB。
- 一台装有 Xcode 的 Mac、一个 Apple 开发者签名身份，以及一份包含你的设备的描述文件，它的 App ID 要开启两项能力：
  **Extended Virtual Addressing** 和 **Increased Memory Limit**。没有前一项，App 的地址空间只有约 7 GiB，
  而不是约 53 GiB，不够用。

**需要付费的 Apple Developer Program 会员（每年 99 美元），免费的 Apple ID 不够用。** Extended Virtual Addressing 只提供给付费的开发者账号。没有它，Nestvane 预留不出翻译后的代码所需的地址空间，
只能退回逐条解释执行。我们试过：在 iPhone 15 Pro 上不带这两项能力签名，Android 五分钟后仍没有到桌面，而带上它们时约 10 秒。
用免费 Apple ID 签名的 App 还会在 7 天后失效。免费 Apple ID 模式、TrollStore 包和 iOS 16 都不打算做（2026 年 12 月决定）。

## 安装的几种方式

没有 App Store 版本。IPA 要靠侧载：用你自己的 Apple 开发者账号签名，再安装。

| 方式 | 运行在 | 我们知道的 |
| --- | --- | --- |
| 命令行里用 Xcode 的工具，[见下文](#签名与安装) | macOS | 本页就是这样测的。带两项能力的 App ID 要你自己创建。 |
| [Impactor](https://github.com/claration/Impactor) | macOS、Linux、Windows | 开源。它的页面说可以申请“提高内存上限”，没有提到扩展虚拟寻址。没有用 Nestvane 试过。 |
| [Sideloadly](https://sideloadly.io/) | macOS、Windows | 支持免费和付费账号签名。没有用 Nestvane 试过。 |
| [AltStore](https://altstore.io/) 和 [SideStore](https://sidestore.io/) | 在手机上，需用电脑完成初始设置 | 没有用 Nestvane 试过。 |

不管用哪一种，判断标准都一样：用付费账号并且 App ID 带上两项能力时，Android 大约 10–20 秒到桌面。如果启动画面停留好几分钟，
说明签名时没有带上 Extended Virtual Addressing。哪些工具对你有效，请告诉我们。

## 打开那两项能力

光交了开发者计划的钱还不够：这两项能力要在 App ID 上打开、写进描述文件，并带进签名，三处缺一处，App 能装上，但 Android 慢得几乎动不了。

1. 登录 [developer.apple.com](https://developer.apple.com/account)，进入 **Certificates, IDs & Profiles → Identifiers**，新建一个明确的 App ID（不要用通配的），或者打开给 Nestvane 用的那个。
2. 在 **Capabilities** 里勾上 **Extended Virtual Addressing** 和 **Increased Memory Limit**，保存。
3. 在 **Profiles** 里给这个 App ID 新建一个开发用描述文件，选上你的证书和设备，下载。第 2 步之前做的描述文件里没有这两项，要重新做。
4. 用这个描述文件按[下面](#签名与安装)的步骤签名，把它的 entitlements 传给 `codesign`。
5. 装之前先检查签名：

   ```sh
   codesign -d --entitlements - Payload/Nestvane.app
   ```

   里面要有 `com.apple.developer.kernel.extended-virtual-addressing` 和 `com.apple.developer.kernel.increased-memory-limit`，都是 `true`。

替你签名的工具（Sideloadly、AltStore、SideStore、Impactor）会自己建 App ID 和描述文件，即使是付费账号也可能不带这两项。用同样的办法检查它们签出来的结果；没有这两项就改成手动签名。装好以后，缺扩展地址时 App 一打开就会提示；More → Export Diagnostics 导出的诊断里也看得到：`iOS address range` 的上限带这项时约 67 GB，不带时约 16 GB。

## 签名与安装

```sh
unzip Nestvane-*.ipa
app=Payload/Nestvane.app

# 你的描述文件；如果它的包标识符不是 com.atomsprout.nestvane，也要改。
cp your.mobileprovision "$app/embedded.mobileprovision"
/usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier your.bundle.identifier" "$app/Info.plist"

# 描述文件里的授权；其中必须包含 ios/Native.entitlements 里的两个键。
security cms -D -i your.mobileprovision > profile.plist
/usr/libexec/PlistBuddy -x -c "Print :Entitlements" profile.plist > entitlements.plist

identity="Apple Development: …"   # 用 security find-identity -v -p codesigning 查看
for framework in "$app"/Frameworks/*.framework; do codesign -f -s "$identity" "$framework"; done
codesign -f -s "$identity" --entitlements entitlements.plist "$app"

xcrun devicectl device install app --device <设备名或标识符> "$app"
```

试过的：把 1.0 版的 IPA 解包，用本项目自己的开发签名身份、描述文件和包标识符按上面的方法签名，装到 iPhone 17 Pro 上，
Android 启动到了桌面（这次首次启动 15.5 秒）。改包标识符，以及替你签名并安装 IPA 的工具，都没有试过。

## 校验下载

每个 Release 都列出了 IPA 的 SHA-256，用 `shasum -a 256 Nestvane-*.ipa` 对比。

## 第一次启动

- 安装后的第一次启动在 iPhone 17 Pro 上约 17 秒，之后约 10 秒。
- Android 应用来自 APK 文件：在“文件”或分享菜单里用 Nestvane 打开 `.apk`，或在 App 的菜单里选 *Install APK…*。
  Android 启动后第一分钟内装的应用，图标约 11 秒后出现；之后装的立刻出现。
- Android 的共享存储是“文件”App 里的 *我的 iPhone → Nestvane → Android* 文件夹。
- 只有当某个 Android 应用去连你网络里的设备时，iOS 才会询问本地网络权限。
- 删除 App 会连同 Android 的数据一起删除。想留着就先备份（More → Back Up Android…）。
- 其他的用法，包括 root 和 KernelSU Manager，见[使用](using.md)。

## 里面有什么

App 里是用本仓库的补丁从 Android 开源项目构建并提前翻译的 Android 17 系统、Android System WebView（AOSP 预编译的 Chromium），以及 gfxstream 和 ANGLE。
它们的许可声明在 App 里的 `Licenses/` 目录中，也作为 `NOTICE-AOSP.txt`、`NOTICE-WEBVIEW.html` 和 `THIRD-PARTY-NOTICES.txt` 附在每个 Release 上。

这个 Android 系统里有少数组件（包括 iptables 和 libexif）使用 GNU 通用公共许可证（GPL）或 GNU 宽通用公共许可证（LGPL）。
它们的源码就是 Android 开源项目的 `android-17.0.0_r1` 标签加上本仓库的补丁。自每个版本发布之日起三年内，任何人来信索取，
AtomSprout 都会提供这份源码的副本，收费不超过传送的成本：请写信到 <atomsprout@gmail.com>。怎样自己构建这一切，见[构建](building.md)。
