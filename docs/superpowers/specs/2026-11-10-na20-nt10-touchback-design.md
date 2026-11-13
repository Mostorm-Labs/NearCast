# NA20/NT10 单会话 Touchback 设计

日期：2026-11-10（Asia/Shanghai）
状态：Axent 同会话输入适配、NearCast HID owner、采样和共享控制状态已接入，
模拟端点通过端到端测试；用户于本地真机联调阶段明确要求先默认 NA20 支持反控，
无需等待 NT10 capability/source binding 上报。产品增加默认 Touch 兼容策略，
实际 Active 仍等待 NA20 接受 R2 open。

2026-11-13 更正：用户明确说明 NA20 反控是首次开始真机调试。此前将其它路径的
点按／拖动观察记为 NA20 真机通过不准确，不能作为本链路验收证据。当前原生
Touch 开流收到 `NOT_SUPPORTED (3)`，尚未确定 NA20 本地拒绝还是 NT10 经中继
返回。固件对接要求见 [NA20／NT10 反控固件对接说明](../../contracts/NA20_NT10_TOUCHBACK_INTEGRATION.md)。

## 本地联调阶段的默认兼容策略

`DefaultUnifiedHidReceiverOptions(false)` 启用 `assumeNa20Touchback`；测试/synthetic
默认不启用。只对当前已呈现的 NA20 媒体提供 Touch/10 contacts/4096B 能力上限，
不自动开启本地授权。NA20 自己负责内部 NT10 路由和能力；RX 不解析私有 RTSP。
R2 必填 `sourceBindingId` 暂由 RX 生成临时兼容引用，绑定 exact target、video branch
和 physical generation。这是用户授权的产品兼容例外，不是设备验证来源的完整 R2
实现，不扩展协议。真实来源描述优先。来源变化先撤销并确认旧 owner 清理，随后
才能生成新引用和新 stream；窗口后台保留媒体来源。NA20 拒绝 open 时如实报错。

## 目标

让 NearCast RX 的真实触摸屏事件沿一条端到端 AXTP 输入会话传到
NA20，再由 NA20 透明转发给 NT10 的输入终点。NT10 最终负责本机 Touch
能力、坐标区域、权限和 native 释放。视频和音频投屏继续使用现有生命周期。

成功条件是：RX 的 Touchback 开关只在真实目标、来源绑定、NT10 Touch 能力、
权限和几何均准备好后进入 Active；Touch 数据使用 R2 的
`input-sample-v1` 和标准 AXTP Frame/STREAM；NA20 不解析触点、不改坐标、
不把 Touch 转成 Mouse；关闭、断线、换源和故障都能释放 NT10 的接触状态。

## 非目标和约束

- 不新增或修改 AXTP method、event、field、枚举、生成 ID、二进制布局或
  `input-sample-v1` 记录格式。
- 不在 NearCast 生产代码中 include cpp-runtime 生成头或具体 runtime transport。
- 不实现 RX Mouse 采集、Touch→Mouse 转换、AirPlay Touchback 或多 controller。
- 不把“NA20 已转发”当作“NT10 应用已收到”；必须分别记录 frame 接收、
  relay 交付、native 提交和应用效果。
- 当前运行中的 NearCast 不因开发或测试自动重启。

## 当前基线与缺口

NearCast `codex/touchback-rx-joint-debug` 当前提交 `8708483` 已有 WebCast
Touchback R2：RX 采集/gate、`input.openStream`/`input.closeStream`、
`input-sample-v1` 编解码和 WebRTC DataChannel 路由均已存在。

实施前 Unified HID/NA20 路径只通过 Axent 接收媒体和设备会话。Axent 公共
`axent::input` 提供 typed sample/Frame codec，但没有输入 stream owner、
端点能力协商、端到端 session binding 或 outgoing STREAM producer。现有
`AxentHost::call_endpoint` 是控制 RPC 路径，不能代替 STREAM 数据发送。
本次已补齐同会话 producer、适配器和产品路由；缺少真实可信来源描述时，
RX 仍明确报告 INPUT_SOURCE_BINDING_UNAVAILABLE，不允许开流。

依赖事实源保持不变：R2 文档、Axent typed input contract、cpp-runtime
`input-sample-v1` codec 和已有 generated control contract。若实现时发现
cpp-runtime 缺少发送/接收标准 STREAM 的抽象，只补通用 session/transport
能力；不改协议事实源。

## 方案比较

### 方案 A：单一端到端 AXTP session（采用）

RX 作为 input producer，NT10 作为 input consumer；NA20 是透明的通用 Frame/
STREAM 中继。`input.openStream`、能力、target、sourceBindingId、streamId、
close 和状态事件属于同一认证逻辑 session/context。Axent 提供通用输入
stream owner/relay provider，NearCast 只负责产品 gate、目标和采集。

优点是符合 R2 的 C3 约束，认证和生命周期只有一份，NA20 不需要理解 Touch，
并可复用 WebCast 的 typed codec 和状态机。代价是需要补齐 Axent/provider 的
端点输入 API，并在真实 NA20/NT10 上验证中继。

### 方案 B：RX→NA20 与 NA20→NT10 两个 RPC session 桥接

在 RX 和 NT10 之间维护两个 streamId/认证会话，NA20 建立映射并转发数据。
这需要新增映射、重连、close 收敛和 generation fencing 规则，且当前 R2
明确不声明这种桥接能力。它会把中继产品化为协议终点，后续很难证明旧 owner
已释放，因此不采用。

### 方案 C：沿用 NA20 媒体 HID 报告私有通道

把 Touch 编码塞入现有媒体或设备私有消息，绕过标准 input.stream。实现看似
较快，但会产生未登记 wire、隐式 Touch→Mouse 语义和无法复用 TX/WebCast
验证向量的问题，违反层边界，明确排除。

## 采用方案的结构

```text
RX physical touch
  -> NearCast TouchbackTargetOwner / gate / coordinate normalization
  -> Axent InputStreamProducer (one authenticated context)
  -> AXTP adapter/provider: CONTROL open/close + STREAM frame writer
  -> NA20 transparent Frame/STREAM relay
  -> NT10 InputStreamConsumer / native Touch adapter
  -> target application
```

### NearCast 产品层

在现有 `UnifiedCastHost` Touchback owner 旁增加 HID target 路由，不复制 WebCast
状态机。它负责：

1. 从 Unified HID projection/NA20 endpoint 取得精确 target、session generation、
   binding/lifecycle generation 和不透明 `sourceBindingId`。
2. 仅当 Axent 报告 `input.stream` 能力包含 Touch、来源/几何/权限有效且没有
   其它 controller 时发起 open；真实成功响应后才让本地采集进入 Active。
3. 将现有 `PresentationTouchSample` 聚合为完整 Touch sample，归一化到
   0..65535，交给 Axent typed producer；不在产品层拼 AXTP header。
4. RX 窗口后台/最小化只 Cancel 并暂停本地采样，保留已开 stream 和用户 intent，
   前台自动恢复；来源、NA20 设备、NT10 能力或授权变化使旧 context 退役，
   旧 streamId 不复用，媒体保持独立。
5. 软件 capability 的 `protocols` 表示已实现的路径；HID target 另受可信来源和
   实际 open 结果约束。没有 NT10 来源时显示不可用，不伪造 Active，也不把
   软件 capability 声明当作真机通过证据。

### Axent 公共契约和 provider

增加与产品无关的输入会话抽象，建议最小形态为：

- `InputStreamCapability`：format、accepted input types、maxDataBytes、Touch
  限额、source binding 和 authenticated route readiness。
- `InputStreamOpenRequest/Result`：完整 target、sourceBindingId、commandId、
  streamKind/format/inputTypes 和实际 accepted constraints。
- `InputStreamProducer`：open、send typed sample、close、state snapshot 和
  bounded diagnostics；所有操作按 session/stream/generation 串行化。
- `InputStreamRelayProvider`：为 NA20 绑定一条端到端逻辑 route；只转发已经
  编码的标准 Frame/STREAM，保留 hop framing、分片和 CRC，禁止解析/修改业务
  data。

这些是 JSON-free Axent contracts。Axent adapter/provider 私下使用 runtime
codec/session；NearCast 不接触 runtime IDs 或 transport。若 runtime 目前没有
通用 outgoing STREAM writer，补一个只表达标准 STREAM/transport ownership 的
抽象，保持 generated schema 和 wire bytes 不变。

### cpp-runtime

只在实际缺口被编译器/测试证明时修改：提供可复用的标准 STREAM frame writer、
fragment/CRC handling、session-bound stream context 和有序发送/关闭屏障。
不加入 NA20、NT10、NearCast 名称或产品 gate。已有 `input-sample-v1` codec
和 generated control schema 不改。

### NA20/NT10 端点行为

- NA20 在 open 时建立并保存 route/session/stream table；它只验证逐跳会话和
  路由，不看 inputType、contactId、坐标或 Mouse 字段。
- NA20 转发标准 Frame/STREAM 时保留业务 payload 原义；发生分片、重组或
  逐跳 CRC 时按通用 AXTP 规则处理。
- NT10 声明真实 Touch/native 能力和 maxContacts，验证 target/source binding、
  sequence/cursor、完整采样和本地 generation；native 释放成功前不得报告
  Closed。
- NT10 权限/几何/native 失败先 fence 本地 owner，发状态变化；RX 停止发送并
  通过 close 收敛。NA20 断开时两端本地清理，不等待网络 close。

## 生命周期

1. **Bound**：媒体/设备关联、认证和完整 target 已建立，Touchback 默认关闭。
2. **Preparing**：RX 获取 NA20/NT10 能力和 source binding，Axent 订阅状态变化，
   发 `input.openStream`。
3. **Active**：open 成功且 NT10 返回非零新 streamId/Touch constraints；RX
   只发送新的 Down/Move/Up/Cancel 完整采样。
4. **Paused**：RX 窗口后台时 Cancel，暂停采样但保留已开流和 intent；恢复后只接收
   新 Down。输入来源本身失效则 fence/close，恢复后需要新 open/new stream。
5. **Closing/Blocked**：先本地 fence 和 Cancel，再发 close；只有 NT10 确认 native
   ownership 释放才 Closed。清理不明时禁止新 open。
6. **Retired**：NA20/NT10/session/target/generation 变化、连接丢失或
   权限撤销使旧 context 退役；迟到帧和迟到 ACK 只能落到旧代诊断。

## 错误和安全边界

- 能力不含 Touch、source binding 缺失、几何/权限无效：`NOT_SUPPORTED` 或
  `INVALID_STATE`，不暗转 Mouse。
- 未知/退役 stream、坏 CRC、坏长度、跳序、重复/孤立 contact 或超限：拒绝
  整个 sample，fence 当前 context，释放 owner。
- NA20 relay 成功只计 `relayForwarded`；NT10 native submit 和应用效果分别
  计数。任何一项不能替代其它证据。
- 输入队列有界；终态 Up/Cancel 不静默丢弃。部分 native 成功只记录确定前缀，
  不重放整个 batch。
- AirPlay 不获得 Touchback；AirPlay 抢占 HID 时沿用现有异步隐私停止修复。

## 实施顺序

1. 在 Axent/Runtime 现有接口上做 compile-time/API audit，确认 outgoing
   STREAM、endpoint route 和 state event 的最小缺口；先写失败测试。
2. 实现 Axent JSON-free input producer/relay contracts 和 fake NA20/NT10 provider，
   以 R2 vectors 验证 open/sample/close/generation/relay transparency。
3. 接入 NearCast Unified HID target owner，复用 WebCast gate/Touch sample builder，
   增加 HID capability/status projection；不改 WebCast 行为。
4. 加入 NA20/NT10 physical adapter seam，先模拟中继，再接真实设备；验证媒体
   持续、单指/双指、关闭/重开、断线、换源和 AirPlay 抢占。
5. 构建/测试 NearCast 与 Axent；运行 AXTP boundary、`git diff --check`、干净
   递归检出；只有真实 NA20+NT10 端到端证据齐全后，才可宣称物理反控通过。

## 验证矩阵

- codec/vector：Touch 1/2/5/10 contacts、终态、坏帧、跳序、CRC、预算。
- route：同一认证 session 的 open→stream→close；NA20 payload 字节不变；不复用
  streamId；迟到 frame/ACK 不影响新 generation。
- gate：未授权、无 Touch、几何变化、权限撤销、第二 controller、cleanup blocked。
- product：RX 可见状态、媒体持续、窗口/屏幕变化、重连、AirPlay 抢占不残留接触。
- physical：NA20+NT10 真机 Touch Down/Move/Up/Cancel，单指/双指，目标应用可见
  触点和抬手无残留；分别记录 relay、native 和应用效果。

## 已确认的外部边界

用户确认按 NA20 已实现 R2 协议设计；NA20/NT10 之间为没有文档的私有 RTSP。
本次不增加 RTSP 字段、不新增 AXTP 查询、不从设备名或当前窗口猜测来源。
可信设备集成通过 AxentHost::set_input_source 安装或撤销来源描述；真实设备
消息到该 API 的映射仍需接入。详见设备接入 handoff。
