# NearCast Opt-in 启动参数

本文记录 NearCast 中适合现场诊断、联调和发布验证使用的显式启动参数。这些参数不属于安静的默认产品模式，因为其中一部分会打开本地控制面、增加日志量，或改变 HID 实时流控策略。

发布包会把本文复制到根目录 `OPT_IN_OPTIONS.md`，方便测试人员不进入源码仓库也能查命令。

## 1. 默认启动

### 当前 Unified 分支测试版

推荐使用 Tools Manager 的“启动配置”，或脚本工具：

```powershell
.\Run-NearCast.bat -r -protocols "hid,airplay,webcast" --capacity 4 --airplay-password
.\Run-NearCast.bat -r -lan -protocols "airplay,webcast" --capacity 2
```

脚本默认选择 Unified，`-legacy` 选择旧入口。直接运行 EXE 时用
`--profile unified` 明确选择；以下未注明 Unified 的 source/HID 诊断说明属于旧入口。
Unified 使用 `--protocols`，不混用旧 `--source`。容量可选 1/2/4/9/16；未覆盖时沿用
保存值，内置默认容量 1、布局 auto-fit-content、音频 manual/exclusive。启动参数不隐式保存。
`--control-lan` 显式开放局域网控制（默认 loopback，端口 7020），外部工具连接
`ws://<接收端IP>:7020/`。`--airplay-password` 不带值启用每次连接随机密码。

Unified 后台等待上屏，提供可自动隐藏的 WebView 顶栏；系统需安装 Microsoft Edge
WebView2 Runtime。包内 WebView2Loader 不是 Evergreen Runtime。配置修改不会自动重启。

### 旧入口默认行为

```powershell
.\nearcast.exe
```

不传 `--source` 时，NearCast 会启动当前构建中可用的生产 receiver。当前 release 构建在 AirPlay runtime 已打包时包含 HID 和 AirPlay；旧 UVC 不会作为默认入口自动启动。

## 2. 静默安装和升级

MSI 支持标准 Windows Installer 静默安装。运维或 CI 建议先把 MSI 和日志路径解析成绝对路径，再调用 `msiexec`：

```powershell
$msi = (Resolve-Path .\NearCast-0.1.40-windows-x64.msi).Path
$log = Join-Path (Get-Location) "nearcast-upgrade.log"
msiexec /i $msi /qn /norestart /L*V $log
```

从包含新版本 MSI 的目录执行时，把文件名替换成当前版本即可。`/qn` 表示无界面，`/norestart` 表示安装器不主动重启系统，`/L*V` 会写详细安装日志。避免直接把 `.\xxx.msi` 传给 `msiexec`；Windows Installer service 可能在服务端执行阶段重新解析相对路径，导致路径错误。

当前 MSI 会在安装、升级或卸载前处理正在运行的 `nearcast.exe`：先发送关闭消息，最多等待约 10 秒；如果进程仍未退出，安装器会终止它，以避免静默升级卡在文件占用状态。

静默卸载：

```powershell
$msi = (Resolve-Path .\NearCast-0.1.40-windows-x64.msi).Path
$log = Join-Path (Get-Location) "nearcast-uninstall.log"
msiexec /x $msi /qn /norestart /L*V $log
```

## 3. 通用诊断启动命令

推荐现场优先使用发布页里的 `NearCast-vX.Y.Z-script-tools.zip`。把它解压到 `C:\Program Files\NearCast` 之外的普通工具目录后，直接运行根目录里的 bat launcher；它会围绕 `nearcast.exe` 设置依赖探测和 crash dump 收集：

```bat
.\Run-NearCast.bat -r
.\Run-NearCast.bat -legacy -d
```

脚本不带参数或使用 `-r` 时默认启动 Unified，并打开文件日志。Unified 无保存配置时使用容量 `1`、布局 `auto-fit-content`、音频 `manual/exclusive`，协议默认全开；已保存设置优先于这些默认值，脚本不隐式保存。可用 `-protocols "airplay,webcast" --airplay-password` 选择协议并启用每次连接随机密码。`-legacy` 选择旧模式，`-legacy -d` 再额外打开 `--debug` 和 `--hid-media-diagnostics`，用于定位旧 HID 媒体时钟、WASAPI buffer、video pipeline 等问题：

```bat
.\Run-NearCast.bat -legacy -d --hid-av-sync-mode audio-master
.\Run-NearCast.bat -legacy -r --source hid
.\Run-NearCast.bat -legacy -r -path .\build\Release --source hid
.\Run-NearCast.bat -legacy -d -path "C:\Program Files\NearCast" --hid-av-sync-mode audio-master
```

不传 `-path` 时，bat 会默认启动 `C:\Program Files\NearCast\nearcast.exe`。`-path` 可以指向包含 `nearcast.exe` 和 `Run-nearcast-Diagnostics.ps1` 的 release/debug 目录，也可以直接指向某个 `nearcast.exe`。bat 顶部的 `NC_*` 变量列出了常用 CLI 默认值；额外追加的 NearCast 参数会放在默认值后面传入，所以可以临时覆盖脚本默认项。

bat 后面的追加参数只面向 `nearcast.exe`。如果需要使用 `-StopAfterObservation`、`-ObserveSeconds`、`-Wait` 等 PowerShell launcher 自身参数，请直接调用 `Run-nearcast-Diagnostics.ps1`。

如果需要手动结束正在运行的 NearCast，例如编译或安装前释放 `nearcast.exe` 文件占用：

```bat
.\Stop-NearCast.bat
.\Stop-NearCast.bat -DryRun
```

`Stop-NearCast.bat` 会强制结束所有 `nearcast.exe` 进程，并等待进程稳定消失；`-DryRun` 只打印匹配到的 PID、窗口标题和路径，不会停止进程。

如果需要直接调用 PowerShell launcher，对应命令是：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 --log --airplay-debug --hid-fps-cap 0 --airplay-name "nearcast"
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 -DebugUi -HidMediaDiagnostics --log --airplay-debug --hid-fps-cap 0 --airplay-name "nearcast"
```

如果直接从 release 目录启动 `nearcast.exe`，使用等价命令：

```powershell
.\nearcast.exe --log --airplay-debug --hid-fps-cap 0 --airplay-name "nearcast"
```

这组命令适合 HID + AirPlay 常规联调：

- `--log` 打开文件日志。
- `--airplay-debug` 打开 AirPlay/UxPlay/GStreamer 诊断，但不打开逐包 RTP trace。
- `--hid-fps-cap 0` 取消 HID present FPS cap，方便判断是否被渲染限速影响。
- `--airplay-name "nearcast"` 固定 AirPlay 广播名称，便于搜索和复现。

## 4. 文件日志

```powershell
.\nearcast.exe --log
```

日志优先写到 `nearcast.exe` 同目录，文件名类似：

```text
nearcast-YYYYMMDD-HHMMSS-PID.log
```

如果 exe 目录不可写，会 fallback 到：

```text
%LOCALAPPDATA%\nearcast\logs
```

生产问题回收时建议打开 `--log`。日常安静运行可以不打开，以减少磁盘写入。

## 5. ControlPlane WebSocket

默认地址：

```text
ws://127.0.0.1:7020/
```

统一 ControlPlane 默认只监听本机。协议使用 AXTP WebSocket JSON profile，不是纯 JSON-RPC 2.0。

显式打开 LAN 调试：

```powershell
.\nearcast.exe --control-lan
.\nearcast.exe --control-bind 0.0.0.0 --control-port 7020
```

打开 LAN 调试后，日志会打印可用地址，例如：

```text
Cast ControlPlane LAN debug URL: ws://192.168.1.20:7020/
```

从另一台机器连接时应使用日志打印的 LAN IP，不要使用 `0.0.0.0`。Windows Firewall 可能需要放行 `nearcast.exe` 或 TCP `7020`。

安全说明：当前 ControlPlane 尚未做认证。只在可信网络中打开 LAN 监听，正常生产使用应保持关闭。

常用控制方法：

- `cast.getStatus`
- `cast.getSession`
- `cast.getBackendStatus`
- `cast.getFlowControlState`
- `cast.setRenderFps`
- `cast.setFlowPolicy`
- `cast.getPinCodeConfig`
- `cast.setAirPlayName`
- `cast.stopSession`

完整消息示例见源码仓库中的 `docs/CONTROL_PLANE_PROTOCOL.md`。

ControlPlane 兼容基线是 `v0.1.65` tag 和已安装 v0.1.65 运行态行为。HID flow/audio/window、PIN getter/event、session/backend/status 这些已可用能力不应在后续提交中回退。

## 6. HID 渲染 FPS Cap

默认 HID present cap：

```text
0 fps (uncapped)
```

启动时设置：

```powershell
.\nearcast.exe --hid-fps-cap 30
.\nearcast.exe --hid-fps-cap 30
.\nearcast.exe --hid-fps-cap 0
```

`0` 表示 uncapped。接受范围是 `0..240`。这个参数限制的是 HID 接收端 present 速度，不会强制发送端上传帧率。运行时也可以通过 `cast.setRenderFps` 修改同一个 cap，无需重启 NearCast。

### 6.1 HID source encoder 帧率

```powershell
.\nearcast.exe --hid-video-frame-rate 15
```

`--hid-video-frame-rate <1..4294967295>` 进入 NT10/source encoder 的 `video.openStream.frameRate`，首次投屏和 AXTP 拔插重连后的新 session 都会应用。`0`、缺失值、负数、非数字和溢出值会使启动失败。运行中可以通过 7020 ControlPlane 调用 `cast.setVideoStreamParams`：

```json
{"frameRate": 15}
```

恢复 source/profile 默认值使用 `{"resetFields":["frameRate"]}`。活动视频会先 close 并等待 terminal，再以新参数 open；音频不重启。本选项与 `--hid-fps-cap` / `cast.setRenderFps` 的接收端 renderer cap 无关。

### 6.2 HID 渲染后端

```powershell
.\nearcast.exe --source hid --hid-render-backend mf-d3d11
.\nearcast.exe --source hid --hid-render-backend gstreamer-d3d11
```

`mf-d3d11` 是默认和永久回退路径。`gstreamer-d3d11` 只有在构建时打开
`NEARCAST_ENABLE_HID_GSTREAMER=ON`，并且启动探测确认 GStreamer 1.22+、所需
element、D3D11 decoder/sink 和音频分支可用时才会成为 effective backend。未编译、
缺 element、版本过低或启动失败时，NearCast 在媒体播放开始前回退 MF，并通过
`configuredRenderBackend`、`effectiveRenderBackend` 和 `fallbackReason` 报告原因。

Windows 发布包同时携带 Microsoft Visual C++ 2015-2022 Redistributable (x64)。
使用 GStreamer 的 source 启动前，NearCast 会读取 64 位 VC Runtime 注册表版本；
低于 `14.44.35211.0` 时才以静默、禁止自动重启的方式运行包内安装器，已满足版本
要求时不会启动安装器。GStreamer plugin registry 固定使用
`%LOCALAPPDATA%\NearCast\gstreamer-registry\registry-x86_64.bin`；D3D11 预检失败时
NearCast 只删除并重建这个专用缓存，不会清理其他应用的 GStreamer registry。

GStreamer 模式使用一个共享 clock/base-time 的 A/V pipeline，不支持隐式
“GStreamer 视频 + MF 音频”混合。视频和音频 PTS 均直接使用各帧自带的
`axent::MediaFrame::timestamp_us` 设备采样时间戳；本功能不要求新增
`clockReport`、`timebase` 或任何 AXTP/设备协议字段。NearCast 仍负责重连、抢占、
隐私和会话边界；GStreamer 只负责该 backend 内的解码、调度和渲染。

播放中的 fatal error 不会立即在 Gst/MF 之间热切换；NearCast 会结束当前会话，下一
会话再执行启动探测和后端选择。`cast.setRenderFps` 在 Gst 路径只更新解码后的
downstream cap，不降低 H.264 decoder 的输入负载。

## 7. HID 音频 Delay

```powershell
.\nearcast.exe --hid-audio-delay-ms 0
.\nearcast.exe --hid-audio-delay-ms 250
.\nearcast.exe --hid-audio-delay-ms 500
```

`--hid-audio-delay-ms <0..1000>` 设置 HID 接收端音频播放偏置，单位毫秒。默认值是 `0`，表示不额外缓存音频；需要让音频相对视频晚一点输出时，可以显式设置为 `250` 或其它现场验证值。

这个参数只影响 HID runtime 的接收端播放，不会改变下位机编码时间戳，也不会影响 AirPlay/UxPlay 音频路径。`0` 表示不额外缓存音频；`1000` 是当前协议和实现允许的最大值。设置过大时会增加音频可感知延迟，设置过小时可能仍会听到音频领先视频。

运行时也可以通过 ControlPlane `cast.setAudioDelay` 修改同一个值，无需重启 NearCast：

```json
{
  "audioDelayMs": 250
}
```

`cast.getAudio` 和 `cast.setAudioDelay` 的响应中会返回 `audioDelayMs`、`supportsAudioDelay`、`defaultAudioDelayMs` 和 `maxAudioDelayMs`。HID 支持该能力；AirPlay/UVC 当前返回 `NOT_SUPPORTED` 或 `UNAVAILABLE`。

左上角 stats overlay 会显示 `audbuf q <current>/<cap> d <configured>/<actual> +<backlog> trim <trimDrops>`。其中 `q` 是本地 PCM delay FIFO 的当前队列时长/安全上限，`d` 是配置 delay/实际观测 delay。正常情况下，`actual` 应接近 `configured`，`backlog` 应接近 `0`，`trim` 应保持 `0`。如果 `q` 持续逼近 `cap`、`backlog` 持续增长或 `trim` 增长，说明音频输出侧正在积压，不能只继续调大 `--hid-audio-delay-ms`。

## 8. HID 视频队列上限

```powershell
.\nearcast.exe --hid-max-video-frames 16
.\nearcast.exe --hid-max-video-frames 32
.\nearcast.exe --hid-max-video-frames 0
```

`--hid-max-video-frames <0..4096>` 设置 HID MediaCore video queue 的显式帧数 guard。当前默认值是 `0`，表示不使用固定帧数作为主流控，而是按 `maxQueueLatencyMs` 自动派生内部 guard；仍保留 byte limit、late drop、keyframe resync 等 MediaCore 策略。

`cast.getFlowControlState` 会把当前有效 guard 报告为 `videoQueueLimitFrames`。左上角 stats overlay 打开时也会显示当前 queue、guard 和 max observed queue。这个 guard 不是主要延迟预算；主要预算看 `maxQueueLatencyMs` 和 overlay 的 `latency now/front/span`。

## 9. HID Realtime Flow Control

默认 HID flow policy：

```text
mode=conservative
maxVideoFrames=0
maxQueueLatencyMs=500
catchUpRecoveryBufferMs=20
hidDrainMode=adaptive
audioOverflowMode=drop-and-summarize
```

NT10 在源 PC 没有播放声音时，可能会主动停止编码和发送音频包。NearCast 默认把这种情况视为正常静音源，而不是音频链路故障：

旧版 `--hid-silent-audio-policy` 参数已退役。当前音频停发/恢复由 GStreamer 音频 segment recovery 统一处理，不再通过 CLI 选择第二套策略。

`conservative` 是有意改变旧版本“尽量保队列”的策略。当 HID 视频队列或 USB report 队列明显落后时，NearCast 会尝试跳到更新的 keyframe，并重置 video decoder clock，让延迟可以恢复，而不是越挂越大。

`off` 只建议用于 A/B 对比或紧急回退。

### 9.1 Flow mode 的差异

`--hid-flow-mode` 决定 MediaCore 何时主动追实时：

| mode | 行为 | 适用场景 |
| --- | --- | --- |
| `off` | 关闭 realtime catch-up。仍保留队列帧数上限、byte limit、late drop、keyframe resync 等基础保护，但不会因为 `queueLatencyMs` / `queueSpanMs` 达到预算就主动跳到最新 keyframe。 | 和旧策略做 A/B 对比，或遇到新策略兼容问题时临时回退。 |
| `conservative` | 默认模式。使用 `maxQueueLatencyMs` 作为唯一视频延迟预算：`frontLateMs >= maxQueueLatencyMs`，或队列里已有后续 keyframe 且 `queueSpanMs >= maxQueueLatencyMs` 时 catch-up。 | 日常推荐。优先保留画面连续性，只在延迟已经不可接受时追实时。 |
| `realtime` | 同样使用 `maxQueueLatencyMs`，但整体调参倾向低延迟，通常会配更小预算。 | 低延迟优先，允许更多跳帧/重同步。适合弱性能机器或希望投屏延迟尽快恢复的测试。 |

几个关键观测值会出现在左上角 stats overlay 的 `latency now/front/span` 行，也会进入 `cast.getFlowControlState`：

- `queueLatencyMs`：当前队列时延摘要，等于 `max(frontLateMs, queueSpanMs)`。
- `frontQueueAgeMs`：队首完整 AU 自进入 MediaCore encoded queue 起的 wall-clock 驻留时间；它不等同于媒体时钟迟到或 cursor span。
- `frontLateMs`：队列最旧视频帧相对 MediaCore clock 已经迟到多久。大于 0 说明播放已经落后。
- `queueSpanMs`：队列最新帧和最旧帧之间的媒体时间跨度。它增长说明队列里已经攒出延迟，即使最旧帧还没迟到。

### 9.2 时延参数如何触发

#### `maxQueueLatencyMs=500`

这个参数是 HID realtime flow-control 的唯一视频延迟预算，表示“接收端最多愿意保留约多少毫秒的视频队列时延”。`conservative` 和 `realtime` 都使用它；差异主要来自用户选择的预算大小和使用场景。

触发条件：

- `--hid-flow-mode conservative` 或 `realtime` 时，如果 `frontLateMs >= maxQueueLatencyMs`，MediaCore 会尝试 catch-up。
- `--hid-flow-mode conservative` 或 `realtime` 时，如果队列里存在后续 keyframe，且 `queueSpanMs >= maxQueueLatencyMs`，MediaCore 也会尝试 catch-up。
- `--hid-flow-mode off` 不用这个值触发 realtime catch-up。

触发后行为：

- MediaCore 会优先跳到队列中最新 keyframe。
- 丢弃该 keyframe 之前的旧视频帧。
- 重置 video decoder，并把新的 base cursor/base time 放到当前时间之后 `catchUpRecoveryBufferMs`。
- 如果队列里没有 keyframe，会丢弃旧 non-keyframe，进入等待 keyframe 状态，并 best-effort 请求 keyframe。

调参建议：

- 降低到 `250..400`：更低延迟，但更容易 catch-up，画面连续性会下降。
- 保持 `500`：当前 embedded Axent 默认值，兼顾可感知缓冲和画面连续性。
- 提高到 `800..1000`：更少跳帧，但在低性能 PC 上可能更容易看到延迟变大。
- 设置为 `0`：禁用基于 `maxQueueLatencyMs` 的自动 catch-up，不建议作为常规配置。

#### `catchUpTriggerMs` 兼容别名

`--hid-catch-up-trigger-ms` 和 ControlPlane 字段 `catchUpTriggerMs` 仍然接受，但现在只是 `maxQueueLatencyMs` 的兼容别名。它不会作为第二个独立阈值保存或返回，避免同一套策略出现两个时间预算。

如果同一次 `cast.setFlowPolicy` 请求里同时传 `catchUpTriggerMs` 和 `maxQueueLatencyMs`，新字段 `maxQueueLatencyMs` 优先；命令行按参数出现顺序解析，后出现的值覆盖前面的值。

#### `catchUpRecoveryBufferMs=20`

这个参数不是触发阈值，而是 catch-up 成功跳到新 keyframe 后给 decoder/presenter 留出的恢复缓冲。

作用方式：

- catch-up 到 keyframe 后，MediaCore 会重设 clock。
- 新 base time 会放在当前时间之后 `20ms`。
- 这给 decoder reset、keyframe 解码和第一帧 present 留一点余量，避免刚追上实时又马上因为 target time 太紧而继续 late/drop。

调参建议：

- 降低到 `0..15`：更激进，追实时更贴近当前时间，但 decoder/GPU 稍慢时更容易再次 late。
- 保持 `20`：默认值，给接近一帧的恢复空间。
- 提高到 `50..100`：更稳，适合 keyframe 很大或 PC 解码/present 偶发慢的情况，但会多保留一点点延迟。

### 9.3 和 HID adaptive drain 的关系

`hidDrainMode=adaptive` 处理的是 MediaCore 之前的 HID report backlog。它和 MediaCore 队列 catch-up 是两层：

- HID transport backlog 高时，NearCast 会增加每轮 drain passes。
- `hidQueuedReports < 256`：通常 `drain=1`。
- `hidQueuedReports >= 256`：提升到 `drain=4`。
- `hidQueuedReports >= 1024`：提升到 `drain=8`。
- `hidQueuedReports >= 2048`：提升到 `drain=16`，并额外请求 MediaCore catch-up。

如果左上角 overlay 里 `hid q` 持续很高，说明积压发生在 MediaCore 之前。此时单纯调大 `--hid-max-video-frames` 通常不能解决根因，应该优先看 USB/HID drain、发送端码率、report size 和 PC 调度。

### 9.4 如何按现象调参

| 现象 | 优先尝试 |
| --- | --- |
| 延迟越挂越大，`latency now/front/span` 持续接近或超过 500ms | 保持默认 `conservative`，确认 `catch` 是否增长；如果 catch 很少，尝试 `--hid-max-queue-latency-ms 800`。 |
| 希望低延迟优先，能接受偶发跳帧 | 使用 `--hid-flow-mode realtime --hid-max-queue-latency-ms 600`。 |
| 画面经常跳、`catch` 频繁增长 | 提高 `maxQueueLatencyMs`，例如 500 -> 800；同时检查 keyframe 间隔和 PC 性能。 |
| catch-up 后马上又 late/drop | 提高 `catchUpRecoveryBufferMs`，例如 20 -> 50 或 80。 |
| `hid q` 很高但 `queue` 不一定高 | 优先看 HID/USB 层和发送端码率；不要只调大 MediaCore 队列。 |
| 想和旧版本行为对比 | 使用 `--hid-flow-mode off`。 |

启动时设置：

```powershell
.\nearcast.exe --hid-flow-mode off
.\nearcast.exe --hid-flow-mode conservative
.\nearcast.exe --hid-flow-mode realtime
.\nearcast.exe --hid-media-delivery push
.\nearcast.exe --hid-media-delivery push-async
.\nearcast.exe --hid-media-delivery relay
.\nearcast.exe --hid-media-delivery auto
.\nearcast.exe --hid-max-queue-latency-ms 500
.\nearcast.exe --hid-catch-up-recovery-buffer-ms 20
```

运行时，`cast.setFlowPolicy` 可更新 HID 的：

- `mode`
- `targetRenderFps` / `fps`
- `videoQueueLimitFrames` / `maxVideoFrames`
- `maxQueueLatencyMs`
- `catchUpTriggerMs`，兼容别名，写入 `maxQueueLatencyMs`
- `catchUpRecoveryBufferMs`

`cast.setRenderFps` 仍是 `targetRenderFps` 的简化入口。当前 embedded Axent HID source 也恢复了这两类运行时 flow 控制能力；AirPlay 和 UVC 不使用这套 HID MediaCore policy。AirPlay 的 `cast.getFlowControlState` 只是最小成功快照，不代表 AirPlay flow policy 可控。

## 9. Source 选择

```powershell
.\nearcast.exe --source all
.\nearcast.exe --source hid
.\nearcast.exe --source airplay
.\nearcast.exe --source uvc
```

不传 `--source` 时行为接近 `all`，但 legacy UVC 不会默认启动。只有明确做 UVC 诊断时才使用 `--source uvc`。

## 10. HID 诊断参数

```powershell
.\nearcast.exe --debug
.\nearcast.exe --hid-media-diagnostics
.\nearcast.exe --hid-no-auto-keyframe-on-drop
```

- `--debug` 保持 HID render/debug UI 可见，并提高诊断输出频率。
- `--hid-media-diagnostics` 打开 HID 媒体深度定位日志，包括音频 timeline、WASAPI full/trim、视频 pipeline、DXGI busy/slow present、keyframe slow path 和 runtime cursor window 细节。默认关闭，推荐通过 `Run-NearCast.bat -legacy -d` 使用。
- HID 7010 runtime provider 及其 `--hid-ws-port` 参数已退役；产品控制统一使用 Axent-backed 7020 ControlPlane。
- `--hid-no-auto-keyframe-on-drop` 关闭 drop burst 后的 best-effort keyframe recovery request。

## 11. AirPlay 诊断参数

```powershell
.\nearcast.exe --source airplay --airplay-name nearcast
.\nearcast.exe --airplay-name "Meeting Room"
.\nearcast.exe --airplay-password 1234
.\nearcast.exe --airplay-no-audio
.\nearcast.exe --airplay-debug
.\nearcast.exe --airplay-trace-packets
```

- `--airplay-name` 设置启动时广播的 receiver 名称。
- 未指定 `--airplay-name` 时，每次进程启动自动生成 `nearcast-XXXX`（四位 `[0-9a-z]` 随机码）；显式名称保持不变。
- `--airplay-password` 设置固定 4 位 AirPlay password。不传时，NearCast/UxPlay 可显示随机 4 位 password toast。
- `--airplay-no-audio` 关闭 AirPlay audio。
- `--airplay-debug` 打开 UxPlay/GStreamer discovery、session 和 renderer 诊断，同时抑制逐包 RTP trace。
- `--airplay-trace-packets` 额外打开 packet 级 UxPlay RTP trace。它会非常吵，也可能因为格式化和文件日志影响运行性能，只适合短时间抓包。

AirPlay discovery 依赖 Bonjour/mDNSResponder。Release 包在可用时会把 Bonjour installer 放到 `runtime\bonjour`；NearCast 会优先启动已有 Bonjour service，缺失时再执行一次安装。
