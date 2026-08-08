# HID GStreamer 诊断 Overlay 字段说明

本文说明 NearCast HID 诊断 Overlay 当前显示的字段、缩写和统计语义。Overlay 只用于运行时观测，不是控制面板；完整的诊断快照和故障原因仍以日志及 Control Plane 为准。

## 使用方式

- 默认后端为 `gstreamer-d3d11`（编译启用 HID GStreamer 时）；`mf-d3d11` 仍可通过命令行覆盖。
- Overlay 由左上角隐藏热区显示，`--no-overlay` 时不创建。
- 当前目标宽度为 440 个逻辑像素；父窗口较窄时会自动收缩，不越界。
- GStreamer 状态线程约每 500 ms 采集一次 relaxed atomic 快照；Overlay/UI 约每 1 秒格式化和重绘。GStreamer 阶段 FPS 是 500 ms 状态 tick 上的 0.70/0.30 EWMA，source/core V/A 是 Embedded Axent 统计 tick（约 1 秒）的区间速率；MF/legacy renderer 的 `present/input/decode` 则使用 Overlay 自己的最近 5 秒窗口。
- Presented 回调只更新原子计数和固定关联槽，不逐帧触发 UI 重绘，因此不会把 Overlay 刷新带入解码、音频或呈现热路径。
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
snapshot. `state` is the PLL state (`idle`, `acquiring`, `locked`, `rephase`, or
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

`A buffer/drift` 与 `A PLL state/rate/phase` 不是同一个估计量：`buffer` 是
MediaCore 根据最近输入 cursor 和音频播放 cursor 得出的媒体跨度；`drift` 是
MediaCore 的连续性诊断速率估计。GStreamer 实际施加到 sample-count 时间轴的
修正率和相位误差，应看 `A PLL` 行。两行在切换、停发恢复或旧时间轴尚未清空的
一个统计 tick 内暂时不一致是可能的。

### 帧率与 pipeline

| Overlay 字段 | 含义 |
| --- | --- |
| `V FPS src/in/sub/dec/pre` | GStreamer backend 内部从 branch input、appsrc submit、decoded pad、sink pad 到 Presented 的阶段 FPS；bridge/MediaCore 的入口速率另看 `source/core input/core output V/A`。 |
| `A FPS src/in/sub/dec/play` | GStreamer 音频 AU input、appsrc submit、decoded pad、sink pad 的阶段 FPS；`play` 不是声卡驱动确认的听感帧率。 |
| `state V/A` | 视频/音频 GStreamer pipeline 状态，例如 `PLAYING/PLAYING`。这表示 pipeline 状态，不等于设备当前是否有有效音频样本。 |
| `lead` | 本 HID Gst 会话建立的公共 playout 提前量，单位毫秒；播放途中不会移动 anchor。 |
| `A format input/output` | 音频输入采样率到 sink-facing PCM 采样率、声道数和 PCM 格式，例如 `48000>48000 2ch F32LE`。 |
| `frames presented/correlated/dropped` | 视频已 Presented、成功关联到媒体 cursor、sink 丢弃的累计帧数。 |
| `IDR i/s/d/s/p` | IDR 在输入、提交、解码、sink、Presented 五个阶段的累计计数。`i/s/d/s/p` 依次代表 input/submitted/decoded/sink/presented。 |

### 音频缓冲、间隔和输出状态

| Overlay 字段 | 含义 |
| --- | --- |
| `A queue app/dec ... bp=` | 音频 appsrc 队列缓冲数、parser/decoder 前 encoded queue 缓冲数及其媒体时间；`bp` 是音频回压计数。 |
| `A gap i/s/d/p` | 最近一次音频间隔在输入、提交、解码、播放四个阶段的观测值；`max i/p` 是输入和播放阶段的最大间隔。它反映到包间隔/设备停发，不单独证明发生了网络丢包。 |
| `audio output=muted/unmuted` | 当前音量/静音控制状态，只由 mute 控件改变。它与 `state V/A` 的 `PLAYING` 状态不同；`unmuted` 不保证当前已有可听样本。 |
| `A latency total/media` / `A queue delay/target` | 前者是 cursor 媒体跨度及 sink 参数，后者是 audio delay buffer 的实际/目标年龄、回压和 sink drop；两者口径不同。 |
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

### 当前 GStreamer Overlay 的逐行对照

下面是截图中 `==== AUDIO / VIDEO ====` 分区的完整字段顺序。数值是示例，
字段名和斜杠顺序才是稳定的解析依据：

```text
V FPS src/in/sub/dec/pre <vsrc>/<vin>/<vsub>/<vdec>/<vpre>
A FPS src/in/sub/dec/play <asrc>/<ain>/<asub>/<adec>/<aplay>
state V/A <video-state>/<audio-state> lead=<ms>
Gst fence s/h <sessionSerial>/<handoffEpoch>
A format input/output <aacHz>><pcmHz> <channels>ch <format>
frames presented/correlated/dropped <presented>/<correlated>/<sinkDropped>
IDR i/s/d/s/p <input>/<submitted>/<decoded>/<sink>/<presented>
A queue app/dec <appsrcBuffers>/<encodedQueueBuffers> <queueMs>ms bp=<count>
A segment <segmentId>:<action>
A clamp/first <clamps> <cursorUs>/<samples>
A gap i/s/d/p <input>/<submit>/<decode>/<sink> max i/p <inputMax>/<sinkMax>
V size <width>x<height>
V keyframes count/last/max <count>/<lastKB>/<maxKB>KB
V keyframe interval last/max <lastMs>/<maxMs>ms
backend cfg=<configured> eff=<effective> [fb=<reason>]
source V/A <bridgeVideoRate>/<bridgeAudioRate>
core input V/A <videoReceivedRate>/<audioReceivedRate>
core output V/A <videoDeliveredRate>/<audioDeliveredRate>
A/V cursor input/playout V-A <inputDelta>/<playoutDelta>
A buffer/drift <bufferedMs>/<driftPpm>
A PLL state/rate/phase <state>/<correctionPpm>/<phaseMs>
A PLL gap=<reason> q=<core>/<feeder>/<appsrc>/<gst>
A PLL catch=<episodes>/<droppedAu>
audio output=<muted|unmuted> target=<audioDelayMs>ms
A latency core/feeder/appsrc/gst <core>/<feeder>/<appsrc>/<gst>ms
A latency total/media <audioBufferedMs>ms sink <bufferTime>/<latencyTime>ms
A queue delay/target <actual>/<target>ms bp/drop=<backpressure>/<sinkDropped>
V latency s>s/s>d/d>p <sourceSubmit>/<submitDecode>/<decodePresent>ms
V latency total <sum>ms
V latency p95 decode/present/interval <decodeP95>/<presentP95>/<intervalP95>ms
queue core frames/limit <current>/<limit> <bytes>KB
queue app/decoded/ready <appsrc>/<decoded>/<presentReady>
queue age now/front/span <now>/<front>/<span>ms
queue drops queued/late/resync <queued>/<late>/<resync>
keyframe request auto/control/fail <auto>/<control>/<fail>
stream reopen/close V=<videoReopen>/<audioReopen> close=<videoClose>/<audioClose>
```

| 行 | 字段逐项解释 | 读数时的注意事项 |
|---|---|---|
| `V FPS src/in/sub/dec/pre` | `src` 是 Gst 视频 renderer 接受并进入 branch FIFO 的 AU 速率；`in` 是同一 backend 的输入计数映射；`sub` 是成功推入 `appsrc` 的速率；`dec` 是 decoded pad buffer 速率；`pre` 是最后 Presented 速率。Gst 路径的 `pre` 与 `sink`/correlation 计数来自独立回调。 | 这是阶段速率，不是累计帧数。持续 `src/in` 正常而 `sub/dec/pre` 下降，分别优先查 branch 回压、parser/decoder、sink/present。`cap=` 若出现，只是 sink throttle 上限。 |
| `A FPS src/in/sub/dec/play` | 音频 AU 输入、提交到 appsrc、解码 pad、sink pad 的速率；`play` 不是声卡驱动返回的“听感确认”，而是 sink 接收 buffer 的速率。 | `PLAYING` 但 `play=0` 仍可能无声；需要同时看 `audio output`、sink dropped、队列和最后 packet age。 |
| `state V/A ... lead=` | 两个 Gst pipeline 的当前状态，可能是 `NULL/READY/PAUSED/PLAYING`，切换中可能显示 `PLAYING->PAUSED` 等 pending 状态；`lead` 是本 session 的公共 playout delay。 | pipeline `PLAYING` 只表示状态机已运行，不代表已经收到首个可解码 AU。`lead` 不是音频额外 delay，也不会在播放途中移动 anchor。 |
| `Gst fence s/h` | `s`=`sessionSerial`，`h`=`handoffEpoch`。提交、control、bus、pad、present 事件必须同时匹配这两个值。 | 这是代际隔离 fence，不是 FPS 或重建次数。 |
| `A format input/output` | `input` 是 AAC 输入采样率；`output` 是 sink-facing PCM 采样率；随后是声道数和格式（如 `F32LE`）。`>` 表示转换方向。 | 48 kHz→48 kHz 是当前 HID 合同的正常结果；出现 44.1/48 只说明发生了格式转换，不能单凭这一行判断噼啪声根因。 |
| `frames presented/correlated/dropped` | `presented` 是视频已到 Presented 回调的累计帧；`correlated` 是能关联回 source cursor 的 Presented 帧；`dropped` 只取 Gst sink 的 dropped 统计。 | correlation 槽被淘汰不会被重复算成渲染丢帧，因此 `correlated` 可能小于 `presented`，不等于画面一定丢帧。 |
| `IDR i/s/d/s/p` | 五个累计计数依次是 input、submitted、decoded、sink、presented 的 IDR 数。 | `i/s/d/s/p` 中第二个 `s` 是 sink，不是 submitted；只有安全 IDR 才能结束视频 recovery，不能只看 advisory keyframe 标志。 |
| `A queue app/dec ... bp=` | `app` 是 appsrc 当前 buffer 数；`dec` 是紧邻 parser/decoder 前的 encoded queue buffer 数（名称沿用旧 overlay，不代表已经解码的 PCM）；随后是该 queue 的媒体时间；`bp` 是 audio branch 回压累计次数。 | `0/0` 只说明这两个 Gst 队列当前为空，不能排除 MediaCore、音频 delay buffer 或 sink 内还有延迟。 |
| `A segment ...`、`A clamp/first ...` | `segmentId` 是当前 sample-count 音频 segment；`action` 是最近一次 `continue-pll/new-segment/flush-segment/reset-branch`；`clamp` 是为保持 PTS 单调而钳制的次数；`cursorUs/samples` 是该 segment 首 AU 的设备 cursor（µs）和实际 AAC 样本数。 | `clamp` 增长说明重锚目标落后已提交音频；偶发一次可接受，持续增长表示交接/停发恢复或队列清理仍在制造旧目标。 |
| `A gap i/s/d/p ... max i/p` | 最近一次 AU 在 input、submit、decode、sink 四阶段之间的到达间隔，及 input/sink 阶段观测到的最大间隔。 | 它是间隔观测，不是丢包结论。NT10 无音频时可能完全不发包；必须结合 seq、cursor、queue age 和 `A PLL gap` 分类判断。 |
| `V size`、`V keyframes ...`、`V keyframe interval ...` | 分别是协商后视频尺寸；关键帧累计数量/最近大小/最大大小（KB）；最近和最大关键帧间隔（ms）。 | `unknown`/`waiting` 表示尚未收到有效配置或尚未形成两个关键帧样本，不等于解码失败。 |
| `backend cfg/eff` | `cfg` 是 CLI/配置选择；`eff` 是实际激活的 backend；`fb` 是启动 fallback 的短原因。 | 播放中的 Gst fatal 不在原会话热切 MF；下一 HID session 重新按配置选择，只有新 session probe/build 失败才回退 MF。 |
| `source/core input/core output V/A` | `source` 是 bridge 层视频/音频计数；`core input` 是 MediaCore `videoReceived/audioReceived`；`core output` 是交付 backend 的 `videoDelivered/audioDelivered`。 | 三行按最近一次 Embedded stats tick 的 elapsed time 计算，不是 Gst 500 ms EWMA；用来判断丢失发生在 bridge、MediaCore ingress 还是 renderer 出口。 |
| `A/V cursor input/playout V-A` | `input`=`最近视频输入 cursor - 最近音频输入 cursor`；`playout`=`最后 Presented 视频 cursor - 音频播放 cursor`。正值统一表示视频领先，负值表示视频落后；无有效时钟显示 `--`。 | 例如 `-38ms/889ms` 表示输入层视频落后音频 38 ms，但播放层视频 cursor 领先音频播放 cursor 889 ms；这通常应优先检查音频旧数据/播放 cursor，而不是只调公共 lead。 |
| `A buffer/drift` | `buffer` 是 `最新音频输入 cursor - 音频播放 cursor` 的媒体跨度；`drift` 是 MediaCore 旧连续性时间轴的诊断漂移（ppm）。 | 它不是当前 PLL 的 `rate`。例如 buffer 接近或超过 500 ms 时，说明已超过追赶预算；应结合 `A PLL catch`、四级 queue 和 sink stats 判断是否触发清理。 |
| `A PLL state/rate/phase` | `state`=`idle/acquiring/locked/rephase/catchup`；`rate` 是实际施加到 audio duration/sample timeline 的有界修正 ppm；`phase` 是设备 cursor 目标与 sample-count timeline 的滤波相位误差 ms。 | 普通连续包只在这里缓慢修正；SourceSilenceResume、SequenceLoss、CursorHardJump 和 backlog recovery 会切 segment/清积分，不把静音间隔伪装成样本。 |
| `A PLL gap=... q=...` | `gap` 是最近分类（`continuous/source-silence-resume/sequence-loss/host-backlog/cursor-hard-jump/stream-restart`）；`q` 依次是 MediaCore core、audio feeder、appsrc、Gst encoded queue 的估计媒体时间（ms）。 | `arrival-gap` 单独不会 reset；`q` 全为 0 但 `A buffer` 很大，说明延迟可能在 cursor 语义、sink/device 或其他层，而不是这四个队列。 |
| `A PLL catch=e/d` | `e` 是 catch-up episode 次数；`d` 是因超过 500 ms wall-clock age 而丢弃的 AAC AU 数。 | 持续增长表示主机曾追赶旧音频；一次交接后的增长可能是预期的，反复增长则需查 handoff fence、MediaCore lock 和 ingress age。 |
| `audio output/muted target=` | `muted/unmuted` 是当前 volume/sink mute 状态；`target` 是可配置的 audio delay（ms），不是公共 session `lead`。 | `unmuted target=0ms` 仍可能没有声音，因为 sink 可能没有有效 AU、设备 endpoint 无数据或处于 rephase。 |
| `A latency core/feeder/appsrc/gst` | 四级队列/缓冲的当前媒体时间：MediaCore ingress、renderer feeder FIFO、Gst appsrc、parser 前 encoded queue。 | 这是队列 residence 的快照，不应简单相加为总延迟；超过 500 ms 的权威 catch-up 判断还要参考音频 cursor backlog。 |
| `A latency total/media ... sink ...` | `total/media` 是 cursor 计算出的端到端音频媒体跨度；`sink` 两个值是 sink 的 `buffer-time/latency-time` 属性（µs 转 ms），属于 sink 配置/报告值，不等于声卡实际听感延迟。 | 例如 `959ms sink 200/10ms` 表示媒体 backlog 已接近 1 s，而 sink 参数本身只有 200/10 ms；问题不应归因于 sink 参数 alone。 |
| `A queue delay/target ... bp/drop` | `delay` 是音频 delay buffer 当前实际年龄；`target` 是配置目标；`bp` 是 audio backpressure；`drop` 是 sink dropped 累计。 | `delay` 与 `A latency total/media` 口径不同，前者是 delay buffer，后者是 cursor 媒体跨度。 |
| `V latency s>s/s>d/d>p`、`total`、`p95` | 三段分别是 source→submit、submit→decode、decode→present 的最近延迟；`total` 为三段之和；`p95` 分别是 decode 调用、present 调用、present interval 的 95 分位。 | 这是视频路径时延，不是音频 buffer 长度。`p95 interval` 高说明播放不均匀；`s>d` 高说明 decoder/backpressure；`d>p` 高说明 sink/present/GPU。 |
| `queue core/app/decoded/ready` 与 `queue age ...` | `core` 是 MediaCore 编码帧数/有效 limit/字节数；`app/decoded/ready` 是 appsrc、decoded queue、可 Present queue 深度；`now/front/span` 是当前总队列年龄、队首年龄、首尾媒体跨度。 | 视频追赶重点看 `front/span` 和 `late/resync`，不只看 `current frames`。 |
| `queue drops ...`、`keyframe request ...`、`stream reopen/close ...` | 分别是 queued/late/resync 累计；自动/控制面/失败的 keyframe 请求及 pending/inflight 状态；视频/音频重开次数和关闭次数。 | drop/resync 持续增长说明视频 recovery 正在工作；reopen/close 同时增长说明生命周期或 handoff 频繁，不是正常帧率波动。 |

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

## 现场读数优先级

遇到“画面正常但声音追赶/无声”时，按下面顺序读数，避免把不同层的数值混为一个延迟：

1. 先看 `audio output`、`state V/A` 和 `A FPS ... play`：确认不是 mute、pipeline 未运行或 sink 没有消费。
2. 再看 `A/V cursor input/playout V-A`：输入差小而 playout 差很大，优先怀疑旧音频积压、handoff 后的播放 cursor 或音频 branch 恢复边界。
3. 看 `A buffer/drift` 与 `A latency total/media`：`buffer` 接近/超过 500 ms 表示已经超过音频追赶预算；这不是把 `A latency core/feeder/appsrc/gst` 四项相加得到的值。
4. 看 `A PLL gap/q/catch`、`A segment` 和 `A clamp/first`：确认是普通连续 PLL、SourceSilenceResume、sequence loss、host backlog 还是 hard cursor jump；`catch` 或 `clamp` 持续增加表示恢复正在反复发生。
5. 画面卡顿时再看 `V FPS`、`V latency p95`、`queue age`、`queue drops` 和 `keyframe request`，区分 decoder/sink 延迟、队列积压和 IDR recovery；不要用音频的 `A buffer` 直接推断视频队列长度。

例如截图中的 `A/V cursor input/playout V-A -38ms/889ms` 与
`A buffer/drift 959ms/191ppm`，表示输入阶段并没有 889 ms 的视频领先，
而是播放阶段音频 cursor 已落后约 889 ms，同时音频媒体跨度接近 1 秒；应先
排查 handoff/旧音频追播和 catch-up，而不是直接把公共 `lead` 再调大。
