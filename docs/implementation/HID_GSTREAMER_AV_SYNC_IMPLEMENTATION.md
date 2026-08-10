# HID GStreamer 音视频同步、播放、追赶与切换实现说明

本文是 implementation 文档，描述当前代码实际如何处理 HID GStreamer 的音视频数据、时间戳、队列、恢复和 AirPlay/HID 切换。架构边界和设计原则见：

- [`docs/architecture/HID_GSTREAMER_LONG_TERM_AV_SYNC.md`](../architecture/HID_GSTREAMER_LONG_TERM_AV_SYNC.md)
- [`docs/architecture/LAYER_BOUNDARIES.md`](../architecture/LAYER_BOUNDARIES.md)

本文不定义 AXTP wire、设备固件或 AirPlay renderer 的行为；文中的 cursor、seqId、generation 和 timestamp 都是 NearCast 从现有 Axent contract 转换后的内部输入。

## 0. 如何按源码阅读这份说明

这不是“应该如何设计”的架构文档，而是当前实现的执行说明。阅读一个媒体包时，建议沿着下面的顺序在源码中定位：

| 执行阶段 | 当前源码入口 | 需要关注的状态 |
|---|---|---|
| callback 接收与 source arbitration | `src/sources/EmbeddedAxentSource.cpp`：`QueueMediaPayloadFromCallback`、`PushMediaPayload`、`AuthorizeMediaPayload` | `session`、stream key、产品 `handoffEpoch_`、旧 payload 丢弃 |
| MediaCore 入队与生命周期 | `src/media/MediaCore.cpp`：`openStream`、`pushFrame`、audio/video worker、`beginBackendBoundary` | `audioLifecycleEpoch`、`backendBoundarySerial`、ingress host age、`WouldBlock` |
| backend admission 与相位映射 | `src/media/gstreamer/GStreamerSplitBackend.cpp`：`ensureSessionPhase`、`resetSessionPhase`、`submit` | `sessionSerial`、Gst `handoffEpoch`、唯一 `sessionPhaseClock` |
| 视频分支 | `GStreamerSplitBackend.cpp`：`HidGstVideoRenderer::push`、`applyBoundaryReset` | AU→buffer、PTS、IDR fence、decoded/present correlation |
| 音频分支 | `GStreamerSplitBackend.cpp`：`HidGstAudioRenderer::push`、`HidGstAudioClockDiscipline` | gap 分类、segment、sample-count PTS、PLL、catch-up |
| 统计与 Overlay | `MediaCore.cpp` snapshot、`EmbeddedAxentSource.cpp` stats/overlay 汇总 | 500 ms 快照、1 s 汇总、5 s FPS 窗口 |

源码中的函数名可能随重构移动，但责任边界不变：callback 不创建 Gst 对象，MediaCore 不生成 Gst 音频 PTS，renderer 不执行产品 source arbitration。

### 0.1 一次媒体包的实际控制流

```mermaid
sequenceDiagram
    participant D as Axent callback
    participant S as EmbeddedAxentSource
    participant M as MediaCore
    participant B as GStreamerAvBackend
    participant R as Audio/Video renderer
    participant G as Gst control thread

    D->>S: copy payload + cursor/seq/generation
    S->>S: authorize source and dual product fence
    alt AirPlay is active and HID takes over
        S->>S: advance handoffEpoch; drop old audio
        S-->>D: return without blocking on teardown
    else current HID epoch
        S->>M: openStream/pushFrame
        M->>M: check lifecycle/boundary fence and ingress age
        M->>B: submit AU
        B->>B: check sessionSerial + handoffEpoch
        B->>B: ensure session phase before FIFO admission
        B->>R: enqueue branch-owned item
        R->>G: create buffer, set PTS, push appsrc
        G-->>R: decode/present or bus event
    end
```

### 0.2 实现状态标记

- **已实现**：当前工作区已有的 split A/V、session phase map、音频 sample-count PTS/PLL、branch recovery、MediaCore backlog catch-up、AirPlay→HID 异步 handoff 和双 fence。
- **由自动化验证**：phase/gap/fence/backpressure 相关单元测试、Gst/AirPlay 四种构建组合和 CTest。
- **仍需真机确认**：AirPlay→HID 长 teardown、音频停发恢复、热插拔后的首声/首帧、长时间 A/V 漂移和各显卡 adapter 组合。

后续代码修改应先在本表和对应章节中标明影响的状态与不变量，再修改实现；这样可以避免再次通过单独调播放延迟或 PLL 参数来掩盖交接边界问题。

## 1. 实现对象和线程模型

HID Gst 路径由四层协作：

| 层 | 主要实现 | 所在线程 | 负责内容 |
|---|---|---|---|
| 产品 source | `EmbeddedAxentSource.cpp/.h` | Axent callback、MediaLoop、stats thread、handoff worker | source arbitration、AirPlay 抢占、handoff epoch、旧媒体丢弃、生命周期事件 |
| MediaCore | `MediaCore.cpp/.h` | video worker、audio worker、控制线程 | stream key/generation、AU ingress、队列预算、sequence 诊断、boundary serial、回压处理 |
| backend facade | `GStreamerSplitBackend.cpp`、`GStreamerAvBackend.h` | 调用线程 + backend event thread | session serial、handoff fence、唯一 phase map、A/V branch 创建和公共接口 |
| split renderer | `HidGstVideoRenderer`、`HidGstAudioRenderer` | 各自独立的 control/feeder thread | Gst object、GMainContext/bus、FIFO、appsrc push、PTS、branch recovery、sink 诊断 |

两个 renderer 不共享控制队列，也不互相等待。它们只共享：

1. 一个 `GstSystemClock`；
2. 一个只读 `sessionPhaseClock`；
3. `sessionSerial + handoffEpoch` 双 fence。

视频队列、音频队列、audio PLL、视频 IDR recovery 都是 branch-local 状态。音频 recovery 不暂停视频，视频 recovery 不重置音频 segment。

## 2. 从设备回调到 Gst 的完整调用链

```text
Axent media callback
  → EmbeddedAxentSource::QueueMediaPayloadFromCallback
  → EmbeddedAxentSource::PushMediaPayload
  → AuthorizeMediaPayload
  → MediaCore::openStream / pushFrame / closeStream
  → MediaCore audioWorker 或 videoWorker
  → MediaRenderHost::submitAudio/submitVideo
  → GStreamerAvBackend::Impl::submit
  → HidGstAudioRenderer::submit 或 HidGstVideoRenderer::submit
  → branch FIFO
  → branch control thread::push
  → appsrc
  → decoder/parser/sink
```

回调线程不创建 Gst object、不查询 Gst property、不格式化诊断日志，也不等待 WASAPI 或 D3D11。回调只复制必要的 AU 和生命周期信息，并在产品 handoff draining 状态下尽早丢弃媒体。

## 3. 会话启动、stream open 和 fence

### 3.1 后端启动

`GStreamerAvBackend::Impl::start()` 的顺序是：

1. 停止上一 bundle，确保旧 renderer thread 已 join；
2. 保存 `AvBackendOptions` 和 pipeline epoch；
3. 初始化 `sessionSerial=1`、`handoffEpoch=1`；
4. reset `sessionPhaseClock`，但此时不建立 anchor；
5. 初始化并取得共享 `GstSystemClock`；
6. 先启动 video renderer，再启动 audio renderer；
7. 任一 probe/build/state 失败，销毁整个 Gst bundle，并由上层在新 session 启动阶段回退 MF；
8. 两个 branch 都 ready 后才将 `runningFlag` 置为 true。

播放过程中出现 Gst fatal 时不会把当前 pipeline 热切到 MF。fatal 通过 backend event 结束当前 HID session，由 NearCast 创建新 session；新 session 再按 CLI 配置选择 Gst，只有新 session 的 Gst 启动 probe/build 失败才走 MF fallback。

### 3.2 stream open

`GStreamerAvBackend::Impl::openStream()` 在 `lifecycleMutex` 内检查当前 video/audio key：

- 当前没有活动 stream，或 sessionId 改变：递增 `sessionSerial`，递增 `handoffEpoch`，reset session phase map，并向两个 branch 排入 `SessionReset`；
- 只打开音频：只更新 audio key，不把“视频已启动”转换成 audio delay=0；
- 只打开视频：同样允许视频先到，首个有效视频 AU 建立 session phase map；
- descriptor 进入 branch 后，branch 记录 admission 的 `sessionSerial + handoffEpoch`。

旧 callback 即使 stream key 相同，只要双 fence 不一致也会得到 `Stale`，不能进入新 FIFO。

### 3.3 phase map admission

phase map 不在 facade 收到 submit 时提前建立，而是在对应 renderer 的 `submit()` 内完成：

1. 持有 branch queue mutex；
2. 检查 stream key、admission serial、admission handoff epoch 和 owner 当前 fence；
3. 只有 admission 成功后才调用 `ensureSessionPhase(sourceUs, expectedSerial, expectedHandoff)`；
4. phase map anchor 前后再次检查 fence；
5. phase map 建立成功后才将 AU 放入 branch FIFO。

这样可以避免旧 AU 在 boundary 已经推进后使用新 serial 的 mapper 污染新会话首个 anchor。

## 4. Session phase map 和 branch PTS

`HidGstSessionClock` 是唯一的 session-level device phase mapper。它保存：

```text
sessionSerial
sourceAnchorUs
targetAnchorClockNs
playoutDelayNs
anchored
```

首个有效 AU 建立映射：

```text
sourceAnchorUs      = first valid device cursor
targetAnchorClockNs = GstSystemClock.now + playoutDelayMs
deviceTargetNs      = targetAnchorClockNs
                      + (cursorUs - sourceAnchorUs) * 1000
```

映射只在以下情况 reset：

- 新的产品 session；
- AirPlay→HID handoff boundary；
- 当前 stream 全部关闭后重新建立 session。

以下操作不能 reset session phase map：

- 普通 packet jitter；
- 20–30 ppm 漂移；
- 音频 SourceSilenceResume；
- 音频 branch recovery；
- 视频等待 IDR；
- audio backlog catch-up。

每个 pipeline 有自己的 `base-time`：

```text
videoPts = deviceTargetNs - videoPipelineBaseTime
audioCandidateTarget = deviceTargetNs
                         → HidGstAudioClockDiscipline segment PTS
                         → audioPipelineBaseTime
```

因此两个 branch 使用同一个绝对媒体相位，但不会把一个 branch 的 running-time、queue 或 sink 状态当作另一个 branch 的 master。

## 5. 视频播放实现

### 5.1 视频 pipeline

视频 pipeline 在 `HidGstVideoRenderer::buildPipeline()` 所属 control thread 创建：

```text
appsrc
  → queue (bounded, non-leaky)
  → h264parse
  → d3d11h264dec
  → video/x-raw(memory:D3D11Memory)
  → d3d11convert
  → d3d11videosink
```

启动阶段执行 decoder/convert/sink adapter LUID 和 D3D11Memory 能力探测。adapter mismatch 或不能协商 D3D11Memory 时，Gst bundle 启动失败；这些探测不进入视频热路径。

sink 的关键行为：

- `sync=true`；
- `qos=false`；
- `max-lateness=-1`；
- 默认 `throttle-time=0`；
- `cast.setRenderFps(0)` 设置 `throttle-time=0`；
- 非零 FPS 设置 `GST_SECOND / fps`；
- 不使用 `identity`、`videorate`、pad-drop 限帧；
- 绑定已有 HID HWND，不创建窗口、不处理 navigation/fullscreen。

### 5.2 video renderer submit/push

`HidGstVideoRenderer::submit()`：

1. 校验 renderer running、stream key 和双 fence；
2. 确认当前 AU 是完整编码单元；
3. 在 FIFO admission 前确保 session phase；
4. 检查最多 4 个完整 AU、8 MiB 的 bounded queue；
5. 满时返回 `WouldBlock`，不主动丢编码 IDR；
6. 记录 input/backpressure/queue age 统计。

control thread 的 `push()`：

1. 再次检查 submission fence 和 applied branch key；
2. 读取 source cursor 并通过 session phase map 得到绝对目标；
3. 检查 backward clock regression；超过 2 秒的时钟域违规触发当前 Gst session fatal；
4. 轻微 timestamp 回退只钳制到上一 PTS 后面；
5. 创建一个 GstBuffer，对应一个完整 AU；
6. 设置 `PTS=target-base-time`、`DTS=PTS`、duration；
7. 只有 MediaCore 已确认的安全 IDR/显式 discontinuity 才设置 `DISCONT`；
8. fence 仍有效时调用 `gst_app_src_push_buffer()`。

### 5.3 视频回压与追赶

视频 `WouldBlock` 是 backpressure，不是 decode failure。MediaCore video worker 将同一 frame 放回 FIFO 头部，保持完整 AU 和 IDR，避免重复扫描或重复发起 recovery。

如果视频 queue/front lateness 达到现有 recovery policy：

1. 进入 `AwaitingIdrSoft/Hard`；
2. 向设备发送安全 IDR 请求；
3. 只从同一 generation 的完整 SPS/PPS/IDR AU 中选择恢复点；
4. 在真正选中的安全 IDR 上设置 `DISCONT`；
5. IDR 被 backend 接受后进入 cooldown；
6. 不因为音频 backlog 或 audio recovery 暂停视频 worker。

## 6. 音频播放实现

### 6.1 音频 pipeline

音频 pipeline 在 `HidGstAudioRenderer` control thread 创建：

```text
appsrc
  → queue (bounded, non-leaky)
  → aacparse
  → probed AAC decoder
  → audioconvert
  → audioresample
  → audio/x-raw, F32LE, 48000 Hz, stereo
  → volume
  → wasapi2sink
```

没有 `wasapi2sink` 时使用 `wasapisink` 兼容回退。sink 要求：

- `provide-clock=false`；
- `sync=true`；
- `slave-method=resample`。

启动 probe 会检查上述 properties；不支持 `slave-method` 时整个 Gst bundle 启动失败，不在播放途中切换 MF。

音频队列上限由 `AudioLatencyPolicy` 和 Gst branch 常量共同约束：

- MediaCore Gst ingress 目标 300 ms；
- audio feeder/appsrc/Gst encoded queue 目标约 300–350 ms；
- 总 backlog 超过 500 ms 才允许 catch-up；
- recovery 冷却间隔为 1 s。

MediaCore 的 Gst ingress queue budget 使用最老 AU 的主机等待年龄，不使用跨 NT10 静音间隔的 cursor 差伪造媒体时长。Gst PTS 仍只由 renderer 解析真实 sample count。

### 6.2 音频 segment 状态

当前没有第二套 `AudioSegment` 类型。`HidGstAudioClockDiscipline` 已经承担 segment/PLL 唯一所有者，主要状态为：

```text
sampleRate
anchorCursorUs
anchorTargetNs
cumulativeSamples
lastSeqId
lastCursorUs
lastArrivalNs
nextTargetExactNs
filteredPhaseErrorNs
estimatedRatePpm
appliedRatePpm
rateWindow
```

每个 AU 先解析 ADTS/LOAS sample count，再创建 `HidGstAudioClockObservation`：

```text
seqId
cursorUs
samples
arrivalNs
deviceTargetNs
liveTargetNs
clockNowNs
queueAgeMs
sampleRate
explicitDiscontinuity
```

`observe()` 同时产生 observation 结果和 recovery action，但不直接触碰 Gst object。renderer 根据 decision 决定是否 flush、rephase、设置 DISCONT 和生成 buffer。

### 6.3 连续 AU 的 PTS

连续状态只累积本次实际收到的 AU：

```text
nominalDurationNs = samplesInChunk * 1e9 / sampleRate
correctedDuration  = nominalDurationNs * (1 + appliedRatePpm / 1e6)
nextTargetExactNs += correctedDuration
bufferPts          = round(previous nextTargetExactNs)
```

使用 `long double nextTargetExactNs` 保留包间余数，避免每包整数除法造成长期漂移。绝不使用 `seqDelta * 1024` 补齐设备没有发送的静音区间。

提交前还检查：

```text
if candidatePts < lastAbsoluteEndNs:
    candidatePts = lastAbsoluteEndNs
    clamp nextTargetExactNs to candidatePts + duration
    set audioPtsMonotonicClamps++
```

mute 只修改 `volume` 和 sink mute 属性；不停止 appsrc、parser、clock 或 sample timeline。

## 7. 音频 gap 分类和动作

### 7.1 分类规则

`HidGstAudioClockDiscipline::classify()` 使用 seq、cursor、arrival 和 queue age 联合判断：

| gap | 识别条件 | 动作 |
|---|---|---|
| `Continuous` | `seqDelta=1`，cursor 与上一 AU cadence 接近，arrival 正常 | 生成连续 PTS，更新 PLL |
| `SourceSilenceResume` | `seqDelta=1`，arrival gap ≥100 ms，cursor 前进与 arrival gap 同步 | 清理旧 audio timeline/PTS bookkeeping，按 branch-local target 建立新 segment，首 AU DISCONT；不向 Gst audio/video pipeline 发送 flush |
| `SequenceLoss` | `seqDelta>1` | 音频 segment flush/rephase，记录缺包，不重建视频 |
| `HostBacklog` | seq/cursor 基本连续但 host queue age 上升 | backlog 未超 500 ms 时只观测；超过预算时 catch-up |
| `CursorHardJump` | cursor 回退超过 100 ms，或与 arrival gap 不一致的前跳超过约 2 s | 音频 branch flush，清理旧 FIFO，重新 anchor |
| `StreamRestart` | 显式 discontinuity 或 stream reopen | 音频 branch reset，建立新 segment |

`arrival-gap` 不能单独触发 reset。`seqId` 也不能表示静音时长，因为 NT10 无音频时可能不发包且 seqId 不累积。

### 7.2 SourceSilenceResume

恢复 AU 的处理顺序：

1. 结束当前 segment；
2. 清理 audio feeder 中不晚于恢复 cursor 的历史 AU，不 flush audio appsrc/encoded queue；
3. 清除旧的 `lastAbsoluteEndNs`、PTS 终点和 phase filter；
4. 使用恢复 AU 的 cursor 建立 branch-local anchor，目标为当前 Gst clock + 配置的 playout lead（当前默认 300ms）；不再保留旧 session mapper 的未来 phase debt；
5. 保留历史 rate estimate，但把 applied correction 重置为该长期 estimate；静音 gap 不进入 PLL 样本；
6. `cumulativeSamples=0`，后续只累计实际收到的 AAC AU sample count；
7. 恢复 AU 设置 `DISCONT`；
8. 视频 pipeline 保持 PLAYING。

这条路径不补齐静音期的 AAC，也不把静音期变成数秒未来 PTS。

### 7.3 SequenceLoss、hard jump 和 stream restart

这些动作只影响音频 branch：

- 清理音频 feeder FIFO；
- 必要时 appsrc/parser/sink flush 或 `NULL → READY → PLAYING`；
- 清空当前 segment 相位积分；
- 下一有效 AU 设置 DISCONT；
- 复用当前 session phase map，不重置视频时间轴。

如果是真实 sink error、device invalidation 或 CLOCK_LOST，audio renderer 只重建音频 branch。视频 branch 继续运行；若 Gst bundle 级别 fatal，则结束当前 HID session，交给 NearCast 重连。

## 8. PLL 实现

PLL 只在 `Continuous` 且没有 backlog 的 segment 内运行。

### 8.1 相位滤波

每个连续 AU 计算：

```text
rawPhaseErrorNs = deviceTargetNs - nextTargetExactNs
alpha = 1 - exp(-deltaSeconds / 30)
filteredPhaseErrorNs += alpha *
    (rawPhaseErrorNs - filteredPhaseErrorNs)
```

### 8.2 速率估计

`rateWindow` 保存最近 5 分钟连续观测，至少经过 30 秒才允许速率估计：

```text
rawRatePpm = (cursorElapsedNs / sampleTimelineElapsedNs - 1) * 1e6
estimatedRatePpm = EWMA(rawRatePpm, timeConstant=60s)
```

估计值限制在 ±200 ppm。sequence gap、source silence、hard jump、backlog 和 stream restart 会清空当前观测窗口。

### 8.3 应用速率

相位恢复项：

```text
phaseRecoveryPpm = filteredPhaseErrorNs / (300s)
targetRatePpm = clamp(
    estimatedRatePpm + phaseRecoveryPpm,
    -200, +200)
```

`appliedRatePpm` 每秒最多变化 2 ppm。因此一个 AU 不会产生可听见的跳速，也不会通过 PTS 突跳追赶历史数据。

## 9. MediaCore 队列与 backlog catch-up

### 9.1 MediaCore audio worker

audio worker 从 `audioIngress` 取出 `AudioIngressItem` 后保存 `audioLifecycleEpoch` 和 `backendBoundarySerial` 快照。它在以下位置检查 fence：

1. dequeue 后、timeline 诊断前；
2. `WouldBlock` 重试前；
3. renderer submit 前后；
4. `audioDelivered++` 前；
5. playback clock 统计更新前。

boundary 到来时：

- 清空 audio ingress；
- 递增 `audioLifecycleEpoch`；
- 递增 `backendBoundarySerial`；
- 清空旧 playback clock 和 audio timeline；
- 下一个保留 AU 标记显式 discontinuity。

### 9.2 catch-up 条件和动作

Gst backend 中，`WouldBlock` 只表示回压。MediaCore 会短暂重试；如果同一个 AU 的 host arrival age 超过 500 ms：

1. 停止继续提交这个过期 AU；
2. 清理 ingress 中的旧 AU，目标保留约 300 ms；
3. 记录 `audioCatchupCount` 和 `audioCatchupDroppedAu`；
4. 对 audio branch 发起一次 `audio-latency-catchup` recovery；
5. 下一有效 AU 带 DISCONT 并重新建立 audio segment；
6. recovery submitted 后进入 cooldown，避免逐包 flush。

已经进入 catch-up episode 时，旧 AU 返回 `Stale`，不会无限重试同一过期数据。视频 worker 和 video queue 不受这次音频清理阻塞。

## 10. AirPlay→HID handoff

### 10.1 为什么必须异步

AirPlay teardown/UxPlay stop 可能等待设备和网络资源。如果在 `mediaDispatchMutex_` 内同步等待，音频和视频 payload 会一起堆积；解锁后旧 AAC 又会突发灌入 Gst，形成追赶和卡顿。

当前实现将流程拆成两部分：

```text
Media callback / MediaLoop:
  detect AirPlay active
  increment handoffEpoch
  stop submitting current payload
  drop audio
  retain latest safe video IDR candidate
  release mediaDispatchMutex_

Handoff worker:
  RequestActivate(HID)
  wait for AirPlay teardown result
  publish activation result only

MediaLoop:
  compute boundary cursor
  MediaCore::beginBackendBoundary()
  wait for first safe video IDR and first valid audio AU independently
```

handoff worker 不等待 IDR、不访问 Gst object、不直接操作 MediaCore queue。

### 10.2 Handoff FSM

```text
Stable
  → PreemptingAirPlay
  → DrainingOldEpoch
  → HandoffReady
  → WaitingBoundary
  → ResettingBranches
  → WaitingIDR / WaitingAudio
  → Active
```

draining 状态包含 `PreemptingAirPlay`、`DrainingOldEpoch`、`HandoffReady`、`WaitingBoundary`、`ResettingBranches`：

- 所有音频 payload 直接丢弃；
- 视频只保留最新安全 IDR 候选；
- 旧 epoch 再次经过 MediaCore/Gst admission 时仍会被 fence 丢弃。

### 10.3 boundary cursor 和 branch reset

handoff worker 返回后，产品层计算：

```text
estimatedLive = triggerCursor + teardownElapsed
boundaryCursor = max(
    estimatedLive,
    latestVideoCursorObservedWhileDraining)
```

`MediaCore::beginBackendBoundary(boundaryEpoch, reason, boundaryCursor)`：

1. 清理 MediaCore video queue 和 audio ingress；
2. 增加 boundary/lifecycle serial；
3. 调用 backend `beginBoundary()`；
4. backend 增加 `sessionSerial` 和 `handoffEpoch`；
5. reset session phase map，并用 boundary cursor 建立新 anchor；
6. video/audio 各自把 `BoundaryReset` 放入自己的 control queue；
7. video 等安全 IDR，audio 等有效 AAC。

HID→AirPlay 只停止 HID 输入、清空 ingress/FIFO、关闭当前 HID stream；不因为 AirPlay 接管而额外重建旧 Gst。下一个 HID session/handoff 才重新建立 branch boundary。

## 11. Boundary reset、fatal 和停机

### 11.1 branch boundary reset

每个 branch 在自己的 control thread 执行：

```text
NULL → READY → PLAYING
flush appsrc/bus
clear branch timeline
apply current caps/mute
publish applied sessionSerial + handoffEpoch
```

边界前后都会清理 feeder FIFO、appsrc queue、bus/pad correlation 和 present callback 的旧槽位。旧 control、submission、bus event、pad event 和 present event 必须双 fence exact match；不允许用“新 serial 更大”替代 equality。

`markFatal()` 使用独立 `fatalFenceMutex`，与 session/handoff fence 写入串行化。它不取得 `lifecycleMutex`，避免 stop() 持有 lifecycle mutex 等待 renderer thread 时发生死锁。

### 11.2 固定停机顺序

```text
拒绝新输入并设置 stopping
  → 唤醒 MediaCore audio/video worker
  → join MediaCore worker
  → 停止 video/audio feeder thread
  → pipeline = NULL
  → 移除 pad probe、断开 bus/signal
  → 释放 Gst objects
  → join backend event thread
  → 销毁 HID HWND/overlay 资源
```

停机和 hotplug disconnect 都会递增产品 source epoch/handoff epoch，防止待完成的 handoff worker 在旧 MediaCore 上发布 boundary。

## 12. 诊断和刷新频率

Overlay 的逐字段解释单独维护在
[`docs/diagnostics/HID_GSTREAMER_OVERLAY.md`](../diagnostics/HID_GSTREAMER_OVERLAY.md)。
本节只说明这些字段在实现中的采集时机和线程约束；不要把 Overlay 文本本身当作
Control Plane schema。

### 12.1 更新频率

| 组件 | 频率 | 实现约束 |
|---|---:|---|
| Gst state snapshot | 500 ms | control thread 更新 relaxed atomic；不查询 sink 属性到 streaming callback |
| Embedded Axent stats | 1 s | 汇总并格式化日志/Control Plane |
| Overlay | 1 s | UI 定时器/统计 tick 重绘 |
| FPS | 最近 5 s | input、submit、decode、sink、present 分阶段滑动窗口 |

### 12.2 重要字段

| 字段 | 来源 | 语义 |
|---|---|---|
| `inputAvDeltaUs` | 最近 video/audio 输入 cursor | 正值表示视频 cursor 领先音频 cursor |
| `playoutAvDeltaUs` | Presented video cursor - audio playback cursor | 正值表示视频播放领先音频 |
| `audioCoreQueueMs` | MediaCore audio ingress 最老 AU host age（Gst） | 主机实际等待年龄，不把 source silence cursor gap 当缓存 |
| `audioFeederQueueMs` | audio renderer FIFO | 已进入 branch、尚未被 control thread 消费的 AU 年龄 |
| `audioAppsrcQueueMs` | Gst appsrc level | appsrc 内等待时间估计 |
| `audioGstQueueMs` | encoded queue level | parser/decoder 前 queue 的媒体级别 |
| `audioPhaseErrorMs` | `HidGstAudioClockDiscipline` | device target 与 sample timeline 的滤波相位差 |
| `audioRateEstimatePpm` | rate window | 设备 cursor 相对 sample timeline 的估计速率误差 |
| `audioRateCorrectionPpm` | bounded PLL | 当前实际应用到 duration 的修正 |
| `audioGapReason` | discipline classification | 最近 AU 的 gap 分类 |
| `handoffDroppedAudioAu` | Embedded handoff FSM | AirPlay→HID draining 期间丢弃的 AAC 数量 |
| `mediaDispatchLockMaxWaitMs` | PushMediaPayload | media dispatch mutex 最大等待，不在锁内打印日志 |

Overlay 中的 `A latency core/feeder/appsrc/gst` 是四级队列观察；`A latency total/media` 与 sink buffer/latency 是播放延迟观察。它们是诊断快照，不会被 Overlay 线程用于改变 PTS 或触发 Gst recovery。

## 13. 测试与实现映射

| 测试 | 覆盖实现 |
|---|---|
| `HidGstSplitPolicyTest` | session phase map、branch base-time、sample count、PLL、gap 分类、±200 ppm/2 ppm/s、fence policy |
| `MediaCoreRecoveryTest` | audio/video worker 回压、500 ms catch-up、boundary crossing stale AU、source-silence cursor jump 不误删新鲜 Gst ingress |
| `EmbeddedAxentSourceTest` | AirPlay teardown 延迟时 dispatch lock 不被占用、handoff audio 丢弃、latest IDR、boundary cursor、epoch fence |
| `GStreamerRuntimeSmokeTest` | Gst runtime/probe、音频 sink/decoder、READY/PLAYING/NULL 生命周期 |
| Windows build matrix | Gst ON/OFF、AirPlay ON/OFF、MF fallback 编译兼容 |

推荐验证顺序：

```text
git diff --check
scripts/Test-AxtpDependencyBoundary.ps1
cmake --build <build-hid-gst> --config Release
ctest --test-dir <build-hid-gst> -C Release --output-on-failure
```

真机应分别验证：单独 HID、AirPlay→HID、HID→AirPlay→HID、HID 热插拔、音频停发恢复，以及至少 12 小时挂机。重点观察 `audioCoreQueueMs`、`audioFeederQueueMs`、`audioPhaseErrorMs`、`audioRateCorrectionPpm`、`audioCatchupCount`、`handoffBoundaryCursor`、`mediaDispatchLockMaxWaitMs` 和 `playoutAvDeltaUs`。

## 14. 当前实现的不可变约束

1. 不修改 AXTP/Axent wire、设备 cursor 生成逻辑、media report 或 AirPlay renderer。
2. 不新增第二套音频 PTS/segment；Gst 音频 PTS 唯一来源是 `HidGstAudioClockDiscipline` 的真实 AAC sample count。
3. 音频和视频 branch 独立恢复，只共享 session phase map 和 GstSystemClock。
4. 普通 arrival gap、20–30 ppm drift 不 flush、不重建 session、不热切 MF。
5. 只有新 session 的 Gst probe/build 失败才回退 MF；播放中 Gst fatal 结束当前 HID session。
6. 所有异步媒体和诊断事件必须通过 `sessionSerial + handoffEpoch` exact fence。
7. streaming callback 不加锁、不格式化日志、不查询 Gst 属性；诊断只写 atomic/固定槽位。
