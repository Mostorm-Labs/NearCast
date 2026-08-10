# HID GStreamer 长时间音画同步与交接设计

## 目标与边界

本设计解决 HID GStreamer 在启动、AirPlay→HID 交接、音频停发恢复以及长时间运行中的音画偏移、历史音频追播和视频卡顿问题。编译启用 HID Gst 时默认选择 `gstreamer-d3d11`，MF-D3D11 是 CLI 覆盖选项及 Gst build/probe 启动失败时的永久回退路径；不修改 AXTP/Axent wire、设备固件、media report 或 AirPlay renderer。

设备 `cursor` 是音频和视频共同的媒体相位基准，但它不是 Gst 的时间戳。每个 HID 会话建立一次只读的设备时钟到 `GstSystemClock` 的相位映射；两个分支使用各自 pipeline base-time 和队列，却映射到同一个绝对播放目标。音频不会以视频为 master，视频也不会读取音频播放进度。

## 所有权与生命周期层级

实现必须保持以下层级，任何分支恢复都不能越级修改上层状态：

```text
SessionSerial
  └─ HandoffEpoch
       └─ DevicePhaseMapper
            ├─ VideoBranchAnchor
            └─ AudioSegment / AudioClockDiscipline
```

当前模块与目标职责如下：

| 职责 | 当前实现位置 | 目标约束 |
|---|---|---|
| 设备 cursor → Gst 时钟 phase mapping | `src/media/gstreamer/HidGstSessionClock.h`、`GStreamerSplitBackend.cpp` 的 `sessionPhaseClock` | `sessionPhaseClock` 是唯一 session-level mapper，只在新 session/handoff 建立；删除音频/视频各自复制的 mapping source |
| 视频 presentation PTS | `HidGstVideoRenderer`（`GStreamerSplitBackend.cpp`） | 只把 absolute target 减去视频 pipeline base-time；不改变 decoder DTS、重排序或 IDR 判定 |
| 音频 PTS、duration 与 PLL | `HidGstAudioClockDiscipline.h`、`HidGstAudioRenderer` | 只使用实际 ADTS/LOAS sample count；连续 segment 才运行 PLL；所有恢复路径保持 PTS 单调 |
| 音频连续性诊断 | `AudioTimeline.h`、`MediaCore.cpp` | 逐步收敛为 `AudioSequenceTracker`/`AudioPacketDiagnostics` 语义；仅诊断、缺包统计和 recovery hint，不产生 Gst PTS、不驱动 Gst PLL |
| 产品 handoff 与 AirPlay 抢占 | `EmbeddedAxentSource.h/.cpp` | NearCast 维护独立 Session/Handoff FSM；不在 `mediaDispatchMutex_` 内等待 AirPlay teardown，不等待 IDR |
| A/V backend boundary | `MediaCore.h/.cpp`、`MediaRenderHost.h` | MediaCore 统一发起 boundary serial；音视频 branch 在各自 control thread 独立 reset |
| 视频 branch recovery | `HidGstVideoRenderer` | 私有线程处理 flush/rebuild、WaitingIDR、bus/pad/present callback fence |
| 音频 branch recovery | `HidGstAudioRenderer` | 私有线程处理 NewSegment、FlushSegment、ResetBranch 和 backlog catch-up；不得重置视频或共享 phase map |
| 音频延迟预算 | 当前散落在 MediaCore/Gst 常量中 | 统一由 `AudioLatencyPolicy` 管理最大队列年龄、目标年龄和 recovery 冷却时间 |

所有异步队列项、appsrc push、pad probe、GstBus、worker 和 recovery callback 都必须携带并校验 `sessionSerial + handoffEpoch`。旧 epoch 事件不得改变新会话状态。

## 时间模型

会话首个有效媒体样本建立：

```text
sourceAnchorUs = first valid device cursor
targetAnchorNs  = GstSystemClock.now + playoutDelay
deviceTargetNs  = targetAnchorNs + (cursorUs - sourceAnchorUs) * 1000
branchPtsNs     = deviceTargetNs - branchPipelineBaseTimeNs
```

映射只在新的 session/handoff epoch 建立。音频停发恢复不能把丢失的静音时间填成 AAC；恢复 AU 以其 cursor 重新建立音频 segment，累计样本从零开始，首个 AU 带 DISCONT。SourceSilenceResume 会清理旧 branch timeline/PTS bookkeeping，丢弃 feeder FIFO 中不晚于恢复 cursor 的历史 AU，但不向 Gst pipeline 发送 flush。新 segment 使用当前 Gst clock 加配置的 playout lead（当前默认 300ms）建立 branch-local target；旧 session mapper 产生的未来 phase debt 不会被保留。视频分支不受该音频重锚影响。

音频 segment 复用现有 `HidGstAudioClockDiscipline`，每个 AU 的样本数必须从实际 ADTS/LOAS 内容解析。PTS/duration 由当前 segment 的累计真实 sample count 和高精度累计值生成；`seqId` 只用于重复/缺包分类，不能推导静音期间的样本数。

### 音频 PTS 单调性

每个音频 renderer 维护 `lastSubmittedAudioEndNs`。恢复 AU 的候选目标为：

```text
candidate = phaseMap(cursor)
if candidate < lastSubmittedAudioEndNs:
    candidate = lastSubmittedAudioEndNs + minimumFrameDuration
```

不得提交回退的音频 PTS。`SourceSilenceResume`、`SequenceLoss`、`CursorHardJump`、`BacklogCatchUp` 和 `StreamRestart` 都不能作为慢速 PLL 样本；它们必须结束当前 segment，并从下一有效 AU 开始建立新的 segment。SourceSilenceResume 还必须清掉旧的未来 PTS 终点，避免单调性保护把恢复 AU 再钳回旧 phase debt。

普通 20–30ppm 漂移不 flush、不重锚。discipline 以设备 cursor 与 sample-count timeline 的相位差计算有界 PLL，修正限制为 ±200ppm、速率变化不超过 2ppm/s。sequence loss、cursor hard jump、显式 stream reset 或超过 500ms 的明确主机积压才触发音频分支恢复。

## 生命周期与交接

```mermaid
flowchart TD
    A[HID payload] --> B{AirPlay active?}
    B -- 否 --> C[按当前 epoch 入队]
    B -- 是 --> D[建立 handoff epoch，暂停提交]
    D --> E[丢弃交接期间音频]
    D --> F[视频仅保留安全 IDR 候选]
    D --> G[释放 mediaDispatchMutex]
    G --> H[异步停止 AirPlay/UxPlay]
    H --> I{停止成功?}
    I -- 否 --> J[结束 HID session，由 NearCast 重连]
    I -- 是 --> K[音视频各自 boundary reset]
    K --> L[等待安全视频 IDR和首个有效音频 AU]
 L --> M[建立新 session phase map]
 M --> N[音频/视频独立 feeder + GstSystemClock 播放]
 ```

产品层使用独立 FSM，而不是把所有状态压进一个状态机：

```text
Session: Starting → Active → PreemptingAirPlay → DrainingOldEpoch
          → WaitingBoundary → Active / Stopping / Failed
Audio:   WaitingAudio → Running → Reanchoring → CatchingUp / Recovering
Video:   WaitingIDR → Running → Recovering
```

`DrainingOldEpoch` 期间停止旧 epoch 输入：音频直接丢弃，视频最多保留最新安全 IDR 候选。handoff worker 只负责 AirPlay activation/teardown，成功后发布结果，不等待 IDR 或音频包。

HID→AirPlay 时只关闭并清理当前 HID 流，不额外重建已经被抢占的 Gst；下一次 HID 新 session/handoff 才建立新 epoch。任何旧 epoch 的 buffer、bus event、present callback 都由 epoch/generation fence 丢弃。

## MediaCore 职责

MediaCore 负责生命周期、重复包、显式 stream reset、sequence loss、cursor hard jump、队列预算和诊断。GStreamer `BackendClock` 路径不再使用 `extendedSeq × 1024` 为实际 PTS，也不因普通 `ArrivalGap` 或小幅 `CursorMismatch` 调用完整音频 reset；这套旧时间轴仅保留为 MF 兼容统计/诊断。

当音频 ingress 或 Gst branch 明确超过 500ms：停止提交过时 AU，清理旧数据，保留约 250–300ms 最新媒体跨度，受控 flush 一次，下一 AU 重新建立 segment。`WouldBlock` 是回压，不是 decoder failure；单 AU 超时只计 catch-up 丢弃，不触发恢复风暴。

所有 `300/500ms` 等阈值必须通过统一的 `AudioLatencyPolicy` 提供，并由最小 recovery 间隔限制重复 flush/rephase。普通 arrival gap、轻微 cursor mismatch 只作为诊断或 branch classification hint。

## 观测与验收

Gst 状态线程每 500ms 更新 relaxed atomic 快照；Embedded Axent 统计线程每 1s 汇总；Overlay 每 1s 格式化重绘，FPS 保持最近 5s 滑动窗口。保留 input/submit/decode/present FPS、音视频各级队列、总媒体延迟、phase error、PLL rate、gap reason、reanchor/catch-up 计数。

验收要求：单独 HID 和 AirPlay→HID 均在 1080p30 稳态运行；启动/交接后音频 1s 内恢复；不追播交接前历史 AAC；视频不因音频恢复冻结；queue age p99 ≤500ms；音画偏差长期保持 ±50ms；无旧 epoch 回调、花屏、恢复风暴。

## 实施顺序

0. 增加 session/epoch/branch/segment 非阻塞诊断并更新架构边界。
1. 收敛 `sessionPhaseClock` 为唯一 DevicePhaseMapper，禁止 branch recovery 重建 phase map。
2. 将 `HidGstAudioClockDiscipline` 固定为 Gst 音频 PTS/PLL 唯一 owner，MediaCore timeline 仅保留诊断/MF 兼容。
3. 分离音频 observation 与 recovery action，加入 PTS monotonic fence 和 `AudioLatencyPolicy`。
4. 完成 AirPlay→HID handoff FSM、DrainingOldEpoch 和双 fence，handoff worker 不等待 IDR。
5. 完善 A/V branch boundary reset、GMainContext drain 和安全停机。
6. 执行单元测试、Windows 构建矩阵、切换测试及长时间真机验证。

## 启动与首包流程

```mermaid
sequenceDiagram
    participant S as EmbeddedAxentSource
    participant M as MediaCore
    participant B as GStreamerAvBackend
    participant V as Video branch
    participant A as Audio branch
    S->>M: Stream Opened (sessionSerial, stream key)
    M->>B: openStream / boundary token
    B->>V: 私有 control thread 建 pipeline
    B->>A: 私有 control thread 建 pipeline
    V-->>B: probe/state ready
    A-->>B: caps/decoder/sink ready
    S->>M: 首个有效 AU(cursor)
    M->>B: ensureSessionPhase(cursor)
    B->>B: GstSystemClock.now + playoutDelay
    B->>V: branch anchor = phase map - video base-time
    B->>A: branch segment = phase map + sample-count discipline
    V-->>S: 首个安全 IDR 后提交 P 帧
    A-->>S: 首个有效 AAC 后连续播放
```

`phase map` 必须在 AU 进入任何 branch FIFO 之前建立。视频先到或音频先到都只建立同一个会话映射；另一分支稍后到达时读取该映射，不再把“视频已经启动”作为音频延迟置零的特殊条件。启动失败只在 probe/build 阶段回退 MF，不能在播放热路径把 Gst 切换成 MF。

## 音频停发恢复流程

NT10 在无音频时可以停止发送 AU，且 `seqId` 不代表静音时长。因此收到恢复 AU 时，`HidGstAudioClockDiscipline` 先把它分类为 `SourceSilenceResume`，而不是补齐缺失样本：

```text
收到恢复 AU
  → 检查 stream/generation/session fence
  → 结合 seq、cursor、arrival gap、队列年龄分类
  → 结束旧 audio segment，清除相位积分/观测窗口
  → 清理已经过时的音频 FIFO（不影响 video branch）
  → 用恢复 AU cursor 查询 session phase map
  → mapped target < 当前 Gst clock ? 使用 live target : 保留 mapped target
  → cumulativeSamples = 0，首 AU = DISCONT
  → 后续 AU 只累计真实解析 sample count，连续状态才运行 PLL
```

`ArrivalGap` 单独不能触发 reset；`seqDelta == 1` 且 cursor 正常前进也不能被当作丢包。只有显式 stream reset、真实 sequence gap、cursor backward/不合理 hard-forward 或明确 backlog catch-up 才允许 flush/rebuild。音频 recovery 不暂停视频，也不重建会话 phase map。

## Backlog 追赶流程

```mermaid
flowchart LR
    Q[音频 ingress + feeder + appsrc + Gst queue] --> T{权威 backlog > 500 ms?}
    T -- 否 --> P[正常回压/连续提交]
    T -- 是 --> D[停止提交过时 AU]
    D --> C[丢弃旧 ingress 与 feeder 数据]
    C --> F[单次受控 flush/rephase]
    F --> K[只保留最新 250–300 ms]
    K --> N[下一有效 AU 建立新 segment + DISCONT]
    N --> R{backlog < 350 ms?}
    R -- 否 --> K
    R -- 是 --> P
```

`WouldBlock` 表示回压，不能让同一个过期 AU 无限重试；单 AU 等待超过 500ms 直接计入 `audioCatchupDroppedAu`，并把 discontinuity 传给下一有效 AU。恢复有 cooldown，避免在输入抖动时形成 flush storm。视频队列和视频 control thread 不等待音频清理。

## Gst fatal 与新会话选择

```text
Gst probe/build 失败
  → 销毁整个 Gst bundle
  → 本次新 session 启动回退 mf-d3d11

播放中实际 Gst fatal
  → 结束当前 HID session（不热切 MF）
  → NearCast 重连/建立新 session
  → 按 CLI 配置重新选择 gstreamer-d3d11 或 mf-d3d11
  → 只有新 session 的 Gst probe/build 失败才回退 MF
```

所有 fatal、bus、recovery 和 present callback 都必须带 `sessionSerial + handoffEpoch`。如果对象所属 fence 已过期，事件只能被丢弃，不能结束新 session。

## AirPlay→HID 交接细节

```text
StableHID
  → PreemptingAirPlay: 创建 handoffEpoch，停止提交当前 payload
  → DrainingOldEpoch: 丢弃全部音频，只保留最新安全 IDR 候选
  → 释放 mediaDispatchMutex_，worker 同步等待 AirPlay teardown
  → HandoffReady: 计算 live boundary cursor，发布 activation result
  → WaitingBoundary: MediaCore 发起一次 backend-neutral A/V boundary
  → WaitingIDR / WaitingAudio: 两分支独立等待各自首个有效样本
  → ActiveHID: 视频 IDR 后立即允许 P 帧，音频首 AU 后独立恢复
```

触发 handoff 的 cursor 不能直接作为新 anchor。worker 返回时使用：

```text
estimatedLive = saturating(triggerCursor + teardownElapsed)
boundaryCursor = max(estimatedLive, latestVideoCursorObservedWhileDraining)
```

该 cursor 同时作为新 boundary 的 phase-map 起点和音频历史尾部 cutoff；它只是修正交接边界，不改变普通同 generation 的相位映射。handoff worker 不等待 IDR、不操作 Gst 对象，所有 branch reset 都由 MediaCore/backend 私有 control thread 完成。

## HID→AirPlay 与停机

HID→AirPlay 时，产品层先停止 HID 输入、清空 MediaCore ingress 和 Gst FIFO、关闭 HID stream，再释放 HID 产品所有权；不因为 AirPlay 接管而额外重建旧 HID Gst。下一次 HID session/handoff 建立新 `sessionSerial + handoffEpoch`。

固定停机顺序：

```text
拒绝新输入并唤醒 feeder
  → join MediaCore worker
  → 停止 audio/video feeder
  → 私有 control thread 将 pipeline 置 NULL
  → drain 私有 GMainContext，断开 bus/pad/signal
  → 释放 Gst 对象与 branch 状态
  → 销毁 HID HWND
```

任何旧线程在 join 前都只能看到旧 fence；join 后不得再发布统计、present 或 recovery 事件。

## 诊断与测试对应关系

后台快照至少包含 `sessionSerial`、`handoffEpoch`、`handoffState`、两分支 pipeline state/base-time、`audioSegmentId`、segment 首 cursor/样本数、`audioGapReason`、phase error、rate estimate/correction、各级 queue age、rephase/catch-up/drop 计数和交接等待/丢弃计数。Gst 线程 500ms 更新原子快照，Embedded 汇总与 Overlay 仍为 1s，避免把诊断工作放进 streaming callback。

自动化测试必须覆盖：视频先到/音频先到、`seq+1` 长静音恢复、arrival gap 不 reset、sequence/cursor hard jump、500ms backlog catch-up、PLL ±23/−30ppm、AirPlay teardown 延迟时 dispatch lock 可用、旧 epoch callback 丢弃、相同 generation 也 boundary reset、Gst fatal 后新 session 重新按 CLI 选择。真机按单独 HID、AirPlay→HID、HID→AirPlay→HID、热插拔和 12/24 小时挂机顺序验收。
