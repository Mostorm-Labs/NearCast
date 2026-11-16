# NearHub Cast

开发或修改代码前先阅读 [NearCast / Axent / cpp-runtime 分层边界](docs/architecture/LAYER_BOUNDARIES.md)。

NearHub Cast 是一个 Windows 原生投屏接收端工程。当前主线目标是把 HID/AXTP、AirPlay 和旧 UVC/UAC 诊断路径逐步收敛到同一个进程、同一套诊断、同一套控制面和同一套发布包。

项目仍处在快速演进阶段。现在最重要的产品路径是 HID/AXTP；AirPlay 已通过 UxPlay/GStreamer opt-in 集成进入同一个可执行文件；UVC/UAC 保留为 legacy 诊断路径。

## 当前接收路径

| 路径 | 当前定位 | 媒体实现 | 默认启动 |
| --- | --- | --- | --- |
| HID/AXTP | 当前主产品路径 | Axent media contracts/adapters + `MediaCore`；默认 Media Foundation/D3D11/WASAPI，可 opt-in 使用统一 GStreamer D3D11 A/V pipeline | 是 |
| AirPlay/UxPlay | opt-in / release 集成路径 | embedded UxPlay + GStreamer native window renderer | 构建和运行时依赖齐全时是 |
| UVC/UAC | legacy 诊断路径 | Media Foundation Source Reader / Capture Engine + WASAPI | 否，需 `--source uvc` |

不传 `--source` 时，NearHub Cast 会启动当前构建中可用的生产 receiver：HID 加上已编译并可用的 AirPlay。UVC 不会作为默认入口自动启动。

NearCast 把 HID/AXTP 的连接管理交给 `third_party/axent`。Axent 负责提供
`axtp-cpp-runtime` 以及 HID/WebSocket concrete transport target，NearCast 只消费
`axent::libaxent` 和 Axent 带入的 AXTP API target。NearCast 顶层不再重复跟踪
`axtp-cpp-runtime`、`hidapi` 或 `IXWebSocket`。

## 快速运行

仓库内提供可直接下载使用的单文件 Windows 工具
[`NearCastToolsManager.exe`](tools/windows/NearCastToolsManager.exe)，可查询 Mosapi
上的 MSI/script-tools 版本、查看本机当前已安装版本，并完成下载、安装、安装后运行、
运行和停止。它不属于
NearCast MSI 或 release 包；源码、重建方法和校验信息见
[`tools/windows/README.md`](tools/windows/README.md)。

同一目录还提供独立的
[`NearCastFeedbackUploader.exe`](tools/windows/NearCastFeedbackUploader.exe)，以及
无暂停的日志上传脚本 [Upload-NearCastLogs.bat](scripts/Upload-NearCastLogs.bat)。
它默认收集 `C:\Program Files\NearCast` 下的 `nearcast-*.log`，使用
`developer@auditoryworks.tech` 作为邮箱；Tools Manager 的本机控制区也提供相同的
上传入口。

现场最推荐使用发布页里的独立 `NearCast-vX.Y.Z.Build-script-tools.zip`。把它解压到普通工具目录后，可直接在该目录运行：

```bat
.\Run-NearCast.bat -r
.\Run-NearCast.bat -legacy -d
```

脚本默认选择 Unified，`-r` 是常规现场运行模式。`-legacy` 选择原模式，`-legacy -d` 会额外打开 `--debug` 和 `--hid-media-diagnostics`。旧采集/诊断参数需要显式选择 legacy：

```bat
.\Run-NearCast.bat -legacy -d --hid-av-sync-mode audio-master
.\Run-NearCast.bat -legacy -r --source hid
.\Run-NearCast.bat -legacy -r --source hid --hid-video-frame-rate 15
.\Run-NearCast.bat -legacy -d --source hid --hid-render-backend gstreamer-d3d11
.\Run-NearCast.bat -legacy -r -path .\build\Release --source hid
```

不要把 script-tools 解压到 `C:\Program Files\NearCast`，因为安装或卸载时安装目录可能被替换。不传 `-path` 时，bat 会默认启动 `C:\Program Files\NearCast\nearcast.exe`；`-path` 可以指向包含 `nearcast.exe` 和 `Run-nearcast-Diagnostics.ps1` 的 release/debug 目录，也可以直接指向某个 `nearcast.exe`。bat 顶部列出了常用 CLI 默认值，追加在命令行末尾的 NearCast 参数会最后传入，因此可以临时覆盖脚本默认项。

需要手动清掉正在运行的 NearCast 时：

```bat
.\Stop-NearCast.bat
.\Stop-NearCast.bat -DryRun
```

如果直接运行诊断 PowerShell launcher，等价命令是：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 --log --airplay-debug --hid-fps-cap 0 --airplay-name "nearcast"
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 -DebugUi -HidMediaDiagnostics --log --airplay-debug --hid-fps-cap 0 --airplay-name "nearcast"
```

如果直接运行 exe，等价命令是：

```powershell
.\nearcast.exe --log --airplay-debug --hid-fps-cap 0 --airplay-name "nearcast"
```

这组参数适合 HID + AirPlay 常规联调：

- `--log` 打开文件日志。
- `--airplay-debug` 打开 AirPlay/UxPlay/GStreamer 诊断日志。
- `--hid-fps-cap 0` 取消 HID present FPS cap，方便判断是否被渲染限速影响。
- `--airplay-name "nearcast"` 固定 AirPlay 广播名称，方便搜索和复现。
- 未指定 `--airplay-name` 时，每次启动自动生成 `nearcast-XXXX`（四位 `[0-9a-z]` 随机码）。

更完整的启动参数说明见 [docs/RELEASE_OPT_IN_OPTIONS.md](docs/RELEASE_OPT_IN_OPTIONS.md)。发布包会把这份文档复制为根目录下的 `OPT_IN_OPTIONS.md`。

## 本地构建

要求：Windows 10/11 x64，Visual Studio 2022 或更新版本的 MSVC，CMake 3.21+，Node.js 22+（构建次数分配）。

```bat
git submodule update --init --recursive
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

应用目标每次构建前读取根目录 `build-version.json`，将 Build 加一并写回；版本保持
`X.Y.Z.Build`。失败构建也保留次数，单独配置和测试／工具目标不增加次数。TX/RX
各自计数，CI 使用相同文件计数，不再使用 GitHub 流水线编号。详见 [版本规则](docs/VERSIONING.md)。

AirPlay/UxPlay 集成由 CMake 选项控制：

```bat
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF
```

- `AUTO` 是默认值：优先探测 `third_party/prebuilt/airplay`，依赖缺失时自动构建 HID/UVC-only。
- `ON` 表示 AirPlay 必须可用，依赖缺失会让 configure 失败。
- `OFF` 表示只构建 HID/UVC 路径。

HID GStreamer backend 使用独立、默认关闭的开关，不依赖 AirPlay 是否启用：

```bat
cmake -S . -B build-hid-gst -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF -DNEARCAST_ENABLE_HID_GSTREAMER=ON -DGSTREAMER_1_0_ROOT_MSVC_X86_64=D:\GitDeps\gstreamer\1.0\msvc_x86_64
cmake -S . -B build-hid-airplay -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON -DNEARCAST_ENABLE_HID_GSTREAMER=ON -DGSTREAMER_1_0_ROOT_MSVC_X86_64=D:\GitDeps\gstreamer\1.0\msvc_x86_64
```

普通 `build` 保持 `NEARCAST_ENABLE_HID_GSTREAMER=OFF`，运行时即使传入
`--hid-render-backend gstreamer-d3d11` 也会记录 `build-disabled` 并回退 MF。

AirPlay 构建需要 GStreamer MSVC x86_64 SDK、OpenSSL、libplist、Bonjour/DNSSD、WebView2 SDK header 以及 UxPlay 相关依赖。推荐的仓库内依赖布局见 [third_party/prebuilt/airplay/README.md](third_party/prebuilt/airplay/README.md)。

> **本分支的固定构建输入：** 先运行 `scripts/Set-UnifiedBuildInputs.ps1`，再运行 `scripts/Restore-AirPlayDependencies.ps1 -RequireSha256`。前者读取 [依赖锁](resources/dependencies/windows-unified.lock.json)，绑定 GStreamer 1.28.4、已验证的音频补丁与完整 Unified/WebRTC SDK，同时恢复带指纹的未发布 AXTP 开发快照。依赖归档发布在 [NearCast AirPlay dependencies Release 页面](https://github.com/Mostorm-Labs/NearCast/releases#release-airplay-deps-windows-x64-20260916-nc-msp-02)，自动恢复使用依赖锁中的 asset 直链和 SHA-256。CMake 需传入 `-DAXENT_AXTP_SPEC_ROOT="$env:AXTP_SPEC_PATH"`。旧精简 AirPlay 归档不足以构建当前 Unified 版本，不应覆盖本分支绑定。SDK 用于构建；发布脚本按实际功能裁剪运行时，并附带修改库的对应源码与 notices。

## 源码树运行

构建后直接运行：

```bat
build\Release\nearcast.exe --log
```

源码树中的诊断启动脚本位于 `scripts` 目录：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Run-nearcast-Diagnostics.ps1 -ExePath .\build\Release\nearcast.exe --log
```

Windows 主发布包为了方便基础诊断，仍会把该 PowerShell launcher 复制回包根目录，命令变成：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 --log
```

常用 source 选择：

```powershell
.\build\Release\nearcast.exe --source all
.\build\Release\nearcast.exe --source hid
.\build\Release\nearcast.exe --source airplay --airplay-name nearcast
.\build\Release\nearcast.exe --source uvc --video-backend self-test
```

Axent embedded HID provider (the `--hid-provider` selector is retained only as a compatibility alias):

```powershell
.\build\Release\nearcast.exe --source hid --log
```

This provider links `libaxent` in-process and is the HID path. Axent owns the AXTP HID stream and publishes encoded media frames to NearCast's `MediaCore`. The retired HID 7010 runtime provider is no longer built or shipped. The product control surface is the Axent-backed 7020 ControlPlane.

The current option audit, including retired arguments and compatibility aliases, is in [docs/CLI_OPTION_AUDIT.md](docs/CLI_OPTION_AUDIT.md).

## HID Realtime Flow Control

HID 当前默认启用 `conservative` realtime flow-control，用来避免长时间投屏后视频队列或 HID report 队列持续积压，导致延迟越来越大且不可恢复。

默认策略：

```text
mode=conservative
maxVideoFrames=0
maxQueueLatencyMs=500
catchUpRecoveryBufferMs=20
hidDrainMode=adaptive
audioOverflowMode=drop-and-summarize
```

常用调参：

```powershell
.\nearcast.exe --hid-flow-mode off
.\nearcast.exe --hid-flow-mode conservative
.\nearcast.exe --hid-flow-mode realtime
.\nearcast.exe --hid-media-delivery push
.\nearcast.exe --hid-media-delivery push-async
.\nearcast.exe --hid-media-delivery relay
.\nearcast.exe --hid-media-delivery auto
.\nearcast.exe --hid-max-video-frames 16
.\nearcast.exe --hid-max-queue-latency-ms 500
.\nearcast.exe --hid-catch-up-recovery-buffer-ms 20
.\nearcast.exe --hid-audio-delay-ms 0
.\nearcast.exe --hid-audio-delay-ms 250
.\nearcast.exe --hid-video-frame-rate 15
```

`maxVideoFrames=0` 表示默认不使用固定帧数作为主流控，而是按 `maxQueueLatencyMs` 派生一个内部 guard。旧参数 `--hid-catch-up-trigger-ms` 仍可用，但现在只是 `--hid-max-queue-latency-ms` 的兼容别名。

`--hid-audio-delay-ms <0..1000>` 设置 HID 接收端音频播放偏置，默认 `0ms`；运行时也可以通过 ControlPlane `cast.setAudioDelay` 实时调整。

`--hid-video-frame-rate <1..4294967295>` 设置 NT10/source encoder 在 `video.openStream` 中使用的目标帧率，并在 AXTP 重连后的新 session 继续应用。运行时使用 7020 ControlPlane 的 `cast.setVideoStreamParams` 修改或重置；活动视频会由 Axent 只重建视频 stream，音频保持不变。这个参数不同于只限制接收端本地渲染的 `--hid-fps-cap`。

左上角 stats overlay 和 `cast.getFlowControlState` 会暴露队列、catch-up、drop、resync、HID drain、A/V delta、HID plug/iface 稳定性等观测字段。字段含义和异常判断见 [docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md](docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md)。

## ControlPlane

NearCast 顶层 ControlPlane 默认监听：

```text
ws://127.0.0.1:7020/
```

LAN 调试需要显式开启：

```powershell
.\nearcast.exe --control-lan
.\nearcast.exe --control-bind 0.0.0.0 --control-port 7020
```

当前 ControlPlane 未实现鉴权，只应在可信网络里打开 LAN 监听。协议和消息示例见 [docs/CONTROL_PLANE_PROTOCOL.md](docs/CONTROL_PLANE_PROTOCOL.md)。

多路 Unified 主机在启动时可独立选择协议，未列出的接收器不会启动：

```powershell
.\nearcast.exe --profile unified --protocols airplay,webcast --airplay-password
.\nearcast.exe --profile unified --protocols hid
.\nearcast.exe --profile unified --protocols hid,airplay,webcast --airplay-password
.\nearcast.exe --profile unified --protocols none
```

`none` 只保留呈现/控制主机；启动参数不会隐式保存配置。Unified 控制面默认只绑定 loopback；
需要其他电脑连接时显式使用 `--control-lan`（脚本用 `-lan`），连接 `ws://<接收端IP>:7020/`。
不要混用旧 `--source` / capture / HID 诊断参数。脚本工具可用
`Run-NearCast.bat -r -path <构建目录> -protocols "airplay,webcast" --airplay-password`，
会选择 Unified 并省略不兼容的旧默认参数。脚本不带参数时也明确选择 Unified；`-legacy`
选择原模式。直接运行 EXE 省略 `--profile` 时仍按已保存 profile、再按 legacy 默认选择。

Unified 参数采用短名称，旧 `--presentation-*` 名称保留为兼容别名：

| 参数 | 可选值 | 无已保存配置时的默认值 |
| --- | --- | --- |
| `--capacity` | `1,2,4,9,16` | `1` |
| `--layout` | `fixed-ratio,auto-fit-content` | `auto-fit-content` |
| `--audio-control` | `automatic,manual` | `manual` |
| `--audio-mix` | `exclusive,mix` | `exclusive` |
| `--protocols` | `hid,airplay,webcast` 的逗号组合或 `none` | 三种全部启用 |
| `--settings-file` | 设置文件路径 | `%LOCALAPPDATA%\NearCast\presentation-settings.json` |

优先级为显式启动参数、已保存字段、内置默认值。启动参数不隐式保存，脚本也不会为了
提供默认值而覆盖已保存的容量、布局或音频策略。`manual` 表示音频由逐路按钮或控制面
显式开声。控制端口仍为 `7020`；`--airplay-password` 不带值可启用每次连接随机密码。

Unified 启动时在后台等待，不显示窗口或托盘图标。新投屏或 AirPlay 密码请求到达时
显示窗口或独立的密码浮窗，最后一路下屏后自动隐藏。系统关闭操作只隐藏并继续接收；最小化或隐藏后，
当前投屏的普通状态刷新不会反复弹窗。窗口没有原生标题栏，鼠标移动/点击或触控点击
可以唤出透明 WebView 顶栏，右上角提供最小化、全屏/还原两个按钮；顶栏和逐路按钮闲置后淡出。
AirPlay 请求临时显示密码，其他时候顶栏可显示 WebCast 码；新来源上屏不会自动展示 WebCast 码。
按下顶栏非按钮区域即可拖动。F11 全屏和窗口边缘缩放保留。

控制端可调用 `cast.setWindowState`，参数 `{"alwaysOnTop":true}`，显示隐藏窗口、
还原最小化并执行一次前置；空闲时也可用它显示窗口查看投屏码。此操作不会停止投屏、
重启接收器或持续置顶。直接退出接收端仍使用显式外部停止/生命周期管理。

[WebSocketDebugger](control-plane-ws-debugger/README.md) 提供逐路控制和十字段设置的接收端控制台，
区分配置、应用、保存和启动值。每次 Apply 只修改一个字段，保存需显式选择；重连不会重放写操作。
Tools Manager 的“启动配置”可选择协议、容量、布局/音频覆盖和局域网控制，并预览参数。
接收端 WebView 控件和 Tauri 调试器需要系统安装 Microsoft Edge WebView2 Runtime；包内的
`WebView2Loader.dll` 是加载器，不能代替 Evergreen Runtime。

## 发布包

版本格式及构建号规则见 [版本和发布规则](docs/VERSIONING.md)。

Windows 发布包由 [scripts/Package-NearCast-Windows.ps1](scripts/Package-NearCast-Windows.ps1) 生成。默认主包保持轻量，包含：

- `nearcast.exe`
- `Run-nearcast-Diagnostics.ps1`
- `OPT_IN_OPTIONS.md`
- `VERSION.txt`
- `runtime\` 运行时依赖树

PDB 会进入单独的 symbols 包。`README.md`、`docs\`、`config\` 和三方 notices 默认不进入主包，除非打包脚本显式传入对应 include 开关。`-IncludeDocs` 只复制白名单文档，包括 [docs/ROADMAP.MD](docs/ROADMAP.MD)。

安装、启动、停止和 ControlPlane WebSocket 调试工具通过独立的 `NearCast-vX.Y.Z.Build-script-tools.zip` 分发。该工具包采用平铺结构，根目录直接包含 `Install-NearCast.bat`、`Run-NearCast.bat`、`Stop-NearCast.bat` 和 `NearCast ControlPlane WS Debugger.exe`，应解压到安装目录之外的普通工作目录。

GitHub Windows workflow 会通过预构建 AirPlay dependency archive 构建 HID + AirPlay 包。当前归档可从 [NearCast AirPlay dependencies Release 页面](https://github.com/Mostorm-Labs/NearCast/releases#release-airplay-deps-windows-x64-20260916-nc-msp-02)查看；相关变量：

- `NEARCAST_AIRPLAY_DEPS_URL`：本分支由 `scripts/Set-UnifiedBuildInputs.ps1` 根据依赖锁设置。
- `NEARCAST_AIRPLAY_DEPS_SHA256`
- 可选 secret：`NEARCAST_AIRPLAY_DEPS_TOKEN`

## 重要文档

- [docs/ROADMAP.MD](docs/ROADMAP.MD)：项目路线图、当前完成情况和优先级。
- [docs/RELEASE_OPT_IN_OPTIONS.md](docs/RELEASE_OPT_IN_OPTIONS.md)：现场启动参数和诊断命令。
- [docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md](docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md)：HID/渲染观测字段、异常阈值和排障结论。
- [docs/CONTROL_PLANE_PROTOCOL.md](docs/CONTROL_PLANE_PROTOCOL.md)：顶层 ControlPlane 协议。
- [docs/NEARCAST_LOG_UPLOAD.md](docs/NEARCAST_LOG_UPLOAD.md)：日志收集、Mosapi 上传和隐私边界。
- [docs/TEST_CASES_DETAILED.md](docs/TEST_CASES_DETAILED.md)：详细测试用例。
- [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)：三方依赖和许可证说明。

## 当前限制

- HID/AXTP 是当前重点稳定路径，仍需要覆盖 NA20/NT10 1024 report size、长时间投屏、热插拔、断流、HID/AirPlay 抢占等真机回归。
- HID GStreamer A/V backend 当前为构建期和运行期双重 opt-in；MF-D3D11 始终是默认及启动失败回退。AAC-ELD、Intel/AMD/NVIDIA 与混合显卡仍需完成真机矩阵。
- AirPlay 仍使用 UxPlay/GStreamer native window renderer。NearCast hosted AirPlay HWND、统一原生 UI 和更深层 packet 级接管仍在后续路线中。
- AirPlay discovery 依赖 Bonjour/mDNSResponder，mDNS 搜索可靠性仍是当前 P0 风险之一。
- UVC/UAC 不再作为默认产品入口，只保留 self-test、Source Reader 和 Capture Engine 诊断价值。
- AirPlay 模式引入 UxPlay、GStreamer、OpenSSL、libplist、Bonjour/DNSSD 等第三方依赖，发布时需要保留清晰的 runtime 和许可证说明。

## 日志和排障

默认不写文件日志。传入 `--log` 后，NearCast 会写 UTF-8 日志；如果 exe 所在目录不可写，会 fallback 到：

```text
%LOCALAPPDATA%\nearcast\logs
```

日志采用异步写入、分级过滤、队列上限、dropped counter 和文件轮转。checkpoint、crash、terminate 和 shutdown 会强制 flush。现场问题优先提供：

- 完整启动命令。
- 最新 `nearcast-*.log`。
- 如有 crash，提供诊断脚本打印的 `.dmp` 路径。
- 复现 source：HID、AirPlay 还是 UVC。
- 对 HID 卡顿问题，重点看 overlay 或日志中的 `hidQueuedReports`、`queueLatencyMs`、`frontQueueAgeMs`、`frontLateMs`、`queueSpanMs`、`catchUps`、`coreDropQueue/Late`、`seqGaps`、`resyncs`。

## 设计原则

- HID 保留 Win32/D3D11 + Media Foundation/WASAPI 默认路径，同时提供绑定同一 HID HWND 的 GStreamer D3D11 统一 A/V opt-in；UVC 继续使用原生诊断路径。
- 强渲染路径避免 Electron、Chromium、WebView、Qt、ImGui 等重运行时。
- AirPlay 短期保留 UxPlay/GStreamer 的协议、解码、clock 和 A/V sync 能力，先稳定产品行为，再逐步接入统一 UI、ControlPlane 和 FlowPolicy。
- 日志策略由 NearCast 自己控制：业务代码保留 `Log` facade，第三方日志库即使引入也只作为后端候选。

## Script tools quick reference

The release `script-tools` archive also contains `InstallRun-NearCast.bat`
(`-latest`/`-local`/`-version` followed by optional NearCast arguments),
`Restart-NearCast.bat`, and the Axent-owned `axtpctl.exe` diagnostic tool.
These batch files return their PowerShell exit code directly and do not wait
for the long-running `nearcast.exe` process after startup.
