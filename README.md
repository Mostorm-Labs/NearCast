# NearCast

NearCast 是一个 Windows 原生投屏接收端工程。当前主线目标是把 HID/AXTP、AirPlay 和旧 UVC/UAC 诊断路径逐步收敛到同一个进程、同一套诊断、同一套控制面和同一套发布包。

项目仍处在快速演进阶段。现在最重要的产品路径是 HID/AXTP；AirPlay 已通过 UxPlay/GStreamer opt-in 集成进入同一个可执行文件；UVC/UAC 保留为 legacy 诊断路径。

## 当前接收路径

| 路径 | 当前定位 | 媒体实现 | 默认启动 |
| --- | --- | --- | --- |
| HID/AXTP | 当前主产品路径 | `axtp-cpp-runtime` + `MediaCore` + Media Foundation/D3D11/WASAPI | 是 |
| AirPlay/UxPlay | opt-in / release 集成路径 | embedded UxPlay + GStreamer native window renderer | 构建和运行时依赖齐全时是 |
| UVC/UAC | legacy 诊断路径 | Media Foundation Source Reader / Capture Engine + WASAPI | 否，需 `--source uvc` |

不传 `--source` 时，NearCast 会启动当前构建中可用的生产 receiver：HID 加上已编译并可用的 AirPlay。UVC 不会作为默认入口自动启动。

NearCast 把 HID/AXTP 的连接管理交给 `third_party/axent`。Axent 负责提供
`axtp-cpp-runtime` 以及 HID/WebSocket concrete transport target，NearCast 只消费
`axent::libaxent` 和 Axent 带入的 AXTP API target。NearCast 顶层不再重复跟踪
`axtp-cpp-runtime`、`hidapi` 或 `IXWebSocket`。

## 快速运行

发布包里最推荐的现场启动命令是：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 --log --airplay-debug --fps-cap 0 --airplay-name "nearcast"
```

如果直接运行 exe，等价命令是：

```powershell
.\nearcast.exe --log --airplay-debug --fps-cap 0 --airplay-name "nearcast"
```

这组参数适合 HID + AirPlay 常规联调：

- `--log` 打开文件日志。
- `--airplay-debug` 打开 AirPlay/UxPlay/GStreamer 诊断日志。
- `--fps-cap 0` 取消 HID present FPS cap，方便判断是否被渲染限速影响。
- `--airplay-name "nearcast"` 固定 AirPlay 广播名称，方便搜索和复现。

更完整的启动参数说明见 [docs/RELEASE_OPT_IN_OPTIONS.md](docs/RELEASE_OPT_IN_OPTIONS.md)。发布包会把这份文档复制为根目录下的 `OPT_IN_OPTIONS.md`。

## 本地构建

要求：Windows 10/11 x64，Visual Studio 2022 或更新版本的 MSVC，CMake 3.21+。

```bat
git submodule update --init --recursive
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

AirPlay/UxPlay 集成由 CMake 选项控制：

```bat
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF
```

- `AUTO` 是默认值：优先探测 `third_party/prebuilt/airplay`，依赖缺失时自动构建 HID/UVC-only。
- `ON` 表示 AirPlay 必须可用，依赖缺失会让 configure 失败。
- `OFF` 表示只构建 HID/UVC 路径。

AirPlay 构建需要 GStreamer MSVC x86_64 SDK、OpenSSL、libplist、Bonjour/DNSSD、WebView2 SDK header 以及 UxPlay 相关依赖。推荐的仓库内依赖布局见 [third_party/prebuilt/airplay/README.md](third_party/prebuilt/airplay/README.md)。

## 源码树运行

构建后直接运行：

```bat
build\Release\nearcast.exe --log
```

源码树中的诊断启动脚本位于 `scripts` 目录：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Run-nearcast-Diagnostics.ps1 -ExePath .\build\Release\nearcast.exe --log
```

发布包为了方便现场使用，会把该脚本复制回包根目录，命令变成：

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

Axent embedded HID provider:

```powershell
.\build\Release\nearcast.exe --source hid --hid-provider axent-embedded --log
```

This provider links `libaxent` in-process and is the default HID path. Axent owns the AXTP HID stream and publishes encoded media frames to NearCast's `MediaCore`. The legacy HID runtime source remains in the repository for rollback reference, but it is no longer compiled into the production `nearcast` target. A Windows hardware smoke must still pass before this replacement is treated as fully validated for release.

## HID Realtime Flow Control

HID 当前默认启用 `conservative` realtime flow-control，用来避免长时间投屏后视频队列或 HID report 队列持续积压，导致延迟越来越大且不可恢复。

默认策略：

```text
mode=conservative
maxVideoFrames=0
maxQueueLatencyMs=1000
catchUpRecoveryBufferMs=30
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
.\nearcast.exe --hid-max-queue-latency-ms 1000
.\nearcast.exe --hid-catch-up-recovery-buffer-ms 30
```

`maxVideoFrames=0` 表示默认不使用固定帧数作为主流控，而是按 `maxQueueLatencyMs` 派生一个内部 guard。旧参数 `--hid-catch-up-trigger-ms` 仍可用，但现在只是 `--hid-max-queue-latency-ms` 的兼容别名。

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

## 发布包

Windows 发布包由 [scripts/Package-NearCast-Windows.ps1](scripts/Package-NearCast-Windows.ps1) 生成。默认主包保持轻量，包含：

- `nearcast.exe`
- `Run-nearcast-Diagnostics.ps1`
- `OPT_IN_OPTIONS.md`
- `VERSION.txt`
- `runtime\` 运行时依赖树

PDB 会进入单独的 symbols 包。`README.md`、`docs\`、`config\` 和三方 notices 默认不进入主包，除非打包脚本显式传入对应 include 开关。`-IncludeDocs` 只复制白名单文档，包括 [docs/ROADMAP.MD](docs/ROADMAP.MD)。

GitHub Windows workflow 会通过预构建 AirPlay dependency archive 构建 HID + AirPlay 包。相关变量：

- `NEARCAST_AIRPLAY_DEPS_URL`
- `NEARCAST_AIRPLAY_DEPS_SHA256`
- 可选 secret：`NEARCAST_AIRPLAY_DEPS_TOKEN`

## 重要文档

- [docs/ROADMAP.MD](docs/ROADMAP.MD)：项目路线图、当前完成情况和优先级。
- [docs/RELEASE_OPT_IN_OPTIONS.md](docs/RELEASE_OPT_IN_OPTIONS.md)：现场启动参数和诊断命令。
- [docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md](docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md)：HID/渲染观测字段、异常阈值和排障结论。
- [docs/CONTROL_PLANE_PROTOCOL.md](docs/CONTROL_PLANE_PROTOCOL.md)：顶层 ControlPlane 协议。
- [docs/TEST_CASES_DETAILED.md](docs/TEST_CASES_DETAILED.md)：详细测试用例。
- [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)：三方依赖和许可证说明。

## 当前限制

- HID/AXTP 是当前重点稳定路径，仍需要覆盖 NA20/NT10 1024 report size、长时间投屏、热插拔、断流、HID/AirPlay 抢占等真机回归。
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
- 对 HID 卡顿问题，重点看 overlay 或日志中的 `hidQueuedReports`、`queueLatencyMs`、`queueSpanMs`、`catchUps`、`coreDropQueue/Late`、`seqGaps`、`resyncs`。

## 设计原则

- HID/UVC 渲染路径保持 Windows 原生：Win32、D3D11、Media Foundation、WASAPI。
- 强渲染路径避免 Electron、Chromium、WebView、Qt、ImGui 等重运行时。
- AirPlay 短期保留 UxPlay/GStreamer 的协议、解码、clock 和 A/V sync 能力，先稳定产品行为，再逐步接入统一 UI、ControlPlane 和 FlowPolicy。
- 日志策略由 NearCast 自己控制：业务代码保留 `Log` facade，第三方日志库即使引入也只作为后端候选。
