# WebCast 接入 Unified

## 范围与现有流程

首版复用现有 `wss://cast.nearhub.us/` 云端信令和网页发送端，不启动
Electron 播放窗口，不在 NearCast 中复制后台服务。本地 HTTPS 与信令回退后续接入。
未显式配置端口时使用 WSS 默认端口 443，保留系统证书和主机名校验。

参考实现为 NearHubLauncher `33febad3e52a5ff655f27d38f3df08c61a06b50e`，
以及用户提供的《Webcast Signaling API》导出与完整时序图。
`packages/main/src/modules/webcast` 管理生命周期和接收窗口，真正的
PeerConnection 在 renderer 的 `CastController`，房间规则在
`packages/webcast-service`。NearCast 复用业务协议，不迁入 Electron 运行环境。

| 阶段 | 兼容行为 | NearCast 所有者 |
| --- | --- | --- |
| 连接、建房 | `role=receiver`、`reconnection_token`、`create_room`、`created` | WebCast 信令层 |
| 入房、投屏码 | `joined` 通知包含发送端 ID；随后 `code_updated` 轮换投屏码 | 信令层；产品 UI 展示当前码 |
| 首次协商 | 发送端可能只建立 DataChannel，首次 offer 经 WebSocket | 每发送端独立的 WebRTC 会话 |
| 开始采集 | 添加媒体轨道后再次协商，DataChannel 优先，WebSocket 回退 | WebRTC 会话与信令层 |
| 媒体就绪 | 抖动/RTCP 时钟恢复后输出 H.264 AU 与音频 PCM | WebCast provider → 共用时间映射 → Unified |
| 下屏 | 本地立即隔离；DataChannel `leave` 加后台 `kick_member` | 共用保留策略 → WebCast 协议所有者 |

`joined.userId` 是发送端，不可覆盖接收端自身的 `userId`。接收端回复
必须携带自己的房间上下文与目标发送端 `targetId`。没有媒体的已入房连接不算
上屏，不改变音频焦点，也不触发共享 FIFO 替换。

## 分层落地

1. 云信令基础层：有界 JSON、房间与成员身份、投屏码、心跳、会话恢复、
   DataChannel 封装和原生安全 WebSocket。`WebCastSignalingProbe` 只验证这一层，
   主动拒绝发送端，不接收或播放媒体。
2. 原生 WebRTC 会话：每发送端独立 `webrtcbin`、ICE/DTLS/SCTP、`control`
   DataChannel；兼容先建通道再加轨道、换源和 ICE 恢复。首版协商 H.264 和 Opus，
   在协议 helper 内将 Opus 解成明确格式的 S16LE PCM。其他编码不能冒充已经支持。
3. Unified provider 与共用宿主：恢复后的媒体时间跨入 provider，交给共用
   SessionTimeMapper；沿用共享准入、布局引擎、音频策略、逐路按钮与退出逻辑。
   不建立额外物理音视频输出，不重复应用协议抖动恢复和产品缓冲延迟。
4. 现有网页发送端联调：单路画音、双 WebCast、HID/AirPlay/WebCast 混合、
   换源、独立暂停/退出和重连。信令成功不替代这些媒体验收。

基础接口仍不自动启动云连接，不改变既有 HID/AirPlay 默认启动方式。
`AirPlayUnifiedReceiver --with-webcast` 是第二、三层的显式联合测试入口；
`WebCastSignalingProbe` 仍然仅验证元数据，不能用于画音测试。

## 会话恢复与退场

WebSocket 回调携带 socket epoch；原生媒体和 DataChannel 回调携带发送端
ID 与本地 generation。旧连接、退场会话及复用槽位的迟到回调都必须失效。
每条 PeerConnection 只消费自己认证的 DataChannel，不能从消息体接受其他路身份。

异常 WebSocket 断开不直接判定 P2P 媒体失败。重连使用内存中的 token，
等待服务端 `restored` 确认同一个房间和接收身份后再恢复 WebSocket 协商。
等待确认超时或身份改变时，先退场旧会话，再建新房间，不能复用旧媒体身份。
已经存活的 P2P DataChannel 不依赖 WebSocket 的暂时恢复状态。
`restored` 不携带投屏码，恢复后请求 `refresh_code`。

接收端下屏先使本地 generation 失效，同时通知对端和后台。后台离线时，
先记有界待踢记录，恢复同一房间后再发送 `kick_member`。待后台 `member_left`
确认前不让同一个成员 ID 重新建会话。DataChannel `leave` 只通知本地退场，
不冒充后台已移除成员。仅凭静态画面、无音频或暂时没有数据不能推断离线。

## 容量与安全

可见容量继续由 Unified 管理。云房间的接入预算与可见容量分离：默认最多
32 个已配对或正在协商的成员，为最多 16 个可见源留出新会话准备余量。
否则在新源尚未 MediaReady 时，后台房间 FIFO 就可能提前踢掉健康旧源。
接入超额时拒绝新成员，不靠扩大可见容量过测；后续媒体 helper 仍需独立资源预算。
如果后台没有应用请求的接入预算，先请求 `update_max_members`，确认前不开放会话。

单条信令最多 1 MiB、最多 32 层嵌套。只接受当前房间和已知成员的合法信令。
投屏码、token、SDP、ICE 以及带 token 的 URL 不写普通日志。文档访问密码不进入
源码或证据。原生传输禁止远程明文 `ws://` 和重定向，不关闭 TLS 校验；
数值 loopback 明文入口仅供隔离传输测试，探针 CLI 不提供该开关。

## 验证边界

`WebCastSignalingTest` 验证身份、轮换码、双路隔离、迟到回调、恢复门禁、
DataChannel 再协商封装、退出与恶意输入。`WebCastTransportTest` 使用真实
WinHTTP 与隔离 loopback WebSocket 验证握手、分片、有界消息和阻塞接收取消。
云端短测只证明当时的连接和房间行为；不证明浏览器编码兼容、可见图像、
音质、延迟或混合投屏已经完成。

## 原生媒体落地（NC-WC-M01）

实现路径：`WebCastUnifiedHost` 串行管理云端房间和每发送端
`GstWebRtcReceiver`；后者在独立 `webrtcbin` 内完成 ICE、DTLS/SCTP、RTP
恢复、H.264 depay/parse 和 Opus 解码。视频输出 AnnexB AU，音频输出
48 kHz 双声道 S16LE PCM，交给 `WebCastReceiverProvider` 的公平有界工作队列，
最终使用注入的同一 `HidConcurrentPresentationRuntime`。没有第二个物理输出。

远端 DataChannel 的 `prepare-data-channel` 早于 DCEP OPEN 中的 label 解析，
此时只安装回调，在 `on-open` 校验 `control` 后才接受消息。兼容网页先建立
data-only P2P，之后通过 DataChannel 再协商音视频；通道不可用时回退 WSS。
只支持协商 H.264/Opus；不支持的编码明确退场，不当作 H.264 解释。

时间 DTO 使用 `RecoveredSessionTime`，不是 HID cursor，也不是 AirPlay NTP。
helper 以 sample TIME segment 恢复运行时间，并用自己的 pipeline clock 计算
已经花掉的时长；provider 只追加同一个 steady-clock 下的交接排队时长。
共用 mapper 从既有 presentation lead 中扣除该时长（最低零），保持同一
会话音视频恢复时间差。不会直接相减两个时钟的绝对值，也不改变 HID/AirPlay
时钟、播放阈值、共享画布或音频策略。

每 helper 媒体队列最多 32 项/8 MiB，控制队列最多 128 项/2 MiB；
provider 每会话最多 32 个媒体项，总计 16 MiB，超额丢弃并标记后续 discontinuity。
网络交接队列最多 128 项/4 MiB。native helper 数量最多
`min(capacity + 2, 17)`，与云房间 32 个配对准备预算及 Unified 可见容量分开。
没有媒体的连接不占据可见槽位；布局、最新上屏自动音频、独占/混音和逐路
开声/下屏按钮均沿用既有策略。

退出先 fence/清队列，再由拥有的回收线程销毁 helper，避免一路退出直接在
主 Poll 中阻塞其他路。停止时先封 UI 和网络回调，join 所有 helper，再停止
provider 和共享 runtime。WSS 异常断开只对 WebCast 自身按 2～30 秒退避重连，
不影响 HID/AirPlay；恢复确认前禁止该 WSS 外发协商，存活 DataChannel 仍可工作。
接收端下屏会通知浏览器 `leave` 和后台 `kick_member`，并立即隔离旧 generation。

### 显式测试入口

在既有混合入口参数上增加：

```text
--with-webcast --webcast-url wss://cast.nearhub.us/
--webcast-code-file <新建的用户私有文件> --seconds 1800
```

只有启用 WebCast 的入口允许最多 1800 秒，旧入口仍最多 600 秒。
投屏码随后台 `code_updated` 轮换，可写私有展示文件；结束清空。不写普通 trace、
公开证据、hash manifest。该文件不能覆盖 receiver PEM 或 AirPlay 密码文件。
发送端为现有 `https://cast.nearhub.us/` 网页。真机首轮使用 Chrome/Edge，同网段
先验证单路屏幕/窗口及有声内容，再测双 WebCast 和混合源；浏览器系统音频是否
可采集取决于浏览器、系统和用户选择，不可只凭音频轨道数推断声音。

`WebCastNativeMediaTest` 使用生成媒体，不采集桌面/麦克风：验证真实 data-only
建连、DataChannel 再协商、H.264/Opus、双 peer 进入共享解码输出、单路退场与
迟到帧隔离；通过隔离 transport fixture 另验真实 owner 的建房、投屏码轮换、
token 恢复、WSS 断开期间 P2P 继续及接收端下屏。`WebCastRecoveredTimelineTest`
验证恢复时间差与排队补偿。它们不替代用户浏览器真机画面/听感验收。

当前限制：本地后台回退、TURN 凭据/NAT 全覆盖、4/9/16 路负载与长稳、完整浏览器
换源/暂停兼容仍需后续真机验证；普通 NearCast 产品默认启动尚未提升为 WebCast
默认开启。本阶段不把工程测试判为正式 Gate 或完整产品验收。

### 常驻测试投屏码（NC-UI-C01）

`--controls webview` 在同一个本地 WebView 中常驻顶部居中的投屏码栏，
与每路右侧淡入淡出的静音/下屏按钮独立。按客户区和 DPI 居中，小窗口自动换行；
不改变视频画布、布局模式、音频焦点或协议认证。无投屏时仍保留码栏。

WebCast 展示后台确认的最新 `pairCode`：保持既有入房时 `code_updated`，并在
每个新 peer generation 真正进入 Unified 可见呈现后额外请求一次 `refresh_code`。
仅入房或建立 data-only 通道不算上屏；连续媒体帧和既有会话恢复不重复触发。
请求本身不生成本地伪码，收到后台新码后替换显示。离线/恢复未确认时立即撤下旧码，
显示暂无有效码，不将已失效房间的码保留在屏幕上。

AirPlay 使用既有每次认证生成随机四位码的逻辑。选择接收端出现挑战后展示对应
attempt 的码；多台同时挑战分别显示编号。消费或超时后立即撤下，等待下一次连接
生成新挑战，不把已消费密码当成下一台的有效码。测试通过显式
`--airplay-password --password-file <用户私有新文件>` 启用，不提升产品默认。

所有码只通过内存投影到本地页面并以 `textContent` 显示，不拼接 HTML；
普通日志与公开证据不包含密码、投屏码、密钥、token、SDP/ICE 或其哈希。
关闭时先清空投影、撤下原生区域和页面，再退出媒体；迟到帧不能恢复码栏。
视觉证据仅使用假码，实际浏览器上下屏和听感仍需用户验收。

此前真机出现 WebSocket 重连后 WebCast 画面退场，本改动不修复传输断线原因，
也不以常驻码显示替代连续多路稳定性验证。

### 显式整晚挂机

`AirPlayUnifiedReceiver --until-closed` 取消测试入口的自动退出时限，供用户明确
授权的整晚测试；与 `--seconds` 互斥。启动记录 `untilClosed=true`、`maxSeconds=0`。
普通启动和 metadata-only 协议探针保持原有限时规则，后者不接受不限时选项。
关闭共享呈现窗口仍正常撤下 UI、停止协议与媒体并清理私有码，不自动重启。

### WebCast touchback（首版接收端）

WebCast 复用每个已认证 peer 的 `control` DataChannel 承载 AXTP touchback
二进制帧；WebSocket 仍只处理既有信令。帧使用固定 28 字节 little-endian
header、16 字节 base record、CRC32 和有界 batch。Bind 的 control payload
携带 runtime/session/token、slot、binding/lifecycle generation；每个 peer
由 `PeerKey{id,generation}` 与当前 Unified presentation target 双重 fencing。

NearCast 仅对 `protocol == webcast` 的 presentation region 生成 normalized
touch events，AirPlay 不声明 touchback capability，也不会发出点触数据。窗口
隐藏、布局/slot 复用、DataChannel 关闭、下屏和序号 gap 会清理 active contacts
并推进 reset epoch；sender 在 Windows 使用 Pointer Injection，不能静默降级为鼠标。

2026-10-30 本地验证：NearCast Windows Release target 已编译；codec、router、
capability、发现策略、真实 Bonjour/HTTPS、WebRTC H.264/Opus 和 local fallback
测试已通过。发送端会话报告 44 项 JS 与 2 项 Rust 测试通过；真实桌面两端投屏及
触控尚未验收。AXTP 正式 registry method/event/field IDs 仍需登记，
当前分支布局不作为已发布 AXTP/HID 兼容性承诺。

### NearCast LAN discovery 与显示码

只发布一个 `_nearcast._tcp` 服务，domain 为 `local.`；WebCast、code-display-v1、
touchback-v1 是同一产品的能力。不会发布 `_webcast._tcp`。默认云端信令和本地
显示码端点分离，发现不会取消现场四位码确认。接收端用现有 Bonjour 依赖发布，
停止时注销，网络地址变化重发；HTTPS 请求经产品 owner 显示独立 15 秒顶部提示，
媒体窗保持原有可见状态。协议和已知 TLS 信任边界见
[发现与显示码设计](../superpowers/specs/2026-10-30-nearcast-webcast-mdns-code-display-design.md)。
此模式不启动音频诊断定时任务，不改变认证、布局、媒体参数或音频策略。
请保持电脑开机且不休眠；没有媒体输入的挂机时长不算有效媒体稳定性覆盖。
