# Dreama Host 串流预览版（Mac）

> **预览版**：这个应用对外叫「Dreama Host 串流预览版」（英文 Dreama Host Streaming Preview），用来在头显上验证这条串流链路。验证通过后，它会并入 Mac 伴侣应用 Dreama Host（`host/`），替换掉那里内置的第三方串流引擎，保留伴侣应用的引导、开机启动、WebDAV 共享和配对流程；到时只剩一个 Mac 应用。在那之前两个应用可以同时装：bundle id（`dev.dreama.host`）、数据目录（`~/Library/Application Support/Dreama Host/`、`~/Library/Logs/Dreama Host/`）和协议名都已经用 Dreama Host 的名字，以后合并时不用迁移。

Dreama Host 串流预览版是独立的 Mac 串流服务器：用 ScreenCaptureKit 采集屏幕和系统声音，用 VideoToolbox 编码 HEVC（不支持时用 H.264），用 Depth Anything V2 Small 在神经网络引擎上算深度，再按 [Dreama Host 协议](../../docs/specs/dreama-host-protocol.md) 发给头显；头显的鼠标、键盘输入注入回 Mac。它不依赖 Sunshine 或 Moonlight，只用系统框架和系统自带的 zlib。

它是菜单栏应用：没有 Dock 图标，菜单第一行是名字和版本（「Dreama Host 串流预览版 · 版本 …」），下面是状态、「配对新头显…」、已配对设备、串流的屏幕、权限和深度模型。访达、登录项和隐私设置里显示的名字也是「Dreama Host 串流预览版」，`.app` 文件名是 `Dreama Host Streaming Preview.app`。

## 目录

| 位置 | 内容 |
| --- | --- |
| `Sources/DreamaHostCore` | 采集、视频/声音编码、深度、对齐、输入注入、状态（不含网络） |
| `Sources/DreamaHostServer` | 把 `DreamaHostCore` 接到网络服务器 `DreamaNet` |
| `Sources/DreamaHost` | 菜单栏应用 |
| `Sources/DreamaHostBench` | `dreama-host-bench`：性能测量，以及无界面的 `serve`（只用于测试） |
| `Sources/DreamaFakeClient` | `dreama-fake-client`：模拟头显，解码并统计延迟、帧率、丢包恢复 |
| `Packages/DreamaProtocol` | 协议编解码（`DreamaProtocol`）和 TLS/UDP 服务器、参考客户端（`DreamaNet`） |
| `scripts/` | 下载并转换深度模型、打包 `.app` |

## 要求

- macOS 13 或更新（在 macOS 26 上开发和测试），推荐 Apple 芯片：深度模型跑在神经网络引擎上。
- Xcode 26 或对应的命令行工具（Swift 6.2 或更新）。
- 硬件 HEVC 或 H.264 编码器（Apple 芯片都有）。菜单栏应用只用硬件编码器；没有时拒绝开始串流。
- 头显和 Mac 在同一局域网。默认控制端口 TCP 48100，媒体走 UDP。

## 深度模型

只支持 **Depth Anything V2 Small**（Apache-2.0）。Base 和 Large 是 CC-BY-NC-4.0（禁止商用），任何情况下都不要下载或使用；脚本也会拒绝。

```sh
cd host/mac
scripts/fetch-model.sh
```

脚本从 Hugging Face 下载固定版本的权重，逐个文件校验 SHA-256，然后在 `host/mac/.model-venv`（有 `uv` 用 `uv`，否则用 `python3.12`）里转换成 Core ML，输出到
`~/Library/Application Support/Dreama Host/Models/DepthAnythingV2Small-518x294.mlpackage`，并把 `LICENSE` 和 `NOTICE-Depth-Anything-V2-Small.txt` 放在旁边。首次加载时会编译模型并缓存，之后启动很快。

没有模型时照样能串流，只是没有深度：`STATUS` 里的“深度模型可用”为 0，菜单里显示“深度模型未安装”。

模型、虚拟环境都不进仓库（见 `.gitignore`）。

## 构建和运行

```sh
cd host/mac
swift build -c release                 # 全部产物
scripts/build-app.sh                   # 打包 build/Dreama Host Streaming Preview.app（LSUIElement，ad hoc 签名）
open "build/Dreama Host Streaming Preview.app"
```

`build-app.sh --sign "<证书名>"` 可以用自己的开发者证书签名。注意：权限跟着签名走，ad hoc 签名的应用每次重新打包都算新应用，需要重新授权。想固定签名，就把证书名或 SHA-1（`security find-identity -v -p codesigning` 可以查到）写进 `host/mac/.signing-identity`，这个文件不会提交到仓库；也可以设置环境变量 `DREAMA_HOST_SIGN_IDENTITY`。之后每次打包都用这个证书签名，授权一次就一直有效。

命令行选项（调试用）：

```sh
.build/release/DreamaHost --log-stderr               # 菜单栏应用，日志同时打到终端
.build/release/DreamaHost --headless                 # 无界面（launchd 用）；不能配对，见下文
.build/release/DreamaHost --synthetic --fake-model   # 合成画面 + 假深度，不需要权限和模型
```

日志在 `~/Library/Logs/Dreama Host/`（菜单“打开日志”）。日志里不会出现密钥、PIN、按键内容；证书只记 SHA-256 的前 16 个十六进制字符。

## 权限

| 权限 | 用途 | 没有时 |
| --- | --- | --- |
| 屏幕录制 | 采集屏幕和系统声音 | 拒绝开始串流（`STATUS` bit0 = 0） |
| 辅助功能 | 把头显的鼠标、键盘注入 Mac | 照常串流，输入被丢弃（`STATUS` bit1 = 0） |
| 本地网络 | 被头显发现并连接 | 头显找不到 Mac |

应用只在第一次启动或你点菜单里的“屏幕录制：未允许…”时才请求屏幕录制权限；辅助功能需要在“系统设置 › 隐私与安全性 › 辅助功能”里打开，菜单里的对应项会直接跳过去。授权后菜单会自动更新（不用重启应用）。

串流停止、头显断开或暂停时，所有按住的键和鼠标键都会被抬起。

## 多屏虚拟显示器（v1.1 / v1.2）

头显在调色板「屏幕 › 多屏」中请求额外屏幕时，Mac 会通过运行期动态检查的 CoreGraphics `CGVirtualDisplay` 接口按需创建虚拟显示器（命名为「Dreama 屏幕 2」「Dreama 屏幕 3」…），并在系统显示器排列里沿主屏右侧、左侧交替排布，窗口和鼠标指针可直接跨屏拖移。

- **方向同步排列（v1.2 `screenArrange`）**：当头显与 Mac 同时协商 `screenArrange` 能力位时，用户在 VR 中将副屏拖到主屏左侧、上方或下方任意方向后，头显会发送 `SCREEN_ARRANGE`（每块副屏相对主屏的方位角与仰角），Mac 做 **300 ms 防抖**后经 `CGConfigureDisplayOrigin` 按方向分行分列、紧贴边缘重新排列虚拟显示器（绝不与任何物理显示器重叠），让鼠标滑出屏幕边缘时自然进入 VR 中对应方向的屏幕；在头显点击「重新排列」发送空列表时恢复默认排列。若任一端未声明 `screenArrange`，双方严格保持 v1.1 行为。

- **分辨率与帧率**：默认 2560×1440 HiDPI（提供 `2560×1440 @ 1x` 与 `1280×720 @ 2x`），可选普通模式 `1920×1080 @ 1x`；副屏默认 30 fps（头显可切 60 fps），仅 2D HEVC、不算深度；画面静止时不发帧并每 2 秒经私有副本/缓存 IDR 发一次关键帧心跳（不钉住 ScreenCaptureKit 缓冲）。
- **数量上限与容错**：不设硬编码 3 屏上限，按 `maxExtraScreensLimit` 钳位并逐个创建，遇到显示器、采集或硬件编码器上限即停止并向头显汇报实际创建数；单块副屏在 Mac 或头显任一侧失效时双向经 `SCREEN_STATUS` 同步释放，不影响主屏和其他副屏。
- **码率分配**：总屏数 ≤ 3 时主屏保留 60% 码率，> 3 屏时主屏至少保留 40%，其余码率由存活副屏均分；低码率时按比例缩放下限，确保总和永不超过目标码率，并随带宽自适应和副屏增减动态重算。
- **生命周期与开关**：系统排列自动避开所有物理显示器的外接边界；断线后保留虚拟屏 10 秒宽限期，短时重连或增减屏数直接复用既有虚拟屏并仅差量增删（窗口留在原屏），应用退出、停止服务或中途关闭「允许头显创建虚拟屏幕」时立即销毁（并向头显发送 `SCREEN_STATUS`），同时落盘恢复标记防止异常崩溃残留幽灵屏。
- **本机无副作用测试**：使用 `--capture synthetic` 时自动切换为内存 `SyntheticVirtualDisplayBackend`，绝不在当前 Mac 上创建真实虚拟屏：

```sh
B="$(swift build -c release --show-bin-path)"
"$B/dreama-host-bench" serve --capture synthetic --fake-model 5 --port 48119 --state-dir /tmp/dreama-ms-state \
    --pin-file /tmp/dreama-ms-pin --no-mdns --duration 30 &
"$B/dreama-fake-client" --host 127.0.0.1 --port 48119 --pin-file /tmp/dreama-ms-pin \
    --duration 10 --extra-screens 2 --extra-fps 30
```

## 配对

1. 在 Mac 的菜单里选「配对新头显…」。Mac 打开配对 120 s，屏幕上显示「正在等待头显配对（还剩 1:42）」，可以随时点「停止配对」。没有打开配对时，头显的配对请求一律被拒绝（协议里的结果 5），Mac 上什么也不弹。
2. 在头显上选择这台 Mac 并选择配对。Mac 屏幕上弹出“<设备名> 请求配对”，中间是大号的 6 位 PIN。
3. 在头显上输入这个 PIN。不是你发起的请求就点“拒绝”。
4. 配对成功后配对随即关闭，头显出现在菜单“已配对设备”里，以后直接连接，不再要 PIN；在那里可以“移除”。按协议，移除之后头显不会自动重新配对，而是提示「需要重新配对」，要再次从第 1 步开始。

PIN 只显示在这个窗口里，不写日志、不存文件。因此 `--headless` 模式下无法配对：先用菜单栏应用配好，再切换到无界面运行。

身份证书和已配对设备列表保存在 `~/Library/Application Support/Dreama Host/`，只有当前用户可读。

## 测试与测量

```sh
cd host/mac
swift test                                   # 单元测试 + 本机回环端到端测试
swift test --build-system swiftbuild         # CI 用的构建系统
(cd Packages/DreamaProtocol && swift test --build-system swiftbuild)
```

端到端测试（`LoopbackE2ETests`）在同一进程里起服务器、合成画面、VideoToolbox 编码、假深度模型，用参考客户端在 127.0.0.1 上配对、串流、解码，检查每一帧深度都对得上一帧带 `hasDepth` 的已解码视频，声音和输入都到达。没有 VideoToolbox 编码器时自动跳过。它不请求任何权限。

用真实画面测量（需要终端已有屏幕录制权限；没有时自动换成合成画面，不会请求权限）：

```sh
B=.build/release
$B/dreama-host-bench serve --port 48117 --state-dir /tmp/dreama-bench-state \
    --pin-file /tmp/dreama-bench-pin --no-mdns --duration 60 &
$B/dreama-fake-client --host 127.0.0.1 --port 48117 --pin-file /tmp/dreama-bench-pin \
    --duration 30 --width 1920 --height 1080 --fps 60 --depth on [--aligned] --json out.json
```

`--pin-file` 只给自动化测试用：配对期间把 PIN 写进一个权限 0600 的文件，配对结束就删除。菜单栏应用没有这个功能。`serve` 在整个运行期间保持配对打开（没有 120 s 期限，配对成功也不关闭），相当于一直开着「配对新头显…」，测试客户端可以一个接一个地配对。`serve --loss PCT` 在下行随机丢包，`dreama-fake-client --loss PCT` 在上行丢包。

`dreama-host-bench` 还有 `pipeline`（不经网络，只测采集→编码→深度）、`model`（模型推理）、`scaler`（缩放）子命令，`--help` 查看。

### 实测（本机回环）

2026-11-30，Apple 芯片 Mac，release 构建，ScreenCaptureKit 采集 4K 主屏（普通桌面，画面变化不大），`dreama-host-bench serve` ↔ `dreama-fake-client`，127.0.0.1，每项测 30 s（前 2 s 预热不计）。测量时机器上还有别的重负载（load average 20–135），数字偏保守。时延是中位数 / p95，单位毫秒。

| 配置 | 视频帧率 | 视频 `hostDelayUs` | 采集→头显解码完 | 深度帧率 | 深度 采集→收齐 | 推理 | NACK / 重传分片 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1080p60 默认 | 57.2 | 9.8 / 13.1 | 11.8 / 17.7 | 38.2 | 44.8 / 53.3 | 23.3 | 0 / 0 |
| 1080p60 对齐 | 57.2 | 24.4 / 44.3 | 32.0 / 51.4 | 22.6 | 37.9 / 51.9 | 28.5 | 52 / 0 |
| 1440p60 默认 | 56.9 | 14.5 / 31.1 | 17.9 / 39.4 | 32.8 | 53.9 / 82.6 | 24.5 | 40 / 0 |
| 1440p60 对齐 | 57.4 | 24.7 / 46.8 | 31.2 / 52.8 | 22.0 | 38.3 / 54.8 | 28.5 | 19 / 0 |
| 1080p60 默认，下行丢包 2 % | 56.9 | 10.7 / 18.4 | 14.2 / 26.4 | 33.4 | 52.4 / 77.7 | 24.4 | 683 / 218 |

- 深度 512 × 288，DEFLATE；码率约 7–10 Mbit/s，桌面画面下比视频（3–5 Mbit/s）还高。
- 对齐模式下深度和它那一帧视频几乎同时到（每帧深度都对得上带 `hasDepth` 的视频），代价是视频多约 15 ms；为了不超过等待上限，对齐模式下推理空闲时才开始下一帧深度，所以深度帧率较低。
- 2 % 丢包时所有丢失的分片都靠重传补回，没有放弃的帧，只请求过 1 次关键帧。
- 原始数据：`dreama-fake-client --json` 的输出。

## 故障排查

- **菜单显示“服务未能启动（端口可能被占用）”**：别的程序占了 48100。用 `lsof -nP -iTCP:48100 -sTCP:LISTEN` 查看。
- **头显找不到 Mac**：确认同一网段、路由器没有隔离客户端，以及“系统设置 › 隐私与安全性 › 本地网络”里允许了 Dreama Host 串流预览版。
- **黑屏或拒绝串流**：屏幕录制未允许，或者重新打包后签名变了。到“系统设置 › 隐私与安全性 › 屏幕与系统录音”里删掉旧条目再重新允许。
- **鼠标键盘没反应**：辅助功能未允许（同上，重新打包后要重新允许）。
- **没有深度**：菜单看“深度模型”一项；没装就运行 `scripts/fetch-model.sh`，加载失败看日志。深度被头显暂停时显示“已暂停”。
- **画面卡顿、码率掉得很低**：网络拥塞时 Mac 会先降码率、再跳过编码，不会排队；看日志里 `media` 一类的丢包和重传统计，换 5 GHz Wi-Fi 或有线。
- **画面不动、帧率很低**：屏幕没有变化时 ScreenCaptureKit 不出新帧，这是正常的（`STATUS` bit4）。

## 许可

- Dreama Host 串流预览版的代码：与本仓库相同。
- Depth Anything V2 Small：Apache-2.0（© Depth Anything 作者）。`fetch-model.sh` 把许可证和 NOTICE 和模型放在一起；分发模型时必须一并附上。Base / Large 为 CC-BY-NC-4.0，不使用。
- Opus、AAC 编码由 macOS 的 AudioToolbox 提供；DEFLATE 用系统 zlib；不打包第三方库。
