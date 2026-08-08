# HID 传输、渲染与 Overlay 诊断说明

本文记录 NearCast 当前 HID/AXTP 传输、MediaCore 队列、Win32/D3D11 渲染和左上角
stats overlay 的诊断口径。它的目标是让现场测试时能快速回答三个问题：

- 当前 HID report size、源帧率、渲染帧率是否能自适应。
- 左上角 overlay 每个数值代表什么。
- 数值异常到什么程度时，应该优先怀疑哪一层。

最后检查日期：2026-08-01。

## 0. 现场结论表

先看这张表。持续异常通常指同一异常状态保持 3-5 秒以上；单次尖峰一般只是线索。

| 优先看 | 正常表现 | 异常信号 | 优先怀疑位置 |
| --- | --- | --- | --- |
| `present` | 接近 `input/decode`，或接近配置的 FPS cap。 | 持续低于目标 20% 以上；`input/decode` 正常但 `present=0`；窗口有画面但明显卡。 | D3D11 presenter、swap chain、窗口/合成器、GPU present、FPS cap 设置过低。 |
| `input` | 接近发送端帧率，当前 HID 常见 25-30fps。 | 持续为 0、明显抖动、低于发送端很多。 | HID USB 读取、AXTP 重组、MediaCore 调度、发送端上传节奏、USB 调度、HID report backlog。 |
| `decode` | 基本跟随 `input`。 | `input` 正常但 `decode` 低或为 0。 | H.264 SPS/PPS/IDR、Media Foundation 解码器、DXVA/D3D11 device、GPU/CPU 解码压力。 |
| `frames / skip` | `frames` 持续增长；有 FPS cap 时 `skip` 增长是正常的。 | `frames` 停止但 `input/decode` 继续；`--fps-cap 0` 时 `skip` 仍快速增长。 | present/window 失败、FPS limiter 异常、cap 配置不符合预期。 |
| `size` | 首批帧后显示真实分辨率。 | 持续 `unknown`；投屏中频繁跳变。 | SPS 缺失或损坏、解码器初始化、源端分辨率重协商、码流异常。 |
| `keyfrm` | keyframe 数持续增长，大小稳定在可接受范围。 | 3-5 秒没有新 keyframe；最近 I 帧大于约 512KB 需要关注，大于约 1MB 风险很高。 | 发送端 GOP/IDR 策略、keyframe request 未生效、码率过高、HID 带宽压力。 |
| `key ms` | 当前测试常见约 500-2000ms。 | `last/max` 超过 3000-5000ms，尤其同时出现 queue 增长或等待 keyframe。 | 发送端 IDR 太稀、keyframe request 未被响应、码流中断、编码器 GOP 配置。 |
| `max I` | 随分辨率/码率变化，但不应长期过大。 | 持续超过约 512KB；接近或超过 1MB。 | 高码率、复杂画面 I 帧突刺、1024 report size 设备的 HID 带宽压力、解码/present 突刺。 |
| `queue` | current 会波动并回落，max 不反复顶到 limit。 | current 长期超过 limit 的 50% 要关注；超过 80% 或 max 反复到 limit 是异常。 | MediaCore 消费不及输入、解码/渲染慢、render cap 过低、HID burst/backlog。 |
| `latency now/front/span` | 低于当前 flow policy 预算。默认 `maxQueueLatencyMs=500`，`conservative` 和 `realtime` 都使用这个预算触发 catch-up。 | `now` 接近或超过预算；`front>0` 表示最旧帧已经迟到；`span` 持续增长表示队列里已经攒出延迟。 | MediaCore backlog、解码/渲染跟不上、HID burst、render cap 过低、flow policy 太宽。 |
| `drop` | 稳态应为 `0/0 rs 0`，压力恢复时少量增长可接受。 | queue drop、late drop、resync 持续增长。 | 持续过载、队列上限过小、late scheduling、keyframe 缺失、H.264 discontinuity、decoder reset 压力。 |
| `catch` | 稳态为 0，压力下偶发增长可接受。 | 持续增长，且每次 `last` 丢很多帧。 | 机器或链路反复落后；发送码率/分辨率过高；keyframe 太稀；flow policy 对当前硬件太激进。 |
| `slow` | `last` 较低，`n` 不增长。 | `n` 持续增长；`max` 反复超过 50-100ms。 | 解码/GPU/present stall、大 I 帧、CPU 压力、窗口/合成器卡顿、renderer 同步工作太重。 |
| `hid q/drain` | `q` 通常接近 0，`drain=1`。 | `q>=256` 进入 4 次 drain，`q>=1024` 进入 8 次，`q>=2048` 进入 16 次并请求 MediaCore catch-up；持续超过这些阈值是异常。 | USB/HID drain 不够快、PC 调度卡顿、发送端 burst 太大、1024 report size 设备在高码率下积压、transport 线程被饿死。 |
| `av` | 绝对值小且有界。 | 持续超过约 100-200ms 要关注；超过约 500ms 是明显异常。 | 音频路径滞后/丢包、视频 catch-up 未同步音频、缺少音频 chunk、发送端 cursor 不一致、WASAPI buffer 或未来 A/V sync 策略缺口。 |

快速判断规则：

- `input` 先低：优先看发送端、HID USB 读取、AXTP sequence gap、transport queue。
- `input` 正常但 `decode` 低：优先看 H.264 码流、解码器、DXVA/D3D11 device、GPU 解码负载。
- `input/decode` 正常但 `present` 低：优先看 D3D11 present、窗口/合成器、GPU、FPS cap。
- `queue` 和 `latency now/front/span` 一起上升：MediaCore 正在累积延迟，超过预算后应触发 catch-up。
- `catch` 频繁增长：实时恢复机制在工作，但机器或链路仍反复跟不上。
- `slow n` 增长：MediaCore 到 renderer 的同步投递路径耗时过长。
- `hid q` 增长：积压发生在 MediaCore 之前，单纯放大 MediaCore 队列不能解决根因。

## 1. 当前子模块基线

- `third_party/axent`: owns `axtp-cpp-runtime`, `hidapi`, and `IXWebSocket`
  concrete transport dependencies for the HID/AXTP path.
- `third_party/uxplay`: `5adbd94883c3256b77d8e250d356e3eefc7a13b3`

## 2. HID Report Size 自适应

状态：**当前 HID/AXTP 传输设计已满足**。

NearCast 默认传入 `inputReportSize=0` 和 `outputReportSize=0`，表示自动模式。
HID transport 会通过 `HidD_GetPreparsedData` 和 `HidP_GetCaps` 读取 HID descriptor，
然后填充：

- `inputReportSize`
- `outputReportSize`
- `featureReportSize`

设备打开成功后，`HidTransport::open()` 会把探测到的 input/output report size 写入当前
transport options，并在需要时增大 `readBufferSize`。NearCast 会记录协商结果：

```text
HID AXTP report size negotiated reason=initial inputReportSize=4097 outputReportSize=256 readBufferSize=4097 preferredFrameSize=255
```

HID 接收路径会剥掉 report ID，把剩余 payload bytes 作为字节流交给 AXTP。AXTP
`FrameDecoder` 会缓存任意长度的输入字节并解析完整 frame，所以 AXTP frame 边界不需要和
HID report 边界一致。一个 HID report 可以包含半个 frame、一个完整 frame，或者多个 frame
的一部分。

AXTP message 层也支持 fragment/reassembly：

- outbound `MessageFragmenter` 使用 transport 的 `preferredFrameSize`
- inbound `MessageReassembler` 重组多 frame AXTP message
- `AxtpCore::configure()` 应用 `TransportProfile::preferredFrameSize`

重要边界：

- AXTP frame count 当前是 `uint8_t`，所以单个 AXTP message 最多跨 255 个 AXTP frame。
- 当前 media/control 路径够用，因为视频以 stream chunk/access unit 发送，不是一个无限大的 RPC 对象。

实际结论：

- 支持 1024-byte、4096-byte 以及其他 descriptor-advertised HID input report size。
- 接收端不需要对 HID read 固定假设为 1024。
- 如果未来发送端改变 HID descriptor，NearCast 应在下一次 HID open/reopen 时自动适配。

## 3. 源帧率与渲染帧率适配

状态：**当前 HID 视频接收/渲染路径基本满足**。

NearCast 接收 AXTP media payload 中携带 stream cursor 的 video stream chunk。接收路径没有
把源帧率硬编码成 25fps 或 30fps。MediaCore 会把第一帧 video cursor 映射到本地 clock，
再按后续 cursor delta 调度投递。

音频和视频帧都自带设备时钟在采样时刻生成的 `MediaFrame::timestamp_us`，NearCast 将它
原样映射为内部 `sourceTimestampUs`。这不是 wire 上的第二个时间戳字段；MF 和 GStreamer
backend 都以该设备时间作为媒体时间，旧来源没有该内部值时才兼容回退 cursor。音频和
视频时间戳来自同一设备时钟，因此第一版
Gst 适配不依赖 `MediaClockReport`，也不修改 AXTP wire、
registry/spec 或设备固件。

当前行为：

- MediaCore 在队列限制内接收并排队所有 incoming video frames。
- H.264 access unit 会被检查 SPS/PPS/IDR 和 keyframe 状态。
- renderer 解码 H.264 access unit。
- `maxVideoPresentFps` 非零时限制实际 present；首轮稳定性基线使用 `25`，产品默认 `0`
  仍表示 uncapped。
- present limiter 位于 decode 之后、present 之前。
- limiter 使用解码输出 sample time，而不是旧的 input cursor 捕获值。
- keyframe/IDR 会按 media cursor 跟踪，并允许通过 present limiter。

这意味着 source 可以按 25fps、30fps 或其他 cadence 上传，NearCast 仍然能接收和解码，
同时按产品配置选择较低的 render cadence。近期真机测量示例：

```text
input/access-unit fps ~= 30.95
decoded fps          ~= 30.95
present fps          ~= 24.999
```

I 帧保护：

- MediaCore queue overflow 和 late-drop 优先丢 non-keyframe。
- 如果 MediaCore 碰到 keyframe 且没有 non-keyframe 可丢，会重定时基，而不是盲目丢掉 keyframe。
- renderer present limiter 会让 keyframe 通过，即使普通 non-keyframe 会因为 FPS cap 被 skip。

运行时控制：

- HID render cap 默认 `maxVideoPresentFps = 0`，即 uncapped。
- `--hid-fps-cap <0..240>` 可设置启动 cap；旧脚本中的 `--fps-cap` 仍作为兼容别名接受。
- `cast.setRenderFps` 可在运行时动态修改 HID cap。
- `fps=0` 表示 uncapped；接受范围是 `0..240`。
- 修改 cap 会更新 active renderer 并重置 present limiter，不需要重开 HID session、decoder 或窗口。
- receiver 会在 stats overlay 中估算/显示 input FPS，但 `cast.getFlowControlState` 的 `inputFps` / `renderFps` 仍未作为生产字段填充。

实际结论：

- 支持混合源帧率接收。
- 支持按产品定义的 cap 渲染。
- HID 默认 cap 是 uncapped，可通过 `--hid-fps-cap`（兼容别名 `--fps-cap`）或 `cast.setRenderFps` 运行时修改。
- I-frame 在队列调度和 render FPS limiter 两层都有保护。

## 4. 左上角 HID Stats Overlay 字段说明

HID render window 有一个轻量 stats overlay：

- Debug mode 默认显示。
- Product mode 默认隐藏。
- Product/debug 都可以在左上角热区连续点击 8 次切换显示状态。
- overlay 显示 renderer FPS、队列、时延、drop、catch-up、slow delivery 等现场诊断信息。

示例：

```text
present 29.0 fps
input   30.0 fps
decode  29.0 fps
frames  19641  skip 0
size    1920x1080
keyfrm  656  192KB
key ms  968 / 987
max I   349KB
queue  13/auto(122) max 15
lat    q/f/s 394/0/394 ms
drop   0/0 rs 0
catch  0 last 0
slow   1/48 n 0
hid    q 0 drain 1
av     12 ms
--------------------
dev    ok
plug   0/0
iface  0/0
clean  0
hiderr r/w/t/id 0/0/0/0
```

这个样例整体健康：`present/input/decode` 都在 30fps 左右，`queueLatencyMs=394ms`
低于默认实时预算，没有 drop、catch-up、resync，`slow n=0` 表示没有跨过慢投递计数阈值；`av=12ms` 表示当前观测到的音视频 cursor 间隔很小；`plug=0/0`、`clean=0` 表示本次进程内没有 HID 物理热插拔或自动清理。

字段细节：

| 字段 | 含义 | 健康范围 / 异常阈值 | 异常时可能位置 |
| --- | --- | --- | --- |
| `present <fps> fps` | 最近一个 stats interval 内真正 present 到 Win32/D3D11 surface 的帧率。若启用 render cap，会显示 `/ cap <fps>`。 | 接近配置 cap，或 uncapped 时接近 `input/decode`。持续比目标低 20% 以上，或 input/decode 正常但 present 为 0，是异常。 | D3D11 presenter、swap chain、窗口状态、GPU、display present stall、overlay/window composition、render cap。 |
| `input <fps> fps` | MediaCore 投递给 video renderer 的 H.264 access unit 帧率。它已经经过 HID transport、AXTP reassembly 和 MediaCore scheduling。 | 接近 sender cadence。当前 HID 常见 25-30fps。持续为 0、不稳定或明显低于发送端是异常。 | HID USB read、AXTP sequence/reassembly、MediaCore scheduling、发送端上传节奏、USB scheduling、HID report backlog。 |
| `decode <fps> fps` | Media Foundation H.264 decoder 成功输出 sample 的帧率。 | 应基本跟随 `input`。`input` 正常但 `decode` 低或为 0，是异常。 | H.264 SPS/PPS/IDR、码流损坏、Media Foundation decoder、D3D11/DXVA device、GPU/CPU decode pressure。 |
| `frames <n> skip <n>` | `frames` 是累计 present 帧数；`skip` 是 renderer FPS limiter 累计跳过的帧数。有 cap 且 cap 低于 input/decode 时，skip 增长是正常的。 | `frames` 应持续增长。`frames` 停止但 input/decode 继续，或 `--hid-fps-cap 0` 时 skip 仍快速增长，是异常。 | presenter/window 失败、FPS cap、present limiter。 |
| `size <width>x<height>` | 当前 H.264 stream 解码出的分辨率。 | 首批视频帧后应显示真实分辨率。持续 `unknown` 或投屏中频繁变化，是异常。 | SPS 缺失/异常、decoder init、source resolution renegotiation、stream corruption。 |
| `keyfrm <count> <lastKB>KB` | renderer 看到的 keyframe 总数，以及最近一次 keyframe 大小。catch-up/resync 依赖 keyframe。 | count 应按 GOP 节奏增长。3-5 秒没有新 keyframe 要关注。最近 keyframe 大于约 512KB 是压力信号，大于约 1MB 是强风险。 | sender GOP/IDR policy、keyframe request、码率过高、大 I 帧 burst、HID bandwidth。 |
| `key ms <last> / <max>` | keyframe 间隔，单位 ms。左边是最近间隔，右边是当前 renderer session 最大间隔。`waiting` 表示还没观测到完整间隔。 | 当前测试常见 500-2000ms。超过 3000-5000ms，尤其伴随 queue 增长或 waiting keyframe，是异常。 | sender IDR 太稀、keyframe request 未生效、stream interruption、encoder GOP config。 |
| `max I <KB>KB` | 当前 renderer session 观测到的最大 keyframe 大小。 | 与分辨率/码率相关。HID 下持续超过约 512KB 要关注，接近或超过 1MB 可能造成 1024 report size 设备明显卡顿。 | 高码率、复杂画面 I-frame burst、HID/USB throughput、decoder/presenter spikes。 |
| `queue <current>/<limit> max <max>` | MediaCore video queue 帧数。`current` 是当前深度，`limit` 是当前有效帧数 guard，`max` 是本次 MediaCore start 后观测到的最高深度。默认 `maxVideoFrames=0`，overlay 可显示自动派生 guard，例如 `auto(122)`；这个 guard 是内存/异常保护，不是主要延迟预算。 | current 应波动并回落。默认策略下优先看 `latency now/front/span` 是否接近 `maxQueueLatencyMs`。如果显式设置了 `--hid-max-video-frames`，长期超过显式 limit 的 50% 要关注，超过 80% 或 max 反复到 limit 是异常。 | 输入快于消费、decode/present 慢、render cap 过低、HID/report burst。 |
| `latency now/age/front/span <now>/<age>/<front>/<span> ms` | MediaCore timing summary。`now=queueLatencyMs=max(frontLateMs, queueSpanMs)`；`age=frontQueueAgeMs`，表示队首 AU 的 wall-clock 驻留时间；`front=frontLateMs`，表示队首相对 MediaCore clock 迟到多久；`span=queueSpanMs`，表示队列中新旧帧的 media-time 跨度。三者互相独立。 | 默认 `maxQueueLatencyMs=500`，`conservative` 和 `realtime` 使用真实 `front` 迟到触发 catch-up；`age` 单调增大但 `front=0` 时通常表示输入突发、未来帧缓存或 worker/backend 阻塞；`span` 表示缓存覆盖范围。 | MediaCore backlog、decode/render 跟不上、HID burst、render cap 太低、flow policy 太宽。 |
| `drop <queue>/<late> rs <resyncs>` | queue drop、late drop、H.264 resync 次数。queue drop 来自队列压力、catch-up 或 waiting-for-keyframe 清理；late drop 来自帧已明显迟到；`rs` 是围绕 keyframe 的时基/decoder reset。 | 稳态应为 `0/0 rs 0`。catch-up 压力恢复时少量增长可接受。持续增长是异常。 | 持续过载、queue limit 太小、late scheduling、keyframe 缺失、H.264 discontinuity、decoder reset pressure。 |
| `catch <count> last <frames>` | MediaCore catch-up 次数，以及最近一次 catch-up 丢掉的帧数。catch-up 会跳到较新的 keyframe，避免延迟不可恢复。 | 稳态为 0 或只在压力时偶发。频繁增长说明反复超过 `maxQueueLatencyMs`，或 HID backlog 触发了额外 catch-up 请求。 | PC 性能不足、HID report backlog、sender 码率/分辨率过高、keyframe 太稀、flow policy 对当前硬件过激。 |
| `slow <last>/<max> n <count>` | MediaCore 到 renderer 的同步 video delivery 耗时。`last` 是最近一次，`max` 是最大值，`n` 是超过慢阈值的次数。当前慢阈值是 50ms；keyframe 40ms+ 也会写日志。 | `last` 应较低，`n` 应不增长。单次 40-50ms 可能只是大 keyframe。`n` 持续增长或 `max` 反复超过 50-100ms 是异常。 | decoder/GPU stall、D3D11 present stall、大 keyframe、CPU pressure、window/compositor stall、renderer 同步工作太重。 |
| `hid q <reports> drain <passes>` | 可选行。`q` 是 transport 中等待处理的 HID reports；`drain` 是最近 poll cycle 的 adaptive drain pass 数。 | 健康时通常 `q` 接近 0、`drain=1`。`q>=256` 提升到 4 passes，`q>=1024` 提升到 8 passes，`q>=2048` 提升到 16 passes 并请求 MediaCore catch-up。持续超过这些阈值是异常。 | USB/HID drain 不够快、PC 调度 stall、sender burst 太大、1024 report size 设备高码率压力、transport thread starvation。 |
| `av <ms> ms` / `av n/a` | 音频和视频 cursor 都存在时显示 `lastVideoCursor - lastAudioCursor`，单位 ms；尚未同时观测到音频和视频 cursor 时显示 `n/a`。它目前是观测字段，用来直观看当前音视频间隔；HID 尚未实现完整 audio-master sync loop。 | 应保持小且有界。绝对值持续超过 100-200ms 要关注，超过 500ms 是明显异常。持续单向扩大说明音视频时基或消费速度可能在漂移。长期 `n/a` 说明音频或视频至少一路没有进入可观测状态。 | audio path lag/drop、video catch-up 未同步 audio、audio chunk 缺失、sender cursor mismatch、WASAPI buffering、A/V sync 策略缺口。 |
| `--------------------` | 视觉分隔线。上方是渲染/队列/音视频间隔等 flow control 诊断；下方是 HID 传输与设备稳定性诊断。 | 无异常含义。 | 用于避免把媒体流控问题和下位机/USB 稳定性问题混读。 |
| `dev <ok/lost>` | HID 下位机连接状态摘要。`ok` 表示当前 transport 打开；`lost` 表示当前没有打开的 HID transport。 | 挂机测试中应长期 `ok`。投屏中变成 `lost` 是强异常。 | USB 口/线材/供电、下位机固件复位、Windows HID 设备重枚举、transport open/close。 |
| `plug <remove>/<arrival>` | 物理插拔视角的 NA20/NT10 hotplug 次数。NearCast 会把 2 秒内同方向的多个 HID collection 事件合并为一次物理 remove/arrival。 | 挂机测试中应保持 `0/0` 或只在用户主动拔插时变化。一次物理拔插通常应变成 `1/1`。任何非预期增长都说明设备发生过断连、重枚举或热插拔事件。 | USB 断连重连、下位机复位、Hub/线材/供电问题。 |
| `iface <remove>/<arrival>` | Windows HID device-interface/collection 事件次数。NA20 在 Windows 下通常有多个 collection，例如 `Col01` 到 `Col04`，一次物理插拔可能产生 `4/4`。 | 用于底层诊断。一次 NA20 物理插拔看到 `4/4` 通常正常；明显多于或少于预期时要看日志里的 HID path。 | Windows HID 枚举、collection 数变化、驱动/设备重枚举、热插拔消息重复或丢失。 |
| `clean <count>` | 因 remove、read/write error 等原因触发的 HID session cleanup 次数。 | 应保持 0。增长说明 NearCast 曾主动清理并重建 HID 会话，可能对应画面消失、黑屏或短暂中断。 | 设备移除、HID read/write error、transport 异常、自动恢复路径。 |
| `hiderr r/w/t/id <read>/<write>/<timeout>/<reportId>` | HID transport 错误计数。`r/w` 是 read/write error；`t` 是 read timeout；`id` 是 report id 不连续或不符合预期。 | `r/w/id` 稳态应为 0；增长通常意味着真实链路异常。`t` 在无流空闲时可少量出现，但投屏中持续增长要关注。 | USB/HID 链路抖动、下位机响应慢、report size/报告 ID 不匹配、transport thread 被饿死、设备断连前兆。 |

## 5. Product 诊断能力

状态：**部分满足**。

当前 product build 在不启用 debug mode 的情况下，已经会写出多层有用诊断。

Product log 已覆盖：

- HID open options 和协商后的 report size。
- HID read throughput：
  - `hidReadRps`
  - `hidReadBps`
  - `hidAcceptedRps`
  - `hidQueued`
  - dropped report-id rate
  - read/write error rate
  - timeout rate
- AXTP media stream throughput：
  - `axtpVideoChunks/s`
  - `axtpVideoBps`
  - `axtpAudioChunks/s`
  - `seqGaps/s`
  - `unknownChunks/s`
- MediaCore queue 和 timing state：
  - received/delivered video/audio counts
  - queue/late drops
  - H.264 resync count
  - late keyframe rebase count
  - keyframe count
  - last/max keyframe interval
  - last/max keyframe bytes
  - slow delivery count
  - last/max video delivery time
  - queue frames/bytes
  - max queue frames/bytes
  - last video/audio age
  - optional A/V cursor delta
- Audio delay FIFO state：
  - `audioDelayMs`：当前配置的接收端音频播放偏置，单位 ms。
  - `audioDelayBufferedMs` / `audioDelayActualMs`：WASAPI 播放前 NearCast 本地 PCM FIFO 当前实际缓存时长；这就是当前实际生效的音频 delay 观测值。
  - `audioDelayQueueCapMs`：delay FIFO 的安全上限。默认实现为 `audioDelayMs + 1000ms` 的保护上限，超过后会裁掉旧 PCM。
  - `audioDelayTargetMs`：legacy 兼容字段，语义等同于配置的 `audioDelayMs`；新排障优先看 `audioDelayMs`、`audioDelayActualMs` 和 `audioDelayQueueCapMs`。
  - `audioDelayBacklogMs`：超过配置 delay 的额外积压；正常情况下应接近 `0`。
  - `audioDelayMaxObservedBufferedMs`：本次运行中 FIFO 观察到的最高缓存时长。
  - `audioDelayTrimDrops` / `audioDelayTrimmedBytes`：FIFO 超过安全上限后裁掉旧 PCM 的次数和字节数；非零说明音频输出侧曾经写不动或积压过。
  - `audioWasapiOverflowActive` / `audioWasapiOverflowDropsTotal`：WASAPI render buffer 是否正在满，以及累计满 buffer 次数。
- Auto keyframe request result counters。

同一批 MediaCore 诊断也通过 `cast.getFlowControlState` 暴露，包括 queue drops、late drops、
resyncs、keyframe stats、delivery timings、audio delay FIFO、stream chunk counts、sequence gaps 和 unknown chunks。

左上角 stats overlay 中的 `audbuf` 行格式是：

```text
audbuf q <current>/<cap> d <configured>/<actual> +<backlog> trim <trimDrops>
```

例如 `audbuf q 250/1250 d 250/250 +0 trim 0` 表示音频 FIFO 当前缓存约 250ms，安全上限约 1250ms，配置 delay 是 250ms，实际观测 delay 也约 250ms，没有额外积压，也没有触发过裁剪。若 `q` 持续逼近 `cap`、`+<backlog>` 持续增长或 `trim` 增长，应优先检查 WASAPI 输出设备、系统音频 buffer、CPU/GPU 调度和音频线程是否被阻塞。

当前缺口：

- renderer decode FPS / present FPS / present skipped count 还没有进入 product logs；现在主要依赖可视 overlay。
- renderer-level present stalls 还没有作为 product periodic diagnostics 输出。
- `cast.getFlowControlState` 目前返回 `targetRenderFps`，但 `inputFps` 和 `renderFps` 仍是 `null`，虽然 renderer 已能在 overlay 中计算这些值。
- product logs 还没有一条统一低频摘要把以下层级清晰拆开：
  - HID transport slow
  - AXTP stream/sequence abnormal
  - MediaCore queue/late scheduling slow
  - decoder slow
  - present/render slow

推荐后续实现：

1. 给 `MediaRenderHost` 增加 renderer stats snapshot API，覆盖：
   - input access-unit FPS
   - decoded FPS
   - presented FPS
   - present skipped by FPS cap
   - target render FPS
   - first/last present timestamps
   - optional max present call duration
2. 这些计数应独立于可视 overlay 保存，避免 product logs 和 ControlPlane snapshot 依赖 overlay 是否可见。
3. 在低频 `HID runtime stats:` 中增加 renderer stats。
4. 填充 `cast.getFlowControlState` 中剩余 renderer FPS 字段：
   - `inputFps`
   - `renderFps`
   - possibly `presentSkippedFrames`
5. 增加 renderer/decoder 阈值日志：
   - input 持续存在但 decode 长时间没有输出。
   - present call 超过阈值。
   - input FPS 健康但 present FPS 持续低于 target。

## 6. 总结

当前版本已经满足：

- HID report size 自适应。
- AXTP byte/frame/message reassembly。
- 源帧率弹性接收。
- HID render FPS cap 和运行时调整。
- MediaCore 队列、late drop、keyframe 保护和 realtime catch-up。
- 左上角 overlay 的现场流控可观测。

主要剩余工作是 **生产级 renderer-stage 可观测性**：把现在只在可视 overlay 里看到的
renderer FPS/present 统计，沉淀到 product logs 和 ControlPlane 中。

## AirPlay status lines in the HID overlay

When the AirPlay receiver is present, the first two lines of the HID stats
overlay are sourced from the UxPlay `airplay.registrationChanged` event:

```text
airplay ready port 50123
mdns    nearcast-ab12 pin 4837
```

The port is the effective AirPlay service port, and the mDNS value is the name
successfully returned by Bonjour/DNS-SD (not merely the requested name). The PIN
is shown only when a valid four-digit code is currently available locally; it is
`----` while stopped, unavailable, or not authenticated. A failed registration
reports the receiver phase and hides the PIN without changing the AirPlay wire
protocol or ControlPlane redaction rules.

The debug overlay is ordered by diagnostic distance from the user-visible
result: media flow and A/V timing first, HID device/transport health second,
and AirPlay registration last. The sections are separated by a dashed rule;
the HID queue and error/drop counters share one line so hotplug and transport
health remain visible without pushing the AirPlay lines out of the panel.
The media section also reports `stream reopen v/a <video>/<audio> close v/a
<video>/<audio>`. Reopen counts exclude the first successful Opened event;
close counts include every Axent lifecycle Closed event, including a close that
is coalesced with a same-ID replacement before product dispatch.
