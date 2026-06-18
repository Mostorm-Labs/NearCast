# nearcast 后续路线图

最后更新：2026-06-18

本文档用于记录 `nearcast` 后续的主要研发规划。当前重点有三条主线：

1. 调试完成当前 HID/AXTP 版本，在基本流控稳定的基础上，增加可手动调节的流控能力。
2. 完成当前窗口 UI 中的三个控制按钮，让它们达到更接近产品化的视觉和交互水平。
3. 将当前项目里验证有效的能力迁移到隔壁 `UxPlay` 项目中，保持功能效果和之前一致，同时把流控效果做得更好。

## 一、整体方向

`nearcast` 当前已经不是单纯的 UVC/UAC 接收 PoC，而是在往一个更完整的 Windows 原生投屏接收端演进。项目里目前主要有两条接收路径：

- UVC/UAC 路径：USB 视频走 UVC H.264，音频走 UAC PCM，渲染侧使用 Media Foundation、DXVA、D3D11、WASAPI 等 Windows 原生能力。
- HID/AXTP 路径：通过 HID 做传输，通过 AXTP 做会话、RPC 和 STREAM 分发，再把 H.264/AAC 等媒体数据送入 `MediaCore`，由 `MediaCore` 负责队列、时钟、丢帧、解码和渲染。

下一阶段的目标不只是“能看到画面”，而是要做到：

- 能稳定接收。
- 能定位卡顿、掉帧、崩溃原因。
- 能通过外部控制动态调节接收端行为。
- UI 控件看起来像正式产品，而不是调试工具。
- 后续能把能力迁移到 `UxPlay`，并且不破坏 `UxPlay` 原本已经可用的体验。

## 二、研发原则

后续所有工作尽量遵循这些原则：

- 保持 Windows 原生低开销架构，不引入 Electron、Qt、FFmpeg、ImGui 等大型依赖。
- 视频热路径上避免频繁分配内存、同步写日志、同步 flush 文件、复杂 UI 绘制。
- 流控状态要显式可见，不依赖一些隐藏的 timing side effect。
- HID/AXTP 接收链路要和 UI、音频尽量解耦，某个模块出问题不应该直接拖垮整个接收。
- 所有性能问题都要能通过日志、统计指标和 A/B 测试复现，而不是只凭肉眼感受。
- WebSocket 控制命令要设计得足够通用，后续能复用到 UxPlay 或外部控制器。
- UxPlay 迁移要分阶段进行，先保证行为一致，再逐步改进流控。

## 三、阶段 1：调试完成当前 HID/AXTP 版本

### 目标

把当前 HID/AXTP 版本调试到可以稳定工作的状态，至少满足：

- 可以正确打开目标 HID 设备。
- 可以完成 AXTP 会话初始化。
- 可以打开视频流和音频流。
- 可以持续接收 H.264 视频数据和音频数据。
- 可以正常渲染画面和播放声音。
- 可以在队列过大、解码变慢、渲染变慢时进行基本流控。
- 可以通过日志判断问题发生在 HID 传输、AXTP 分包、解码、渲染、音频还是 UI。

### 当前已有基础

当前项目已经具备这些基础能力：

- `--source hid` 启动 HID 接收模式。
- 支持通过 HID path 或 VID/PID 选择设备。
- 支持配置 HID report id、输入 report size、输出 report size、读取超时、读取 buffer 等参数。
- 已有 AXTP runtime host。
- 已有 AXTP 标准 RPC 方法注册。
- 已有可选 WebSocket JSON-RPC 控制入口。
- 已有 `MediaCore` 负责媒体输入、队列、时钟映射、丢帧和渲染。
- 已有 H.264 feed mode：
  - `stream-chunk`
  - `annexb-access-unit`
- 已有音频禁用、静音等基础选项。
- 已有部分渲染帧率、丢帧、A/V cursor delta 等统计信息。

### 1.1 HID 传输可靠性

需要重点确认 HID 设备打开和读写流程：

- 确认 `--hid-path` 能稳定打开指定设备。
- 确认 `--hid-vid`、`--hid-pid`、`--hid-serial` 的设备筛选逻辑可靠。
- 确认 `--hid-report-id` 和实际设备 report id 一致。
- 确认输入 report size、输出 report size 和设备描述符一致。
- 确认读线程在超时、设备拔出、读失败时可以安全退出。
- 确认写指令失败时能够返回明确错误，而不是静默失败。

需要补充或完善的日志：

- HID 打开参数。
- 最终匹配到的设备路径。
- 设备 friendly name、vendor id、product id、serial。
- 输入/输出 report size。
- read timeout 配置。
- 实际读到的 report 数量和字节数。
- 读失败、写失败、设备断开、权限不足等错误原因。

常见失败要能在日志里直接看出来：

- 找不到设备。
- 设备被其他程序占用。
- 权限不足。
- report size 配错。
- report id 配错。
- AXTP session 没有响应。
- AXTP stream 已经打开但没有收到媒体 chunk。

### 1.2 AXTP 会话和 stream 生命周期

需要把启动和关闭流程梳理清楚。

启动流程建议明确记录为：

1. 打开 HID transport。
2. 初始化 AXTP session。
3. 注册或确认 RPC 方法。
4. 发送 `video.openStream`。
5. 发送 `audio.openStream`。
6. 创建或启动 `MediaCore`。
7. 接收视频和音频 STREAM payload。
8. 解码、渲染、播放。

关闭流程需要覆盖这些场景：

- 点击结束投屏按钮。
- 按 ESC 关闭或恢复窗口。
- 关闭窗口。
- 发射端主动关闭 stream。
- HID 设备断开。
- 程序退出。
- 崩溃前日志 flush。

需要确保生命周期是幂等的：

- 重复调用 start 不应该重复创建不可控资源。
- 重复调用 stop 不应该 double free。
- 音频失败不应该阻止视频关闭。
- 视频失败不应该让 HID 读线程无法退出。
- 关闭一次投屏后，不应该必须重启进程才能再次投屏。

建议记录的状态机：

- `disconnected`
- `transport-opening`
- `transport-open`
- `session-opening`
- `session-open`
- `video-opening`
- `video-open`
- `audio-opening`
- `audio-open`
- `rendering`
- `stopping`
- `stopped`
- `failed`

### 1.3 基础流控

当前阶段的流控目标先保持保守：不追求特别复杂的自适应算法，优先避免延迟无限增长。

基本原则：

- 视频队列必须有上限。
- 音频队列必须有上限。
- 渲染来不及时，应该丢掉过期视频帧，而不是无限排队。
- 静音时也要继续消费音频数据，不能因为静音导致上游堵住。
- 降低渲染帧率时，也要继续消费 HID/AXTP 输入。
- 队列过大或连续丢帧后，可以请求关键帧恢复。

建议初始参数：

- 视频队列目标：2 到 4 帧。
- late frame 阈值：80ms 到 150ms，后续根据实测调整。
- 关键帧请求防抖：500ms 到 1000ms。
- stats 日志频率：1 秒一次。
- 不允许在视频线程里同步 `FlushFileBuffers`。

需要记录的流控指标：

- HID 每秒输入字节数。
- HID 每秒 report 数。
- AXTP 每秒 stream chunk 数。
- H.264 每秒 access unit 数。
- 音频每秒 chunk 数。
- 输入 fps。
- 解码 fps。
- 渲染 fps。
- 丢帧 fps。
- late frame 数量。
- 视频队列深度。
- 音频队列深度。
- 解码错误数。
- 关键帧请求次数。
- A/V cursor delta。
- 距离上一帧视频的时间。
- 距离上一段音频的时间。

这些指标需要尽量同时出现在：

- 本地日志。
- 可选的画面诊断 overlay。
- WebSocket status 响应。

### 1.4 HID 版本验收标准

HID/AXTP 阶段完成的最低标准：

- 1080p25 可以稳定运行 30 分钟。
- 内存不会持续增长。
- handle/thread 数量不会持续增长。
- 点击结束投屏可以干净退出。
- 静音、取消静音不会导致接收阻塞。
- 全屏、恢复、拖动窗口不会导致崩溃。
- 发射端断开后，接收端不会卡死。
- 同样输入下，多次 start/stop 不会崩溃。
- 日志能明确判断当前瓶颈是输入、解码、渲染、音频还是流控。

## 四、阶段 2：通过 WebSocket 增加手动流控能力

### 目标

在 HID 基础流控稳定后，增加外部手动控制能力。典型场景是：外部控制器通过 WebSocket 发送命令，把接收端渲染帧率降低到 10fps。

例如：

```json
{
  "method": "nearcast.setRenderFps",
  "params": {
    "fps": 10
  }
}
```

接收端收到后应该做到：

- 画面渲染帧率接近 10fps。
- HID 输入继续消费。
- AXTP 数据继续解析。
- 视频队列不持续增长。
- 延迟不持续变大。
- 恢复到 25fps 后能够继续正常播放。

### 2.1 手动流控状态模型

建议在运行时维护一个明确的 flow-control state：

- 当前目标渲染 fps。
- 当前实际输入 fps。
- 当前实际渲染 fps。
- 当前 drop policy。
- 当前视频队列上限。
- 当前 late frame 阈值。
- 当前是否允许请求关键帧。
- 当前静音状态。
- 当前 overlay 开关状态。

WebSocket 回调线程不要直接操作 D3D、WASAPI 或窗口资源。它只应该更新控制状态，再由媒体线程在合适的位置读取状态。

### 2.2 建议新增 WebSocket 方法

#### `nearcast.getStatus`

返回当前接收端状态。

建议返回字段：

- source mode。
- HID transport 状态。
- AXTP session 状态。
- video stream 状态。
- audio stream 状态。
- target fps。
- input fps。
- render fps。
- video queue depth。
- audio queue depth。
- dropped frames。
- late frames。
- keyframe request count。
- muted。
- fullscreen。
- overlay enabled。
- last error。

#### `nearcast.setRenderFps`

设置接收端目标渲染帧率。

参数：

- `fps`：整数，建议允许范围 1 到 120。

需要决定并文档化：

- `fps=0` 是表示不限制，还是直接拒绝。
- 超过设备输入 fps 时，是按输入 fps 运行，还是仅作为上限保存。

行为要求：

- 不应该阻塞 HID 输入。
- 不应该阻塞 AXTP 解析。
- 不应该把未渲染帧无限堆积。
- 应该丢弃过期帧或旧帧。
- 如果 fps 大幅变化后画面异常，可以触发一次关键帧请求。

#### `nearcast.setFlowPolicy`

设置更细的流控策略。

可选参数：

- `videoQueueFrames`
- `lateFrameThresholdMs`
- `dropMode`
- `keyFrameOnDropBurst`

`dropMode` 可以考虑：

- `drop-late`：丢弃超过时间阈值的帧。
- `drop-oldest`：队列满时丢弃最旧帧。
- `render-latest`：始终尽量渲染最新帧。

#### `nearcast.requestKeyFrame`

手动请求关键帧。

行为：

- 复用当前已有的 `video.requestKeyFrame` 路径。
- 做防抖，避免短时间内疯狂请求。
- 日志中记录 reason 为 `manual`。

#### `nearcast.setMuted`

通过 WebSocket 控制静音。

参数：

- `muted`：布尔值。

行为：

- 静音时继续消费音频数据。
- 不重启音频设备。
- 不影响视频渲染。

### 2.3 实现任务

建议拆成这些任务：

- 在 `HidAxtpControlBridge` 中注册 nearcast 私有方法。
- 增加 `MediaCore::setTargetRenderFps(uint32_t fps)`。
- 增加 `MediaCore::getStatusSnapshot()`。
- 用 atomic 或窄锁保存 flow-control 配置。
- 在视频调度或取帧路径中应用 fps cap。
- 非渲染帧进入明确 drop 逻辑，而不是继续排队。
- WebSocket 返回结构化错误。
- 增加命令参数校验。
- 增加日志，记录每次手动流控变更。
- 增加 JSON-RPC 解析和状态更新测试。

### 2.4 手动流控测试计划

至少测试这些场景：

- 正常 25fps 输入，目标 fps 设置为 25。
- 正常 25fps 输入，目标 fps 设置为 15。
- 正常 25fps 输入，目标 fps 设置为 10。
- 正常 25fps 输入，目标 fps 设置为 5。
- 从 10fps 恢复到 25fps。
- fps cap 状态下静音和取消静音。
- fps cap 状态下手动请求关键帧。
- fps cap 状态下窗口拖动和全屏切换。
- 长时间运行 10 分钟以上，确认队列和延迟不增长。

验收标准：

- 目标 10fps 时，画面 overlay 或日志显示 render fps 接近 10。
- HID 输入 fps 仍然接近发射端输出。
- 队列深度稳定在上限附近，不持续增长。
- 延迟不持续变大。
- 恢复 25fps 后画面能正常继续。

## 五、阶段 3：完成三个 UI 控制按钮

### 目标

当前 UI 里需要最终完成三个按钮：

- 结束投屏。
- 音频开关。
- 全屏/恢复。

它们要做到：

- 样式统一。
- 大小接近之前参考图里的比例。
- 清晰、不糊。
- 在无边框窗口、普通窗口、最大化、类全屏状态下都可用。
- 不再为了 UI 预留右侧黑边。
- 控件浮在视频画面上，但不明显遮挡主体内容。

### 3.1 交互行为

结束投屏按钮：

- 点击后停止音频和视频。
- 关闭 HID/AXTP 或 UVC/UAC 接收链路。
- 关闭窗口或回到待机状态，具体行为需要产品上定清楚。
- 如果 stop 过程中失败，日志要记录失败步骤。

音频按钮：

- 点击后在静音和取消静音之间切换。
- 静音时继续消费音频数据。
- 静音状态要立即反映到图标。
- 不应该因为静音重启 WASAPI 或媒体链路。

全屏按钮：

- 普通状态点击后进入无框最大化或全屏显示。
- 全屏状态点击后恢复之前窗口大小。
- 图标要在“进入全屏”和“恢复窗口”之间切换。
- ESC 在全屏状态下优先恢复窗口，不在全屏状态下关闭窗口。

### 3.2 视觉要求

按钮整体风格建议：

- 使用圆形或接近圆形的半透明底。
- 三个按钮尺寸一致。
- 图标线宽一致。
- 图标视觉重心一致。
- hover、pressed、disabled 状态明确。
- 静音和危险操作可以有不同强调色，但不要过度花哨。

需要覆盖的状态：

- normal。
- hover。
- pressed。
- disabled。
- muted。
- unmuted。
- fullscreen。
- windowed。
- stopping。

高 DPI 要求：

- 100%、125%、150%、200% 下都要清楚。
- 不要把小 bitmap 直接放大导致发糊。
- 如果使用 PNG，最好准备多倍率资源。
- 如果使用 SVG/path/GDI+ 绘制，需要保证坐标和线宽按 DPI 缩放。

### 3.3 布局要求

不需要右侧黑边区域放 UI。

视频画面应该根据窗口宽高比居中展示：

- 窗口比视频更宽时，左右可能有黑边。
- 窗口比视频更高时，上下可能有黑边。
- 画面保持原始比例，不拉伸变形。
- UI 控件浮在画面右侧或右上/右中区域。
- 控件位置跟随窗口大小调整。
- 控件不能超出窗口。
- 控件不能挡住 FPS overlay 的核心信息。

### 3.4 工程实现要求

UI 不应该影响视频渲染性能：

- 不在每一帧视频里重画按钮。
- 只在状态变化时重画：
  - 鼠标进入。
  - 鼠标离开。
  - 鼠标按下。
  - 鼠标释放。
  - 静音状态变化。
  - 全屏状态变化。
  - 窗口 resize。
- overlay 可以通过 `--no-overlay` 完全关闭。
- GDI 对象要 RAII 管理，避免泄漏 brush、pen、font、region。
- 命中测试只覆盖按钮区域，不要让透明 overlay 吃掉窗口拖动和视频区域事件。

### 3.5 UI 验收标准

- 三个按钮视觉统一。
- 普通窗口下可点击。
- 最大化下可点击。
- 类全屏/无框下可点击。
- 100%、125%、150%、200% DPI 下不糊。
- 静音图标切换正确。
- 全屏图标切换正确。
- 结束投屏可以干净退出。
- 开启 overlay 和 `--no-overlay` 的性能差异可测。
- overlay 不导致长时间播放掉帧明显增加。

## 六、阶段 4：迁移到隔壁 UxPlay 项目

### 目标

将当前项目中验证有效的能力迁移到隔壁 `UxPlay` 项目：

```text
/Users/qing/Desktop/sources/gitee/UxPlay
```

迁移目标不是简单复制代码，而是：

- 保持 UxPlay 原有功能效果和使用体验。
- 不破坏 AirPlay 发现、连接、播放等已有能力。
- 把 nearcast 中更好的流控、诊断、控制能力迁移过去。
- 让 UxPlay 在相同环境下的卡顿、延迟和掉帧表现更好。

### 4.1 先做 UxPlay 基线审计

在迁移前，需要先记录 UxPlay 当前行为：

- 当前 build 方式。
- 当前 Windows 依赖。
- 当前 GStreamer pipeline。
- 当前视频 sink。
- 当前音频路径。
- 当前窗口和全屏行为。
- 当前命令行参数。
- 当前延迟表现。
- 当前掉帧表现。
- 当前 CPU/GPU 占用。
- 当前长时间运行稳定性。

建议建立基线测试表：

- 720p30。
- 1080p25。
- 1080p30。
- 1080p60，如果发射端支持。
- 30 分钟稳定性测试。
- resize 测试。
- 全屏/恢复测试。
- 静音/取消静音测试。
- 弱网络或抖动模拟测试，如果后续有条件。

### 4.2 保持功能行为一致

迁移时首先保证 UxPlay 原来能工作的东西继续工作：

- AirPlay discovery 不变。
- 配对或认证行为不变。
- 发射端连接流程不变。
- 视频能自动开始。
- 音频能正常播放。
- 原有 CLI 参数继续可用。
- 原有窗口行为不出现明显倒退。
- 原有构建和打包流程继续可用。

nearcast 的新能力建议先通过参数或开关启用，不要一上来替换默认行为。

### 4.3 迁移流控能力

需要把 nearcast 的流控概念映射到 UxPlay/GStreamer 链路中。

nearcast 侧关注：

- target render fps。
- input fps。
- render fps。
- queue depth。
- late frame。
- drop policy。
- keyframe request。
- latency budget。
- status snapshot。

UxPlay/GStreamer 侧需要重点研究：

- queue element 的 max-size-buffers。
- queue element 的 max-size-time。
- queue element 的 leaky mode。
- appsink/appsrc 的 backpressure。
- decoder 内部缓存。
- video sink 的 sync/drop/max-lateness 设置。
- GStreamer pipeline clock。
- 是否可以在协议层请求关键帧。

目标行为：

- 当渲染能力不足时，不积累几秒钟的旧帧。
- 优先显示较新的帧。
- 能看出帧是在哪一层被丢弃：
  - 输入前。
  - 解码前。
  - 解码后。
  - sink 调度时。
- 手动降低渲染 fps 时，不让延迟持续增长。

### 4.4 给 UxPlay 增加控制接口

如果 UxPlay 后续也要支持 WebSocket 控制，可以参考 nearcast 的命令模型。

建议方法：

- `uxplay.getStatus`
- `uxplay.setRenderFps`
- `uxplay.setFlowPolicy`
- `uxplay.requestKeyFrame`
- `uxplay.setMuted`
- `uxplay.stopCasting`

返回格式建议统一：

- `ok`
- `error.code`
- `error.message`
- 当前生效状态。

这样 nearcast 和 UxPlay 可以被同一套外部控制器管理。

### 4.5 UxPlay UI 策略

UxPlay 是否采用 nearcast 的三个按钮，需要单独评估。

可能方案：

- 采用和 nearcast 一样的三个按钮。
- 只保留热键和菜单。
- 只提供 WebSocket 控制，不做 overlay。
- 提供参数让用户选择是否开启 overlay。

如果采用三个按钮，需要保证：

- 不影响 GStreamer video sink 绘制。
- 不导致额外掉帧。
- 不影响全屏。
- 不影响鼠标/键盘原有行为。
- 可以通过参数关闭，用于性能 A/B 测试。

### 4.6 UxPlay 迁移验收标准

迁移完成前需要做 A/B 对比：

- UxPlay 原版。
- UxPlay 增加诊断但不改变流控。
- UxPlay 开启新流控。
- nearcast 当前 HID 版本。

对比指标：

- 首帧时间。
- 平均 fps。
- 掉帧数量。
- late frame 数量。
- 端到端延迟。
- 音频连续性。
- A/V 同步。
- CPU 占用。
- GPU 占用。
- 内存增长。
- 30 分钟稳定性。

发布门槛：

- 正常 AirPlay 连接场景没有倒退。
- 旧行为可以通过参数回退。
- 新流控在过载情况下比旧行为更不容易积累延迟。
- 日志能解释为什么发生掉帧或卡顿。

## 七、通用诊断和性能工作

### 7.1 日志策略

日志要有用，但不能拖慢渲染。

原则：

- 默认不对每一行日志做 `FlushFileBuffers`。
- 崩溃、退出、关键 checkpoint 时 flush。
- 每 5 秒定期 flush 一次。
- 视频线程、音频线程不要同步刷盘。
- 高频 stats 可以先聚合，再由低优先级线程写出。

需要覆盖的 checkpoint：

- 进程启动。
- 命令行参数解析完成。
- 日志文件创建完成。
- HID 枚举完成。
- HID 打开成功。
- AXTP session 建立。
- video stream 打开。
- audio stream 打开。
- 解码器创建。
- D3D device 创建。
- swap chain 创建。
- 首帧输入。
- 首帧解码。
- 首帧 present。
- stop 开始。
- stop 完成。
- 崩溃 handler 触发。

### 7.2 性能目标

短期目标：

- 1080p25 稳定播放 30 分钟。
- 无持续 queue 增长。
- render fps 和目标 fps 基本一致。
- `--no-overlay` 下性能接近历史最稳定版本。
- 默认日志不造成明显掉帧。

中期目标：

- 1080p30 稳定。
- 常见 resize/fullscreen 不明显卡顿。
- CPU 占用稳定。
- GPU present 稳定。
- 长时间运行内存稳定。

长期目标：

- 1080p60 或更高码率场景下尽量接近商业投屏接收端体验。
- 自动根据压力调整 drop 策略。
- 更清晰地区分 transport 卡顿、decode 卡顿和 render 卡顿。

### 7.3 测试矩阵

每个重要版本建议测试：

- overlay 开。
- `--no-overlay`。
- 正常 fps。
- 10fps 手动 cap。
- 静音。
- 音频禁用。
- 普通窗口。
- 无框窗口。
- 最大化。
- 全屏/恢复。
- resize。
- stop/restart。
- HID 断开/重连，如果硬件支持。

## 八、CI 和发布

当前仓库已经有 Windows build/release 的基础，后续需要保持：

- 每次 push 能构建 Windows x64 Release。
- tag 发布能生成 zip。
- zip 中包含 exe、pdb、README、ROADMAP、config、必要脚本。
- 版本号和 tag 对应清楚。
- 重要版本保留性能对比记录。

建议后续增加轻量测试：

- 命令行参数解析测试。
- WebSocket JSON-RPC 解析测试。
- `MediaCore` 流控状态更新测试。
- `--no-overlay` 启动路径测试。
- 日志路径和 flush 策略测试。

## 九、优先级 backlog

### P0：最优先

- 完成 HID/AXTP end-to-end 稳定性。
- 确认 HID 打开、AXTP session、video/audio stream 全链路日志。
- 确认视频队列和音频队列有上限。
- 确认 late frame drop 能工作。
- 增加 `nearcast.getStatus`。
- 增加 `nearcast.setRenderFps`。
- 验证 25fps 输入降到 10fps 渲染。
- 确保 render stats 不在视频线程同步刷盘。
- 保留 `--no-overlay` 作为性能 A/B 开关。

### P1：重要

- 完成三个 UI 控制按钮的视觉优化。
- 完成高 DPI 下按钮清晰度验证。
- 增加 `nearcast.setFlowPolicy`。
- 增加关键帧请求防抖和计数。
- 增加长时间运行的 handle/thread/memory 观察方法。
- 建立 UxPlay 当前行为基线。

### P2：后续增强

- 增加更丰富的画面诊断 overlay。
- 给 UxPlay 增加 WebSocket 控制能力。
- 给 UxPlay 增加可选新流控模式。
- 抽象 nearcast 和 UxPlay 共用的控制协议文档。
- 研究更自动化的压力自适应流控。

## 十、开放问题

这些问题后续需要边做边定：

- WebSocket 私有方法应该统一用 `nearcast.*`，还是设计成更通用的 `media.*`？
- `fps=0` 应该表示不限制，还是非法参数？
- 手动 fps cap 时，应该在解码前丢帧还是解码后丢帧？
- 关键帧请求在不同发射端协议下应该如何实现？
- UxPlay 的流控应该主要放在 GStreamer queue、sink，还是协议控制层？
- UI overlay 是否应该在 nearcast 和 UxPlay 之间共用？
- UxPlay 是否应该默认开启 overlay，还是只通过参数开启？

## 十一、建议的近期执行顺序

建议接下来按这个顺序做：

1. 先稳定 HID 打开、AXTP session、video/audio stream、render 的完整链路。
2. 补齐关键 checkpoint 日志，让崩溃或白屏能定位到具体阶段。
3. 确认基础流控：队列上限、late drop、关键帧请求。
4. 增加 `nearcast.getStatus`。
5. 增加 `nearcast.setRenderFps`，先验证 10fps。
6. 优化三个 UI 按钮，完成无黑边 overlay 布局。
7. 对比 `--no-overlay` 和 overlay 开启状态下的性能。
8. 审计 UxPlay 当前行为和性能基线。
9. 把控制接口迁移到 UxPlay，先通过参数隐藏。
10. 把流控策略迁移到 UxPlay，并和原版做 A/B 测试。
