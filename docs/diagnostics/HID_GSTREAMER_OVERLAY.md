# HID GStreamer 诊断 Overlay 字段说明

本文说明 NearCast HID 诊断 Overlay 当前显示的字段、缩写和统计语义。Overlay 只用于运行时观测，不是控制面板；完整的诊断快照和故障原因仍以日志及 Control Plane 为准。

## 使用方式

- 默认后端为 `gstreamer-d3d11`（编译启用 HID GStreamer 时）；`mf-d3d11` 仍可通过命令行覆盖。
- Overlay 由左上角隐藏热区显示，`--no-overlay` 时不创建。
- 当前目标宽度为 440 个逻辑像素；父窗口较窄时会自动收缩，不越界。
- 统计快照约每 1 秒刷新一次。Presented 回调只更新原子计数和时间窗口，不逐帧触发 UI 重绘，因此不会把 Overlay 刷新带入解码、音频或呈现热路径。
- 所有 FPS 为帧/秒，延迟默认单位为毫秒；`V-A` 的正值表示视频领先音频。

## 分区

Overlay 使用以下四个标题分区：

```text
==== AUDIO / VIDEO ====
==== HID ====
==== AIRPLAY ====
==== VERSION ====
```

## AUDIO / VIDEO

### Audio clock PLL and queue fields

`A PLL state/rate/phase` reports the non-blocking audio clock discipline
snapshot. `state` is the PLL state (`acquiring`, `locked`, `rephase`, or
`catchup`); `rate` is the bounded correction applied to the sample-count
timeline (ppm); and `phase` is the filtered device-cursor versus sample
timeline error (ms). `gap` is the latest classified condition. A normal host
arrival pause is not a reset by itself.

The four `q` values are audio media residence estimates in milliseconds:
`core/feeder/appsrc/gst`. They are sampled by the 500 ms GStreamer status
thread (the core/feeder portions are atomics from the MediaCore snapshot) and
displayed by the 1 s overlay tick. `catch=n/d` is the number of
catch-up episodes and the number of encoded AAC access units discarded because
their wall-clock age exceeded the 500 ms latency budget. These fields are
diagnostic snapshots only; they are never queried from a streaming callback or
used to block decode/render submission.

### 帧率与 pipeline

| Overlay 字段 | 含义 |
| --- | --- |
| `V FPS src/in/sub/dec/pre` | 视频源端输入、MediaCore 收到、提交到后端、解码完成、最终 Presented 的 FPS。GStreamer 路径还会显示 sink FPS。 |
| `A FPS src/in/sub/dec/play` | 音频源端输入、MediaCore 收到、提交、解码和 sink 播放侧的 FPS。 |
| `state V/A` | 视频/音频 GStreamer pipeline 状态，例如 `PLAYING/PLAYING`。这表示 pipeline 状态，不等于设备当前是否有有效音频样本。 |
| `lead` | 本 HID Gst 会话建立的公共 playout 提前量，单位毫秒；播放途中不会移动 anchor。 |
| `A format input/output` | 音频输入采样率到 sink-facing PCM 采样率、声道数和 PCM 格式，例如 `48000>48000 2ch F32LE`。 |
| `frames presented/correlated/dropped` | 视频已 Presented、成功关联到媒体 cursor、sink 丢弃的累计帧数。 |
| `IDR i/s/d/s/p` | IDR 在输入、提交、解码、sink、Presented 五个阶段的累计计数。`i/s/d/s/p` 依次代表 input/submitted/decoded/sink/presented。 |

### 音频缓冲、间隔和输出状态

| Overlay 字段 | 含义 |
| --- | --- |
| `A queue app/dec ... bp=` | 音频 appsrc 队列缓冲数、解码队列缓冲数及其媒体时间；`bp` 是音频回压计数。 |
| `A gap i/s/d/p` | 最近一次音频间隔在输入、提交、解码、播放四个阶段的观测值；`max i/p` 是输入和播放阶段的最大间隔。它反映到包间隔/设备停发，不单独证明发生了网络丢包。 |
| `audio output=muted/unmuted` | 当前音量/静音控制状态，只由 mute 控件改变。它与 `state V/A` 的 `PLAYING` 状态不同；`unmuted` 不保证当前已有可听样本。 |
| `audio buffer` | 音频延迟队列当前缓冲量/容量、实际延迟，以及音频回压/设备 sink 丢弃计数。 |
| `A/V cursor input/playout V-A` | 输入层最近视频设备 cursor 减音频设备 cursor，以及最后 Presented 视频 cursor 减音频播放 cursor。正值表示视频领先。无有效时钟时显示 `--`。 |
| `A buffer/drift` | 音频最新输入 cursor 与播放 cursor 的媒体跨度，以及观测到的音频时钟漂移；漂移单位 ppm。 |

### 视频延迟与队列

| Overlay 字段 | 含义 |
| --- | --- |
| `V size` | 当前视频宽高；尚未收到有效配置时为 `unknown`。 |
| `V keyframes count/last/max` | 已收到的关键帧数量、最近关键帧大小、最大关键帧大小，大小单位 KB。 |
| `V keyframe interval last/max` | 最近一次和最大关键帧间隔，单位毫秒；尚未建立间隔窗口时为 `waiting`。 |
| `V latency s>s/s>d/d>p` | `source→submit`、`submit→decode`、`decode→present` 三段最近延迟；缩写中的 `s>s`、`s>d`、`d>p` 分别表示 source-to-submit、submit-to-decode、decode-to-present。 |
| `V latency total` | 三段视频延迟之和。 |
| `V latency p95 decode/present/interval` | 解码调用、Present 调用和 Present 间隔的 p95。 |
| `queue core frames/limit ...KB` | MediaCore 编码帧队列当前帧数/上限及占用字节数。`auto(n)` 表示由流控策略计算出的上限。 |
| `queue app/decoded/ready` | 后端 appsrc、解码后队列、可 Present 队列的深度。 |
| `queue age now/front/span` | 当前队列延迟、队首年龄、队首到队尾的媒体跨度，单位毫秒。 |
| `queue drops queued/late/resync` | 队列丢弃、过晚丢弃和视频重同步次数。 |
| `keyframe request auto/control/fail` | 自动关键帧请求、控制面请求和请求失败次数；末尾可能附带 `inflight`、`pending` 或 `unsupported`。 |
| `backend cfg/eff` | 配置的渲染后端和实际生效后端；启动 probe 失败时实际后端会显示 MF，并在日志/Control Plane 中记录 fallback 原因。 |
| `source V/A` | Axent/NearCast bridge 层最近统计窗口的输入视频/音频速率。 |
| `core input V/A` / `core output V/A` | MediaCore 收到和交付到渲染后端的视频/音频速率。 |
| `stream reopen/close V/A` | 视频/音频流重开次数和关闭次数。 |

## HID

| Overlay 字段 | 含义 |
| --- | --- |
| `hid open/queued` | HID 设备是否打开，以及传输层排队报告数。 |
| `hid errors r/w/drop` | HID 读错误、写错误和被丢弃的 report ID 数。 |
| `hid cleanups/reconnects` | 设备断开清理次数和重连次数。 |
| `plug removals/arrivals ... iface ...` | 设备插拔事件和接口移除/到达事件计数。 |
| `push queue/drop ... recv/deliv` | Axent push 交付队列、丢弃、收到和交付的帧计数。 |
| `relay queue/drop ... pub/read` | relay 队列、丢弃、发布和读取的帧计数；push 模式下通常保持为 0。 |

## AIRPLAY

| Overlay 字段 | 含义 |
| --- | --- |
| `airplay state/port` | AirPlay 服务状态和监听端口；未启用或未监听时分别显示 `disabled`/`----`。 |
| `mdns/pin` | mDNS 服务名和当前 PIN 状态；未准备好时显示 `<pending>`/`----`。 |

HID Gst 与 AirPlay 仍使用各自的渲染/会话路径；这里的 AirPlay 行只表示 AirPlay 服务状态，不表示当前 HID 是否占用视频窗口。

## VERSION

版本区每行一个组件：

- `NearCast`：产品宿主版本。
- `UxPlay`：内置 AirPlay/UxPlay 依赖提交号。
- `Axent`：Axent 子模块提交号。
- `AXTP runtime`：Axent 使用的 AXTP cpp-runtime 提交号。

这些版本字段来自构建时注入的版本宏；详细构建矩阵、插件探测结果、GPU adapter 和 DXGI 预算信息不在 Overlay 中展开，保留在启动日志和 Control Plane 诊断快照中。
