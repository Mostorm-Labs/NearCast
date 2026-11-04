# NearCast Touchback Unified Protocol Design

日期：2026-11-02
状态：合并审核稿，待用户批准后进入实现计划
基线：最新 `main`

本文合并 WebCast 接收端 Touchback、Launcher ControlPlane，以及
NearCast → NA20 → NT10 的 HID Touch stream 设计。它是唯一的协议审核入口。
AXTP 正式 method、event、capability、schema 和 error ID 必须由 registry
分配并生成；NearCast 不在本地手写临时数字 ID。

## 1. 目标和范围

Touchback 按投屏路隔离。首版先在 WebCast 验证，随后复用同一套 AXTP
Touch stream 语义接入 HID：

```text
WebCast: Tauri sender ⇄ WebRTC control DataChannel ⇄ NearCast receiver
HID:     NearCast → AXTP touch stream → HID write → NA20
         → opaque relay → NT10 → Windows HID mouse input
```

目标是实时控制每一路 Touchback、保持现场确认、低带宽传输，并在退出、
重连、超时、失序或队列溢出时释放所有 contacts/buttons。AirPlay 不声明
Touchback，也不发送点触数据。

非目标：本次不实现 AirPlay Touchback、UAC 安全桌面绕过、mDNS 授权、
逐帧应用 ACK、OS 注入结果回执，也不把 WebRTC/Tauri/产品策略放进 AXTP
Core。NearCast 依赖方向保持：

```text
NearCast product host → Axent contracts/adapters → cpp-runtime AXTP
```

## 2. 画布与 Touchback 的收敛方案

本次采用“全局画布设置 + 逐路 Touchback 质量偏好 + 逐路几何版本”的方案。
它保留画布资源的共享语义，也不会把某一路开启 Touchback 误当成全局视频
质量开关。

考虑过的方案：

1. **Touchback 开关直接联动 1080p**：会在开启反控时触发编码重协商、关键帧
   等待和带宽增长；发送端不支持时还可能把放大后的画面误报成 1080p，因此
   不采用。
2. **每一路独立画布**：会重复占用合成资源，并使同一接收窗口的布局、坐标和
   渲染状态出现多套真相，不采用。
3. **全局画布设置，Touchback 按路请求质量，帧绑定几何版本**：画布由统一
   ControlPlane 管理，`resolutionPreference` 只影响对应 target，Touch frame
   绑定已应用的 `canvasRevision`/`geometryRevision`。这是本协议采用的方案。

画布配置不属于 Touch stream 的模式协商；`touch`/`mouse` 仍只表示输入语义。
接收端画布设为 1080p 也不会把发送端的 720p 编码恢复成 1080p，只有发送端
明确接受分辨率请求时才会改变源视频质量。

## 3. 已选方案

### ControlPlane 双门控

接收端维护 `receiverOptIn`，Launcher 维护 `controllerRequested`：

```text
effectiveEnabled = receiverOptIn
                && controllerRequested
                && targetIsPresented
                && touchCapabilitySupported
                && protocol != airplay
```

本地 UI 和 Launcher 写入进入同一个 owner lane。任一门关闭时，先 fence
输入、清空 active contacts/待发送 move、发送幂等 `touch.reset`，再关闭
stream 并发布状态事件。lease 控制作为后续增强，不纳入首版。

### 统一 Touch stream

AXTP 定义 canonical Touch stream；WebCast 使用已认证的 WebRTC `control`
DataChannel 作为承载适配器；HID 使用现有 AXTP HID session 中的独立
touch stream。两种承载使用同一套 frame 语义、epoch、sequence、reset 和
归一化坐标，不建立第二条 WebSocket。

## 4. ControlPlane 合同

### 4.1 全局画布设置

画布设置通过以下 ControlPlane 方法管理，字段不重复 `presentation` 前缀：

- `cast.getPresentationSettings`：读取当前配置、应用中的画布和转换状态；
- `cast.setPresentationSettings`：按字段提交配置 patch，使用
  `expectedSettingsRevision` 做并发检查；
- `cast.presentationSettingsChanged`：设置提交、画布应用、失败和恢复时发布；
- `cast.getStatus(... include=["presentationSettings", "touchback"])`：在同一
  快照中返回画布和各路 Touchback 状态。

请求字段为：

```text
canvasMode: fixed | adaptive
canvasWidth: positive integer
canvasHeight: positive integer
canvasMaxWidth: positive integer
canvasMaxHeight: positive integer
expectedSettingsRevision: decimal-string | omitted
controlVersion: 1
commandId: opaque
```

默认值为：

```text
canvasMode = adaptive
canvasWidth = 1280
canvasHeight = 720
canvasMaxWidth = 1920
canvasMaxHeight = 1080
```

`fixed` 始终使用 `canvasWidth × canvasHeight`。`adaptive` 从默认画布开始，
按活动发送端实际尺寸增长，但不超过 `canvasMaxWidth × canvasMaxHeight`。
所有尺寸均按逻辑像素解释；实现必须拒绝非正数、超过平台上限的值，以及
`canvasMaxWidth/Height` 小于基础画布的组合。

画布状态至少包含：

```json
{
  "settingsRevision": "decimal-string",
  "canvasRevision": "decimal-string",
  "transition": "stable | rebuilding | waitingKeyFrame | applied | failed",
  "configuredCanvas": {"width": 1280, "height": 720, "mode": "adaptive"},
  "appliedCanvas": {"width": 1280, "height": 720},
  "reason": "string"
}
```

`settingsRevision` 在 ControlPlane 接受一个配置 patch 时递增；
`canvasRevision` 只在实际应用的画布快照改变时递增。`applied` 是一次原子
切换完成的可观察结果，随后状态可回到 `stable`；`failed` 保留旧的
`appliedCanvas`，并携带可诊断原因。接受请求不等于画布已经切换完成。

只有改变合成画布才进入 `rebuilding`/`waitingKeyFrame`。单纯改变接收窗口
大小或 sink 的缩放不应重建视频图，也不应制造黑屏。

### 4.2 逐路 Touchback 状态扩展

每个 presentation target 保存：

```text
receiverOptIn: bool          // 默认 false，不持久化
controllerRequested: bool    // Launcher 最近一次请求
effectiveEnabled: bool
requestedMode: touch | mouse       // 默认 touch；mouse 由 ControlPlane 显式设置
negotiatedMode: touch | mouse | null
modeState: inactive | negotiating | active | switching | unavailable
revision: decimal-string
reason: string
```

target 必须完整携带：

```json
{
  "runtimeInstanceId": "uuid",
  "target": {
    "session": {"id": "opaque", "generation": "decimal-string"},
    "slotId": "webcast-0",
    "bindingGeneration": "decimal-string",
    "lifecycleGeneration": "decimal-string"
  }
}
```

每个 target 的 Touchback 快照另外携带：

```text
resolutionPreference: inherit | prefer1080p
resolutionState: inherited | requesting | applied | degraded | unsupported
canvasRevision: decimal-string
geometryRevision: decimal-string
viewport: {
  canvasWidth, canvasHeight,
  contentX, contentY, contentWidth, contentHeight,
  sourceWidth, sourceHeight,
  rotation, mirror, fit
}
```

`resolutionPreference=inherit` 保持发送端当前编码分辨率，只根据已应用画布
调整接收端坐标空间；`prefer1080p` 通过 WebCast 控制信令请求发送端改为
1080p。发送端不支持或拒绝时返回 `degraded`/`unsupported`，不能仅靠接收端
放大画布伪造 1080p。这个字段不与 `setTouchbackEnabled` 绑定。

投屏码、peer 数组下标、IP、MAC、显示名称和 HWND 都不是 fencing 字段。
旧 target 只能得到 `STALE_TARGET`/`INVALID_STATE`，不能落到新 slot。

正式 AXTP registry 语义为：

- `cast.getTouchbackState`：查询指定 target 的三种状态、protocol、
  supported、revision、reason；
- `cast.setTouchbackEnabled`：只改变 `controllerRequested`；请求包含
  `controlVersion`、`runtimeInstanceId`、`clientInstanceId`、`commandId`、
  完整 target 和 `enabled`；
- `cast.setTouchbackMode`：设置指定 target 的 `requestedMode`，请求包含
  `mode: "touch" | "mouse"`。默认值为 `touch`。显式设置 `mouse` 后，
  对端必须确认支持 `mouse`，不能静默降级为 `touch`；
- `cast.setTouchbackResolutionPreference`：设置指定 target 的
  `resolutionPreference: "inherit" | "prefer1080p"`。它只请求视频质量，
  不改变 Touchback 门控或输入模式；发送端拒绝时返回 `degraded` 或
  `unsupported`；
- `cast.touchbackChanged`：owner lane 提交后发布，携带完整 target、三种
  状态、`requestedMode`、
egotiatedMode`、`modeState`、
  `resolutionPreference`、`resolutionState`、canvas/geometry revision、
  source、reason、revision 和 snapshot cursor；
- `cast.getStatus(controlVersion=1, include=["touchback"])`：返回每路
  Touchback 状态；
- `cast.getControlCapabilities`：返回可选 `touchback` capability section。

`accepted=true` 只表示请求进入 owner lane，不代表 `effectiveEnabled=true`
或 `modeState=active`。模式切换失败时，开关状态和模式状态分别返回，
不能把“Touchback 已开启”误报成“当前模式可用”。

发送端也可以通过已认证 WebCast control DataChannel 请求
`cast.setTouchbackEnabled`。该请求只改变接收端的 `controllerRequested` 门，
接收端必须用当前 BIND 的完整 target fence 校验后，由自己的 owner lane 发起
`input.openStream`/`input.closeStream`，并在对应 stream 结果完成后再回复发送端。
发送端不能把这个请求当作本地直接激活，也不能把 BIND 当作 active。
AirPlay、能力缺失、权限失败、失效 target、忙状态和错误字段分别映射到
AXTP 的 `NOT_SUPPORTED`、`PERMISSION_DENIED`、`STALE_TARGET`、`BUSY` 和
`INVALID_ARGUMENT/INVALID_STATE` 分类。mDNS 只提供设备候选，不授予控制
权限或替代首次设备指纹信任。

## 5. AXTP Touch stream

Touch capability 声明：

```text
kind: touch
direction: receiver_to_source
format: touch-batch-v1
reliability: ordered-reliable
maxBatchEvents: N
maxFrameBytes: M
maxContacts: K
inputModes: [touch, mouse]
```

文中的 `touch.openStream` / `touch.closeStream` 是 AXTP stream 操作的产品
shorthand，不是 `cast.*` 方法；在正式 AXTP registry 中登记为已有 `input`
domain 下的 `input.openStream` / `input.closeStream`，并由
`streamKind=touchback` 明确选择 Touchback 流。对应能力统一登记为
`input.stream`，其中 `formats` 声明 `touch-batch-v1`，而不是新增独立
`touch` domain。请求带完整
target、session/binding/lifecycle generation、slot、format、
`preferredMode`、`supportedModes`，以及当前已应用的
`canvasRevision`/`geometryRevision`。响应返回独立 `streamId`、`epoch`、
`acceptedMode`、对应的紧凑 revision token 和协商限制。
`input.closeStream` 终止 stream。

模式协商规则：

```text
默认：preferredMode=touch, supportedModes=[touch, mouse]
对端支持 touch：acceptedMode=touch
对端明确不支持 touch、但支持 mouse：acceptedMode=mouse
ControlPlane 显式 requestedMode=mouse：mouse 为 required mode；不支持则 unavailable
```

默认的 `touch` 是可回退的首选项；ControlPlane 显式选择的 `mouse` 是锁定
要求。任何一方未明确声明支持的模式都不能被推断或自动启用。

运行中切换必须在同一个 owner lane 内完成：

```text
modeState=switching
→ fence new events
→ send touch.reset and release local contacts/buttons
→ input.closeStream(streamKind=touchback)
→ input.openStream(streamKind=touchback) with the new preference/requirement
→ active(acceptedMode) or unavailable(reason)
```

切换期间不发送普通 Touch batch；失败不会自动改写成另一种模式。恢复
需要重新协商或由 ControlPlane 重新选择可用模式。
`touch.reset` 是可靠、有序、幂等的 stream control frame，清理所有
active pointers/buttons；它不是逐帧 ACK。

### 5.1 触控语义和手势策略分层

Touch stream 传输可复用的输入语义，不传输产品名称为“长按右键”或
“拖选文本”的高层手势。基础语义包括：

```text
contact: down / move / up / cancel
buttons: primary / secondary / middle 等按钮状态
wheel:   有符号滚轮增量
modifiers: Shift / Ctrl / Alt 等修饰键
```

`buttons` 的位定义由 AXTP codec 固定，至少表达 primary 和 secondary。
输入能力按 target 协商为 `touch` 或 `mouse`。`touch` 是当前简易版本：
接收端采集原始 contact 生命周期并发送 `down/move/up/cancel`。`mouse` 是
兼容 `touch` 输入的扩展版本：接收端先采集同样的屏上输入，再根据按压
时长、移动距离和滚轮手势转换为 primary/secondary/middle、drag、wheel
等鼠标语义，然后发送给发送端或 NT10。一个 stream 在一个 epoch 内只使用
协商出的单一模式；切换必须先 reset、关闭旧 stream 并建立新 epoch。

手势识别放在 NearCast 接收端的 presentation input owner，因为它拥有
按下时间、接收端坐标、viewport 和 target fence；发送端和 NT10 只执行已
确定的按钮语义。推荐规则：

1. `down` 后启动长按计时器，保存起点和 target generation；
2. 在阈值内释放且未超过移动 slop，发送一次 primary click；
3. 超过阈值仍在 slop 内，进入 `secondary-pending`；释放时发送
   secondary down/up，产生鼠标右键/上下文菜单；
4. 超过阈值后移动超过 slop，取消 `secondary-pending`，以起点发送
   primary down，后续 move 作为 primary drag，释放时发送 primary up；
5. cancel、失焦、隐藏、generation 变化或 stream 故障都发送 cancel/reset。

这样长按不移动可以表达右键，长按后拖动可以表达左键拖选文本。阈值、
slop 和 profile 属于 NearCast/Launcher 策略，不进入 AXTP Core；切换到
`touch` 时不做长按改写，由发送端或目标系统解释 contact。

### 5.2 画布、坐标和 stream 绑定

接收端先根据 `viewport` 把屏幕点转换为内容矩形内的归一化坐标：

```text
screen point
  → viewport-local point
  → rotation/mirror/fit transform
  → normalized x/y in [0, 65535]
```

`canvasWidth`/`canvasHeight` 定义合成空间，`contentX/Y/Width/Height` 定义
当前投屏内容在该空间中的矩形，`sourceWidth/Height` 记录源视频尺寸。帧不
携带窗口坐标，也不携带投屏码；它只能引用 `openStream` 已确认的画布和几何
版本。

`canvasRevision` 是全局已应用画布的十进制控制面版本；
`geometryRevision` 是 target 的 viewport/方向/缩放版本。二进制帧使用由
`openStream` 返回的 `canvasToken` 和 `geometryToken`（各 `u32`）压缩引用，
避免在每个事件中发送长字符串。token 在 `streamId + epoch` 范围内有效，
发生版本变化必须建立新 epoch；token 不能跨 target 或跨 runtime 复用。

接收端收到 token 不匹配的 batch 时直接丢弃并计数，返回控制面诊断
`STALE_GEOMETRY`（不是逐帧 ACK）；发送端不得把旧 frame 重放到新布局。

### 5.3 画布切换时序

画布改变时，所有受影响 target 进入 `modeState=switching`，但不清除用户的
`receiverOptIn` 或 Launcher 的 `controllerRequested`：

```text
settings patch accepted
→ transition=rebuilding
→ fence new touch events
→ cancel active contacts/buttons
→ send idempotent touch.reset
→ input.closeStream(streamKind=touchback)
→ prepare new canvas in background while old last frame remains visible
→ transition=waitingKeyFrame
→ receive a safe keyframe and atomically switch applied canvas
→ increment canvasRevision and each affected geometryRevision
→ input.openStream(streamKind=touchback) with new revisions and new epoch
→ transition=applied/stable, modeState=active or unavailable
```

切换期间不接受普通 Touch batch，因此不会把旧 viewport 坐标写入新画布。
如果重建或关键帧等待失败，旧画布继续显示；系统发布 `failed`，用旧版本
重新建立一个新 epoch 的 stream，保留已配置的门控状态。只有显式关闭或
target 失效才会把 `effectiveEnabled` 置为 false。

### WebCast 映射

WebCast 的 `control` DataChannel 是 AXTP Touch stream 的双向承载适配器，
Touchback 数据方向为 receiver → source。每条 DataChannel binary message
使用与 AXTP STREAM 相同的字节序和数据布局：先放标准 16 字节 AXTP STREAM
header，再放 `touch-batch-v1` payload；DataChannel 本身不新增第二套
Touch header。DataChannel 配置 ordered + reliable；建立/关闭的控制结果不
等于每个 touch frame 的 ACK。HID 流程不经过 DataChannel，使用同一 Touch
stream 语义的 AXTP HID transport。

### 二进制帧

正式 magic、字节序和 field ID 由 AXTP registry 锁定。首版 proposal：

```text
AXTP STREAM Header (16 bytes, big-endian)
  streamId u32, seqId u32, cursor u64

TouchBatchPayload Header (28 bytes, big-endian)
  magic u16=0x5442, version u8=1, kind u8=batch/reset/close
  flags u16, headerLen u16=28, epoch u32
  canvasToken u32, geometryToken u32
  eventCount u16, payloadLen u16, crc32 u32

TouchEvent (16 bytes, packed)
  contactId u16, phase u8 (down/move/up/cancel), buttons u8
  x u16, y u16 (normalized 0..65535), modifiers u16
  wheel i16, dtMs u16, recordFlags u16
```

`cursor` 使用 `monotonicUs`，`seqId` 是 AXTP STREAM packet sequence；
完整 generation 在 open/bind 控制帧中发送，Touch payload 用 `streamId +
seqId + epoch` 做紧凑 fencing。CRC 覆盖 TouchBatchPayload header（crc
置零）和 payload，不覆盖外层 AXTP STREAM header。未知 magic/version、长度、
CRC 或 flag 直接丢弃并计数。坐标是内容 viewport 的归一化坐标，由 NearCast
按呈现矩形/方向归一化，NT10 映射到目标分辨率。TouchBatchPayload 的多字节
字段遵循 AXTP v1 Big-Endian / network byte order。

`down/up/cancel` 必须按序保留；`move` 可按 contact 合并或丢弃过期值。
队列超限时不能静默丢失状态事件：清除待发送 move、发送 `reset`，停止
注入直到新 epoch 建立。

## 6. 可靠性和故障语义

Touch 快路径不使用逐帧应用 ACK。可靠性来自 WebRTC/AXTP 的 ordered +
reliable transport、sequence/epoch 检测、bounded queue 和失步后的
fail-safe reset。发现跳序、重复、epoch/generation 不一致、CRC 错误、
stream close 或 timeout 时：

```text
停止接受普通 move/up
→ 本地释放 active contacts/buttons
→ 尽可能发送幂等 touch.reset（不是 ACK）
→ 关闭或重建 touch stream
```

不跨 generation 重放 frame，媒体 stream 不因 Touch stream 关闭而重启。

## 7. NearCast、NA20、NT10 和 WebCast 责任

NearCast 负责双门控、逐路 owner、target fence、viewport 坐标、WebCast
DataChannel/AXTP adapter，以及禁用、退出、布局变化、隐藏、重连和异常
时的 reset。接收端左上角按钮只修改 `receiverOptIn`；顶栏/浮窗仍是本地
UI，鼠标首版保留给接收端导航；Escape、焦点丢失、隐藏/最小化退出模式。

NA20 是 HID transport 中继，不新增 relay capability：透传 envelope、
epoch、sequence、reset、close，保持顺序，不修改坐标/buttons/phase/wheel，
并报告 transport 错误。

NT10 是 Touch-to-HID 终点：校验 stream/epoch/sequence/generation，把归一
化坐标映射到桌面，维护 contact/button/wheel 状态，并在 reset、timeout、
disconnect、generation change 或 gap 时发送释放报告；同时暴露 accepted
sequence、gap/reset count 和 HID injection error diagnostics。

Tauri sender 只对已认证、已绑定且 capability 支持的 WebCast peer 执行
Windows Pointer Injection；注入失败不能伪装成 `effectiveEnabled=false`。

## 8. AXTP/Axent 登记和实施顺序

AXTP registry 需要在 `input` domain 登记 `input.stream` capability、
`input.openStream`/`input.closeStream` 的 Touchback streamKind 分支、`touch-batch-v1` 和
reset/close codec、方向、target/generation schema、错误绑定及 conformance
vectors。Touch payload 必须位于标准 16 字节 AXTP STREAM header 之后，不能
重新定义 STREAM header。之后更新 cpp-runtime 生成物、Axent public contract
和子模块锁定；NearCast 才绑定正式生成的 contract，不能复制 generated ID。

实施顺序：

1. 你审核并批准本文；
2. AXTP owner 登记正式名称、field ID、codec 规则和 conformance；
3. 更新 cpp-runtime/Axent；
4. 更新 NearCast ControlPlane、双门控 owner 和 WebCast adapter；
5. 更新 NA20 relay、NT10 Touch-to-HID 和 Tauri sender；
6. 完成 Windows、设备链路、单路/双路/重连真机验收。

## 9. 验收矩阵

- ControlPlane：本地关/远程开、远程关/本地开、两者开、双路隔离、
  stale target、slot reuse、runtime restart、权限和 AirPlay 拒绝；
- Presentation：固定/自适应画布、默认和最大尺寸校验、设置版本 CAS、
  实时修改、`rebuilding`/`waitingKeyFrame`/`applied`/`failed` 状态、旧帧
  保留、无黑屏切换和失败后的旧画布恢复；
- WebCast：二进制 golden vectors、CRC/边界/未知版本、text 与 binary
  隔离、DataChannel close/gap/队列溢出、媒体不受影响；
- Geometry fencing：旧 `canvasToken`/`geometryToken` 被拒绝、画布切换触发
  reset/新 epoch、双路 target 独立 viewport、旋转/镜像/fit 坐标映射；
- NA20/NT10：字节顺序透传、坐标/按钮/滚轮、reset/release、断线/超时/gap；
- Resolution preference：`inherit`、发送端接受 `prefer1080p`、
  `degraded` 和 `unsupported`，且不改变另一投屏路；
- 工程：受影响 Windows target/test、AXTP boundary check、`git diff --check`
  和 clean recursive checkout validation。
