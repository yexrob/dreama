# Dreama

**在 VR 头显里把任何 2D 视频实时变成立体 3D 的影院播放器。**

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
![Platform](https://img.shields.io/badge/platform-PICO%204%20%7C%20OpenXR-6f42c1)
![Status](https://img.shields.io/badge/status-alpha-orange)

[English](README.en.md) · [技术说明](docs/technical-notes.md) · [更新日志](CHANGELOG.md) · [参与贡献](CONTRIBUTING.md)

Dreama 运行在 VR 头显上（目前主要是 PICO 4）。本机视频、NAS、网盘、媒体服务器、电脑串流、手机和 iPad 投屏，进来的画面都在头显本地用单目深度模型实时转成双眼立体画面。屏幕悬浮在透视的房间或虚拟影院里，可以随手拖动、拉近拉远，弹幕和字幕也在三维空间里。

> 项目处于 **alpha** 阶段：功能在快速迭代，很多新功能还没在头显上逐一验证（见 [CHANGELOG](CHANGELOG.md)）。欢迎试用和反馈。

## 目录

- [功能](#功能)
- [支持的设备](#支持的设备)
- [快速开始](#快速开始)
- [从源码构建](#从源码构建)
- [项目结构](#项目结构)
- [工作原理](#工作原理)
- [路线图](#路线图)
- [参与贡献](#参与贡献)
- [安全问题](#安全问题)
- [许可证](#许可证)
- [致谢](#致谢)
- [免责声明](#免责声明)

## 功能

**2D → 3D**
- 头显本地实时推理 [ZipDepth](https://github.com/fabiotosi92/ZipDepth) 深度，逐帧对齐，口型同步；不需要电脑，不上传画面。
- 深度后处理全部在 GPU 上：黑边裁切、压缩曲线、台标保护、主体锚定的自动会聚、三次插值扭曲。
- 片源本身是左右 / 上下 3D 时直接按原生立体播放，放在屏幕上。
- **VR180 / VR360 全景片**（等距柱状投影，单眼 / 左右 / 上下）不放在屏幕上，而是铺满四周、身临其境；按封装里的全景信息、文件名或插件 / 媒体库标记自动识别，也可以在调色板里手动选。鱼眼 VR180 暂不支持。

**播放源**
- 本机视频（MediaStore）、**SMB 共享**（Windows / Samba / NAS，SMB2/3）、**WebDAV**、**Jellyfin / Emby**。
- **DLNA 投屏**：手机上的 B 站、爱奇艺等 App 点「投屏」即可。
- **AirPlay 屏幕镜像**：iPad / iPhone 控制中心选 Dreama。
- **电脑串流**：基于 Moonlight，配套 Mac 伴侣应用 *Dreama Host*（`host/`，内置串流引擎、系统声音、免 PIN 配对）。
- **Dreama Host 串流预览版**（`host/mac/`）：Dreama 自己的 Mac 串流主机，不需要 Sunshine / Moonlight；在头显上验证通过后会并入伴侣应用 Dreama Host，替换它内置的串流引擎，到时只剩一个 Mac 应用。Mac 截屏编码的同时在神经网络引擎上用 Depth Anything V2 Small 逐帧算深度，随画面一起发给头显，头显不用再自己推理；PIN 配对、全程加密，鼠标键盘回传到 Mac。
- **插件**：QuickJS 沙箱运行的第三方播放源插件（示例和开发工具在 `plugins/`、`tools/plugin-kit/`，文档见 [docs/plugin-dev.md](docs/plugin-dev.md)）。独立仓库的插件：[哔哩哔哩](https://github.com/yexrob/dreama-plugin-bilibili)。

**影院体验**
- 播放墙首页、媒体库、继续观看、聚合搜索。
- 播放源可以隐藏，或设为需要隐私密码（4–6 位数字，离开应用、摘下头显或 10 分钟无操作后自动锁定）。
- 手持调色板：左手柄上的小画板，调 3D 强度、屏幕、弹幕、字幕音轨、清晰度。
- 屏幕随手拖动，始终正对观众；距离 0.5–40 米，大小可调，一键「巨幕」放到 30 米外；透视房间或虚拟影院。
- 立体弹幕：屏幕上方 / 下方 / 环绕 / 跨屏 / 屏内；环绕弹幕在观众看的方向保持水平；弹幕经过字幕时自动淡出。
- VR 内字幕：内嵌 SRT / ASS / PGS / VobSub 等，外挂 SRT / ASS / VTT。

**格式**
- 封装：MP4 / MKV / WebM / TS / M2TS（含蓝光流）/ AVI / FLV / MPG 等。
- 视频：头显硬件解码（H.264、HEVC、VP9、AV1 等，取决于头显）。
- 音频：硬件解码，加上内置 FFmpeg 软件解码 TrueHD、DTS / DTS-HD MA、E-AC-3、AC-3、FLAC、Opus 等，多声道下混成立体声。
- 不能播放的格式（RMVB、WMV、VC-1、蓝光 LPCM 等）在列表里直接标出，不会打开后才报错。

完整的能力和限制见 [技术说明](docs/technical-notes.md)。

## 支持的设备

| 头显 | 状态 |
|---|---|
| PICO 4 | 主力开发和测试设备 |
| 其他 PICO（Neo 3、4 Ultra 等） | 未测，应可运行 |
| Quest 2 / Pro / 3 / 3S | 未测，代码按平台抽象，欢迎反馈 |
| 其他 OpenXR Android 头显 | 未测 |

需要 Android 6.0（API 23）以上。伴侣应用 *Dreama Host*（`host/`）需要 macOS 14 以上；*Dreama Host 串流预览版*（`host/mac/`）需要 macOS 13 以上，推荐 Apple 芯片（深度模型跑在神经网络引擎上）。

## 快速开始

目前还没有发布预编译安装包，需要[从源码构建](#从源码构建)后用 adb 安装：

1. 头显打开开发者模式和 USB 调试（PICO：设置 → 通用 → 关于本机，连点「软件版本」）。
2. 构建并安装 APK（见下一节）。
3. 在头显的应用库里打开 **Dreama**，首次打开允许存储权限，本机视频就会出现在首页。
4. 在「设置 → 播放源与插件」里添加 SMB、WebDAV、Jellyfin 等播放源；或者在手机 App 里点「投屏」、在 iPad 上用「屏幕镜像」投到 Dreama。

播放时：扳机键暂停 / 继续，摇杆每推一下跳 10 秒；举起左手柄看调色板；指着画面按住扳机推摇杆调整屏幕距离和大小。

## 从源码构建

### 头显应用（`player/`）

需要 JDK 17、Android SDK 和 NDK（版本见 `player/app/build.gradle`）。

```bash
cd player
export JAVA_HOME=$(brew --prefix openjdk@17)/libexec/openjdk.jdk/Contents/Home   # 或你自己的 JDK 17
export ANDROID_HOME=$HOME/Library/Android/sdk
./gradlew assembleNonRootDebug
adb install -r -g app/build/outputs/apk/nonRoot/debug/app-nonRoot-debug.apk
```

- **TMDB 资料刮削（可选）**：在 `player/local.properties` 里写 `TMDB_READ_TOKEN=...` 或 `TMDB_API_KEY=...`（这个文件不进版本库）；不填就不内置密钥，用户可以在应用里填自己的。详见[技术说明](docs/technical-notes.md#tmdb-密钥注入与署名)。
- **FFmpeg**：音频解码用的 FFmpeg 静态库已预编译在 `player/app/src/main/jni/ffmpeg-audio/`；要自己重新编译，运行同目录的 `build-ffmpeg.sh`（会校验源码包的 SHA-256）。
- **测试**：

  ```bash
  ./gradlew :app:testNonRootDebugUnitTest      # JVM 单元测试
  make -C app/src/test/cpp clean test          # 渲染器的原生单元测试
  ```

### Mac 伴侣应用（`host/`）

```bash
host/scripts/build.sh --arch arm64 --config Release
# 产出：host/build/Dreama Host.app
```

详见 [host/README.md](host/README.md)。

### Dreama Host 串流预览版（`host/mac/`）

```bash
cd host/mac
scripts/fetch-model.sh        # 下载并转换 Depth Anything V2 Small（只支持 Small，Apache-2.0）
swift build -c release
scripts/build-app.sh          # 产出：host/mac/build/Dreama Host Streaming Preview.app
swift test                    # 单元测试和回环端到端测试
```

首次运行要允许屏幕录制、辅助功能（鼠标键盘回传）和本地网络。头显第一次连接时输入 Mac 上显示的 6 位 PIN。详见 [host/mac/README.md](host/mac/README.md)，协议见 [docs/specs/dreama-host-protocol.md](docs/specs/dreama-host-protocol.md)。

### 桌面原型（`proto/`）

用 Python 把视频离线转成左右 3D，用来验证算法和调参数，见[技术说明 · 原型用法](docs/technical-notes.md#原型用法)。

## 项目结构

```
player/        头显应用（Android / OpenXR，Kotlin + Java + C）
  app/src/main/java/com/limelight/local/   播放墙、播放源、播放器、弹幕、字幕、DLNA、AirPlay、SMB…
  app/src/main/jni/xr-renderer/            OpenXR 渲染器：深度扭曲、屏幕、弹幕、字幕、房间
host/          Mac 伴侣应用 Dreama Host（Swift / SwiftUI）
  mac/                                     Dreama Host 串流预览版，不依赖 Sunshine（截屏、编码、深度模型、加密传输），以后并入上面的 Dreama Host
plugins/       播放源插件：参考实现、Jellyfin
tools/         插件开发工具 plugin-kit
proto/         桌面原型（Python）
docs/          产品方案、各模块规格（docs/specs/）、插件开发文档、技术说明
design-opus/   头显界面设计稿
scripts/       辅助脚本（测试样片生成、Google Drive WebDAV 等）
```

## 工作原理

```
解码帧 → 缩小 → ZipDepth 深度推理（256 短边）→ 归一化 + 时间平滑
      → 颜色引导的联合双边上采样 + 边缘吸附
      → 每只眼反解偏移（遮挡时近者优先）
      → 按偏移采样全分辨率画面 → OpenXR 双眼合成
```

PICO 4（骁龙 XR2 Gen 1）上深度推理默认跑在 CPU（XNNPACK FP16），把 GPU 留给扭曲和合成，每秒约 20 张深度图，画面 72 / 90 Hz。渲染器源自 [MoonlightXR](https://github.com/Gilleece/moonlight-android-xr)。连 Dreama Host 串流预览版时深度改由 Mac 算好随画面发来（Depth Anything V2 Small，约 23 ms 一张），头显跳过本地推理，默认每帧画面等到它自己的深度再一起显示（多约 40 ms 延迟，可在设置里改成低延迟）；Mac 的深度断了就自动切回本机模型。细节和实测数据见[技术说明](docs/technical-notes.md)。

## 路线图

- [x] 本机 / WebDAV / SMB / Jellyfin / Emby 播放源，播放墙与媒体库
- [x] DLNA 投屏、AirPlay 屏幕镜像
- [x] 电脑串流与 Mac 伴侣应用
- [x] 插件运行时、立体弹幕、VR 字幕、手持调色板
- [x] 软件音频解码与蓝光流
- [ ] 仿 Infuse 的合并片库与 TMDB 刮削（开发中）
- [ ] 新手引导、头显内登录、官方插件仓库
- [ ] 预编译发布包与自动构建
- [ ] 外挂 PGS / VobSub 字幕、虚拟环绕声
- [ ] Quest 等更多头显的适配与验证
- [ ] 安卓手机镜像发送端、原生 3D / 空间视频、离线高质量转换

完整规划见 [docs/product-plan.md](docs/product-plan.md)。

## 参与贡献

欢迎提 Issue 和 Pull Request：Bug 反馈、头显适配结果（尤其是 PICO 4 以外的设备）、播放源插件、翻译、文档都很需要。开始之前请读 [CONTRIBUTING.md](CONTRIBUTING.md) 和 [行为准则](CODE_OF_CONDUCT.md)。

## 安全问题

请不要在公开 Issue 里报告安全漏洞，做法见 [SECURITY.md](SECURITY.md)。

## 许可证

Dreama 以 [GNU General Public License v3.0](LICENSE) 发布。

项目包含和依赖的第三方代码各自保留原许可（GPLv3、LGPL-2.1+、Apache-2.0、MIT 等，均与 GPLv3 兼容），完整清单见[技术说明 · 引入的第三方代码](docs/technical-notes.md#引入的第三方代码)和 [host 的第三方声明](host/Sources/Depth3DHost/Resources/THIRD_PARTY_NOTICES.md)。Dreama Host 串流预览版的深度模型权重不随仓库分发，由用户运行脚本下载，许可和声明见 [host/mac/scripts/model-license/](host/mac/scripts/model-license/)。

## 致谢

- [MoonlightXR](https://github.com/Gilleece/moonlight-android-xr)（GPLv3）：OpenXR 渲染器和深度扭曲方案的起点，Dreama 由它派生。
- [Moonlight](https://github.com/moonlight-stream/moonlight-android)（GPLv3）：串流客户端。
- [ZipDepth](https://github.com/fabiotosi92/ZipDepth)（MIT）：单目深度模型；[MiDaS](https://github.com/isl-org/MiDaS)（MIT）：备用深度模型。
- [Sunshine](https://github.com/SunshineStream/Sunshine)（GPLv3）：Mac 端串流引擎。
- [Depth Anything V2](https://github.com/DepthAnything/Depth-Anything-V2)（Small 模型，Apache-2.0）：Dreama Host 串流预览版在 Mac 上用的深度模型。
- [UxPlay](https://github.com/FDH2/UxPlay)（GPLv3）：AirPlay 接收；接入方式参考 [android-airplay-server](https://github.com/jqssun/android-airplay-server)。
- [Media3 / ExoPlayer](https://github.com/androidx/media)、[FFmpeg](https://ffmpeg.org/)、[smbj](https://github.com/hierynomus/smbj)、[QuickJS](https://bellard.org/quickjs/) 等开源项目。
- 灵感来自 B 站 UP 主 Ao_Lei 的 VR 实时 3D 视频。
- 感谢 [LINUX DO](https://linux.do/) 社区的交流与支持。

## 免责声明

- 影片资料和图片来自 [TMDB](https://www.themoviedb.org/)。本产品使用 TMDB API，但未获 TMDB 认可或认证（This product uses the TMDB API but is not endorsed or certified by TMDB）。
- Dreama 是独立的开源项目，与 PICO、Meta、Apple、Google 等公司没有关联。AirPlay、DLNA 等名称归各自所有者所有。
- Dreama 只是播放器，不提供任何影视内容。请只播放你有权观看的内容。
