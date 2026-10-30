# NearCast WebCast Touchback 设计

日期：2026-10-30
状态：用户已批准方案；分支已实现接收端 codec、逐路路由与 DataChannel 集成。AXTP 正式 registry 与 Axent 合同尚未登记完成，当前二进制布局是分支联调协议，不能作为已发布 AXTP 规范或 HID 兼容性承诺。

## 1. 意图与范围

NearCast 需要让发送端对每一路投屏单独发送点触/鼠标反向控制。首个可交付版本只覆盖 WebCast：发送端封装为 Tauri 客户端，接收端沿用现有 WebRTC `control` DataChannel，点触语义进入 AXTP，DataChannel 只承担已经协商好的 touchback 数据。验证 WebCast 的会话隔离、延迟、重连和安全边界后，再把相同 AXTP 合同接入 HID。

本设计基于 `origin/main` 的 `codex/touchback-webcast` 分支。现有 `WebCastSignaling` 已按 `PeerKey{id,generation}` 管理 peer，`GstWebRtcReceiver` 已轮询控制消息和媒体，`WebCastReceiverProvider` 为每个 peer 建立独立 `SessionKey`，因此可以在不改变共享媒体运行时的前提下增加一路触控 owner。

## 2. 目标、非目标与反目标

### 目标

* 每个 WebCast peer 都有独立 touchback 会话和独立生命周期；旧 peer 的迟到数据不能作用于新 peer 或其他投屏路。
* AXTP 定义可复用的 capability、绑定、生命周期、序号、重置、能力协商和错误语义；NearCast 只实现产品路由、权限、坐标映射和呈现策略。
* 使用已有 WebRTC DataChannel 传输触控事件，并使用有界、低开销、可批量的二进制定长帧。
* AirPlay 明确声明不支持 touchback，既不发送点触数据，也不因存在 AXTP capability 而伪装成支持。
* Tauri sender 封装 `cast.nearhub.us` 的投屏流程，支持局域网设备发现和向指定 WebCast 路由发送触控；发现、认证、投屏码和触控权限相互隔离。
* 断线、重连、数据丢失和队列溢出都能恢复到明确状态，不留下卡住的 active contact。

### 非目标

* 本阶段不实现 HID 发送或 HID 点触注入，不修改 AirPlay/UxPlay 协议。
* 不把 GStreamer、WebRTC、mDNS、Tauri UI 或 NearCast 产品策略放进 Axent Core/cpp-runtime。
* 不改变现有媒体时钟、音频策略、呈现容量、下屏 retention 或 WebCast 信令认证语义。
* 不以浏览器的本地网络权限、公开 IP 或 mDNS 名称代替房间/设备授权；不允许云网页静默扫描局域网。

### 反目标（失败即停止发布）

* 触控消息没有完整目标 fencing，能够落到复用槽位或另一条投屏路。
* AirPlay 被报告为可点触，或在 AirPlay 链路发出点触数据。
* 仅收到 `down`/`move` 后因丢包永远保持按下；重置不能清除 active contact。
* DataChannel 的 JSON/AXTP 控制消息和 touchback 原始帧混用，导致未知消息被误解释或旧 sender 被提升权限。
* 在 NearCast 中临时编造 AXTP method/event/ID，或直接 include cpp-runtime 生成头。

## 3. 约束与已选方案

### 3.1 方案比较

1. **AXTP 语义 + WebRTC DataChannel 二进制承载（选定）**：AXTP 规定 capability、session binding、序号、重置和错误；WebCast 复用已建立的 `control` DataChannel，按每路 peer 发送二进制 touchback frame。优点是无新传输连接、每路天然隔离、带宽和延迟低；代价是需要 AXTP 正式注册和 DataChannel codec。
2. **AXTP JSON 事件直接走 DataChannel**：实现快且便于抓包，但每个 move 都有 JSON key/type 开销、JS/浮点解析成本高，无法满足持续触控的带宽目标；只保留为调试/兼容 fallback，不作为首版数据面。
3. **另建 WebSocket/HTTP touchback 通道**：可独立演进，但会重复认证、重连和每路路由，触控与媒体生命周期容易分叉，也违反“首版走 WebCast DataChannel”的决策。

选定方案的原则是：**AXTP 是 canonical 语义的归属，DataChannel 是 WebCast 的承载适配器**。当前分支的集成用于验证，不代表已注册 AXTP wire；正式发布和 HID 推广仍需完成 registry、cpp-runtime codec 与 Axent 合同适配。

### 3.2 分层归属

* AXTP/cpp-runtime：正式 capability、schema、wire ID、版本、错误绑定、二进制记录的字段编码规则和 conformance vectors。不能包含 `WebCast`、`AirPlay`、Tauri 或 NearCast policy。
* Axent：公开 touchback contract、能力查询、session lease/adapter/provider；公有头不暴露 cpp-runtime 类型。
* NearCast：把 WebCast `PeerKey`/provider `SessionKey` 绑定到 touchback owner，做坐标映射、目标权限、队列策略、AirPlay 拒绝、日志脱敏和生命周期 fencing。
* Tauri sender：桌面采集/点触 UI、设备目录选择、WebCast 建连、AXTP capability 解释和二进制编码；不得自行推断目标或跨路复用 token。

## 4. AXTP canonical 合同草案

以下名称和字段是待 AXTP registry 审批的 schema 草案，不是已分配 ID。不能在 NearCast 内复制一套临时数字协议。

### 4.1 能力与版本

能力查询返回：

* `touchback.controlVersion`（首版为 1）和支持的 codec/profile 列表；
* `transportProfiles`（WebCast DataChannel 二进制 profile）；
* `protocols`/`receiverCapabilities`，其中 WebCast 可为 `touchback`，AirPlay 必须明确缺少该 capability；
* `maxFrameBytes`、`maxBatchRecords`、`maxInFlightFrames`、`maxContacts`、`resetIntervalMs`、`maxQueueBytes` 等有界限制；
* 坐标空间声明（content pixels、normalized 16.16 或两者）及显示方向/镜像约束。

未知版本、profile 或字段返回 AXTP `not_supported`/`invalid_argument`，不能成功但忽略 touchback。

### 4.2 会话绑定与生命周期

Touchback bind/lease 至少包含：`runtimeInstanceId`、`session.id`、`session.generation`、`slotId`、`bindingGeneration`、`lifecycleGeneration`、`bindingToken`、`expiresAt`。其中 session/generation 来自现有 WebCast provider，slot/binding/lifecycle 来自 Unified 呈现捕获；`bindingToken` 是每次 bind 生成的不透明值，不使用投屏码、MAC 或数组下标。

AXTP 语义包括 `bind`、`unbind`、`reset` 和 `touchback.status`（名称待登记）。绑定成功后双方确认同一 generation；任何 generation、runtime 或 token 不匹配都返回 stale/invalid state 并丢弃数据。重连不得把旧 bind 自动迁移到新 generation。

### 4.3 事件与序号

每条数据记录带 `sequence`，按绑定单调递增；一个 batch 带 `batchSequence`、`recordCount` 和 `flags`。序号重复忽略，跳号触发接收端进入 desynchronized 状态并要求 reset。`reset` 带新 epoch、原因和可选的 active-contact snapshot；完成 reset 前不接受普通 move/up。

操作回执区分 `accepted`、`applied`、`stale`、`busy`、`not_supported`、`invalid_state`、`unknown_outcome`。回执只说明协议/逻辑状态，不声称 OS 注入或用户实际看到的效果。

## 5. DataChannel 二进制帧

### 5.1 通道和封装

继续使用每个 peer 的 `control` DataChannel。现有 JSON WebRTC signaling/control 消息保持兼容；AXTP touchback 的 capability、bind、reset、ack 以及触控 batch 都映射到这个已认证的 DataChannel：控制记录使用同一帧格式的 `kind=capability/bind/reset/reset-ack/ack`，触控记录使用 `kind=batch`。因此不存在第二条 touchback WebSocket，也不存在把 WebRTC signaling JSON 当成 AXTP touchback 的隐式转换。收到 text 仍按已有 WebCast signaling 规则解析，收到 binary 不是 JSON，未知 magic/version 直接丢弃并计数，不尝试猜测。

建议 canonical little-endian 帧（最终字节布局由 AXTP codec 注册确定）：

```text
Header (28 bytes)
  magic       u16   = 0x5442 (TB)
  version     u8    = 1
  kind        u8    = batch / reset / reset-ack / ack / capability
  flags       u16   compressed / has-timestamp / has-snapshot
  headerLen   u16
  epoch       u32   bind epoch (changes on bind/reset)
  sequence    u32   first record sequence
  recordCount u16
  reserved    u16   = 0
  payloadLen  u32
  crc32       u32   header-with-zero-crc + payload
Records (fixed 16-byte base, optional extension selected by flags)
  contactId   u16
  phase       u8    down / move / up / cancel
  buttons     u8
  x           u16   normalized unsigned 0..65535
  y           u16   normalized unsigned 0..65535
  modifiers   u16
  dtMs       u16   saturating delta from previous record
  recordFlags u16
  reserved    u16   = 0
```

`headerLen` 必须等于 28，`payloadLen` 必须等于 `recordCount * 16` 加上已声明的扩展长度；CRC 覆盖 header（将 crc 字段置零）和 payload。帧头的 `sequence` 是 batch 中第一条记录的序号，记录序号按数组位置隐式递增，不在每条记录重复存储。接收端用 `(epoch, sequence + index)` 检查重复和跳号；实现不得把一个字段解释成两种粒度。

首版只发送 0..65535 的归一化内容坐标，避免不同 DPI 下像素尺寸溢出；发送端在内容 viewport 内计算，接收端按当前呈现矩形反归一化。若需要精确像素或压力/倾角，使用后续 capability-negotiated extension，不改变 base record。

`down`/`move`/`up`/`cancel` 不能跨 batch 乱序。`cancel` 等同于释放该 contact；`reset` 清理所有 active contacts。批量上限和字节上限由 capability 声明，超过限制返回 `busy` 或分批发送，不静默截断。

### 5.2 可靠性和带宽

DataChannel 默认可靠有序。发送端以 8–16 ms 聚合 move，单个 batch 尽量容纳同一帧内多个 contact；重复位置可合并，但不得合并改变 phase 的记录。只在 bind、reset、异常或周期性 fence 时发送完整 active-contact snapshot。CRC 用于早期拒绝损坏帧；不启用压缩，除非双方 capability 明确同意。

发送队列按 frame 数和字节双重有界；排队满时优先丢弃尚未发送的 move，保留 down/up/cancel，并立刻发 reset，防止状态卡住。接收端检测 gap、epoch 变化、超时或 owner 退场时发 reset request；在 reset-ack 前停止注入。

## 6. WebCast 接收端集成

触控方向与媒体方向相反：发送端采集媒体并创建 DataChannel，NearCast receiver 在本地呈现窗口收到用户点触后向该 DataChannel 发送 touchback batch；Tauri sender 只接受绑定到自己 WebCast peer 的 binary frame 并执行输入注入。`GstWebRtcReceiver` 增加 binary DataChannel event 和发送操作（不把 codec 逻辑放进 GStreamer 回调），Poll 时把接收的控制记录交给 `WebCastUnifiedHost`，发送队列由 owner lane 排入 helper。`WebCastSignaling::ReceiveData` 继续处理 text；`SendData`/effect 增加 binary 变体但保留现有 JSON signaling。每个 `PeerKey` 只消费其已认证的 channel，不能从 payload 接受另一个 peer 的身份。

`WebCastUnifiedHost` 在 provider 报告 session 进入 presented 后创建 bind，并保存 `PeerKey -> SessionKey -> slot/binding/lifecycle` 的 owner 记录。来自本地呈现窗口的触控在同一串行 owner lane 检查 generation/token、序号和 session eligibility 后编码并发送；来自 sender 的 capability/ack/reset 在同一 lane 校验。退出、下屏、重连和 WebRTC channel close 首先 fence owner、清空 active contacts 和发送队列，随后销毁 helper。迟到 callback 只增加诊断计数。

坐标映射使用当前 peer 的内容 viewport 和 Unified slot 的呈现矩形：先把 NearCast 窗口客户区点触转换为 slot 内部坐标，再按发送端声明的 content orientation/镜像规则归一化并裁剪到有效区域。布局 settling、窗口隐藏或 slot 未占用时暂停发送并要求 reset；不把桌面屏幕坐标直接当成内容坐标。Tauri sender 端按 capability 选择 Windows Pointer Injection API（`InitializeTouchInjection`/`InjectTouchInput`）执行 contact 生命周期；首版不回退为未经声明的鼠标点击，API 不可用时 capability 关闭并返回 `not_supported`。

## 7. Tauri sender 与局域网发现

Tauri 客户端复用 `cast.nearhub.us` 的 WebCast 会话逻辑，不复刻接收端认证。它既负责媒体采集，也负责接收 touchback binary frame 并调用 Windows Pointer Injection API。桌面 UI 显示有授权的设备目录、投屏码/房间状态、当前 capability 和触控开关；每个设备条目保存 opaque discovery ID、display name、endpoint、lease、capabilities 和 expiry，不保存明文 token 到普通日志。

NearCast 本地 WebCast backend 发布 DNS-SD/mDNS 服务（建议 `_nearcast._tcp`，TXT 仅放版本、opaque device ID、display capability、HTTPS/WSS port；不放投屏码、token 或 IP 以外的私密信息）。注册/注销与 backend 生命周期绑定，TTL 有界，网络接口变化重新发布。mDNS 只是发现提示，Tauri 仍需通过 TLS/房间代码或已授权 cloud scope 完成认证。云网页不得依赖浏览器直接读取 mDNS，也不得扫描地址段。

实现按两个可验收阶段推进：第一阶段完成 AXTP codec/conformance fixture、NearCast WebCast binary send/receive、每路 fencing/reset 和 native sink 接口；第二阶段在同一分支接入 Tauri sender、Windows Pointer Injection 和 mDNS lease。只有 AXTP registry 确认正式名称/ID 后才把 fixture 接到生产 Axent adapter；此前不编造 wire ID。

## 8. AirPlay、权限与隐私

AirPlay receiver/provider 不声明 `touchback` capability，control plane 对 AirPlay target 返回 `not_supported`。任何来自 Tauri 的触控尝试在发送前按 protocol 拒绝；接收端也做第二道拒绝。日志只记录 opaque session ID、frame kind、计数和错误分类，不记录投屏码、token、SDP/ICE、坐标原始流或截图。

触控必须由发送端用户和接收端用户分别显式打开；默认关闭。设备发现与点触授权分离，切换设备、代码轮换、窗口隐藏、停止共享和应用退出都撤销 bind。Tauri 只在当前用户启用的、已认证的 WebCast session 上执行注入，不提供“全局控制所有屏幕”操作。

## 9. 测试与验收门槛

### AXTP/Axent

* schema/ID/codec 通过 AXTP registry、生成器和 conformance vectors；旧客户端忽略新 capability 时保持兼容。
* 端到端验证 bind/unbind、epoch/generation fencing、序号重复/跳号、reset、能力不支持、busy 和 unknown outcome。

### WebCast native

* binary frame codec golden tests：端序、边界坐标、CRC、批量上限、未知版本和损坏帧。
* 单路/双路同时投屏：A 的 down/move/up 只到 A；A 退场后迟到 frame 不影响 B；slot 复用需新 bind。
* 丢失 up、DataChannel close、重连、布局变化和队列溢出都在有界时间内 reset active contacts。
* 真实 WebRTC DataChannel 与现有 H.264/Opus media 并行；text signaling 与 binary frame 不互相污染。

### Tauri/mDNS

* 发现条目租约、接口切换、注销和重复设备；错误 endpoint、过期 lease、未经授权的 room/code 均拒绝。
* 触控开关、每路选择、AirPlay target 禁用和退出清理；不把 discovery 当作授权。

### 产品验收

Windows 受影响 target/test、AXTP boundary check、`git diff --check`、clean recursive checkout validation 必须通过。真机先测单路 WebCast 低延迟触控，再测双路隔离、重连和长稳；只有这些通过后才开 HID 设计。

## 10. Builder check 后的实现者决定

* 本文把 header 固定为 28 字节、base record 固定为 16 字节，并把 record sequence 定义为 batch 起始序号加数组索引。
* capability、bind、reset、ack 和 batch 都在同一条已认证的 `control` DataChannel 上使用 AXTP codec；WebSocket 只承担既有 WebCast signaling。
* 点触方向是 NearCast 呈现窗口到 Tauri sender；Windows 首版只支持 Pointer Injection API，不偷偷降级成鼠标。

这些是实现约束，不是已注册的 AXTP wire ID。

## 11. 实施前置与开放决策

1. AXTP 所有者需要确认正式 method/event/capability 名称、field ID、codec endian/CRC 规则和 DataChannel profile 注册方式。
2. 需要确认 Windows 端最终 touch injection API（仅 WebCast 接收窗口客户区，还是系统级输入）及 DPI/旋转模型；本设计默认由 NearCast presentation owner 注入抽象 sink。
3. mDNS 服务名和 cloud discovery scope 需要与 `cast.nearhub.us` 服务端共同确定；本地发现不能先于授权模型上线。
4. 用户批准本设计后，下一步才创建实现计划并修改代码；在此之前只允许文档、AXTP 注册讨论和测试 fixture，不创建产品代码或 Tauri 工程。
