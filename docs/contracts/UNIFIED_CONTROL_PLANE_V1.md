# Unified 多路控制契约 v1 提案

日期：2026-10-20。状态：**r0 初步候选留档 / 未注册、未实现、未发布**。

修订依据：[AXTP 扩展需求清单 r1](AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md)。
核对 spec/v0.15.0 和上游主规范后，r1 替代本稿的方法/事件/字段形状与同步流程：
统一快照复用 cast.getStatus；功能事件拆分并以提交组原子应用；
cast.getPresentation 和跨功能全量 presentationChanged 均撤回；
P1 三个 setter 收敛为单字段 patch 的 setPresentationSettings。
P1 细化以[第二批配置计划](../implementation/UNIFIED_PRESENTATION_SETTINGS_PLAN.md)为准，
包括独立设置事件流和保存/应用部分结果；下文旧 P1 候选不作为实现合同。
下文保留初稿供对照，不用于直接登记或编码；目标隔离与真实效果区分等不变量继续保留。

角色：NearCast 产品控制服务的接口与平台契约。
依据：[能力清单](../architecture/UNIFIED_CONTROL_CAPABILITY_MATRIX.md)、
[层级边界](../architecture/LAYER_BOUNDARIES.md)、已有 PresentationControlTarget、
音频/布局语义。目标：可靠同步多路状态并安全控制精确的一次上屏。
非目标：重新定义准入、协议认证、媒体时间、重试或远程权限。

本文“必须”约束拟实现的 v1，不表示当前二进制已具备能力。
实现必须先完成第 2 节的路由/schema 登记，不能以本文自行分配 wire ID。

## 1. 传输和版本

复用既有 AXTP WebSocket JSON profile：Hello → Identify → Identified →
Request/RequestResponse/Event；保留 `sid/op/d` envelope 和请求关联 ID。
不引入另一套 JSON-RPC 服务、私有 opcode 或浏览器媒体通道。
`sid` 只属于当前控制连接，不是媒体 SessionKey，也不是鉴权凭据。

首版新接口仅回环监听。现有 Legacy LAN 调试行为不构成本接口的远程授权；
Unified 新接口在非回环绑定下必须明确拒绝启用。远程开放另有权限契约后再实施。

`controlVersion=1` 是本产品 DTO 契约版本，不冒充新的 AXTP wire 版本。
服务返回支持的方法/事件、运行 profile 和限制；未知版本或缺失方法返回
`not_supported`，不得假装成功或静默切换协议后端。

## 2. 方法与事件

以下名称均为拟登记名称，**不是可直接调用的现有 API**。

| 名称 | 范围 | 结果 |
| --- | --- | --- |
| cast.getControlCapabilities | P0，只读 | 版本、profile、methods、events、limits、runtimeInstanceId |
| cast.getPresentation | P0，只读 | 一份统一快照；用于初次加载与重连校准 |
| cast.stopPresentation | P0，写 | 精确下屏，返回 OperationRecord |
| cast.setSessionAudioEnabled | P0，写 | 显式 enabled 意图，返回 OperationRecord |
| cast.getControlOperation | P0，只读 | 按当前运行实例＋客户端/命令标识查询原操作 |
| cast.presentationChanged | P0，事件 | 统一状态提交后的完整当前快照 |
| cast.controlOperationChanged | P0，事件 | 操作状态及逻辑提交结果 |
| cast.setPresentationLayoutMode | P1 | 单字段布局设置 |
| cast.setAudioControlMode | P1 | 单字段 automatic/manual 设置 |
| cast.setAudioMixMode | P1 | 单字段 exclusive/mix 设置 |

登记路径：核对锁定 AXTP schema/生成表，由其所有者批准新增正式项并经 Axent
公开合同接入；如采用工程私有项，须有显式私有 ID 分配记录及能力标记。
当前 Axent 不支持“未知名称但无 ID 的私有路由”。本提案不选择数值、
不修改 cpp-runtime、不在 NearCast 引入其生成头。schema/ID 登记及兼容测试
是外部端点实现的前置项；内部服务 DTO 和宿主提取可先按本契约开展。

参数与结果形状：

| 方法 | params 必需内容 | 成功 result |
| --- | --- | --- |
| getControlCapabilities | 空对象，可在版本发现前调用 | supportedControlVersions（整数数组）、profile、runtimeInstanceId、methods/events（名称数组）、limits（数值对象） |
| getPresentation | controlVersion=1 | 第 4 节的统一快照 |
| stopPresentation | 第 6 节通用写字段 | 第 7 节 OperationRecord |
| setSessionAudioEnabled | 第 6 节通用写字段＋enabled 布尔值 | 第 7 节 OperationRecord |
| getControlOperation | controlVersion=1、runtimeInstanceId、clientInstanceId、commandId | 对应 OperationRecord；不得改查当前槽位上的另一个操作 |

limits 必须公布 maxPendingOperations、maxPendingPerClient、maxRetainedResults、
replayWindowMs 及事件缓冲的 maxEvents/maxBytes；后两者在实现封包中给出有界值。
同一接口版本的所有 required 字段必须完整；查询不支持的版本先失败，不以空列表混淆。
本协议中的单会话定位字段若被显示名等可选信息补充，客户端仍只能使用完整 target 操作。

## 3. 标识与投影来源

| 字段 | 规则 |
| --- | --- |
| runtimeInstanceId | 每次产品宿主启动新建的不透明 UUID；不读取/散列私钥生成；跨重启不可复用 |
| session.id＋generation | 来自 runtime SessionKey；同一 id 的新 generation 是不同目标 |
| slotId＋bindingGeneration | 来自当前已提交 PresentationSlot；位置相同不代表绑定相同 |
| lifecycleGeneration | 共享 runtime 生命周期 fencing；重启/重建后的旧目标无效 |
| revision | 此实例的统一控制状态版本，单调递增；语义变更/批次提交才推进 |
| eventSequence | 此实例 v1 两类事件的发布序号；不是所有 AXTP 事件的全局序号 |
| clientInstanceId | 控制端自建不透明标识，可跨连接重用；只是去重空间，不提供权限 |
| commandId | 客户端为一次用户意图生成的 UUID；与 AXTP request id 分开 |
| operationId | 服务端受理后产生的操作标识，不等于会话或槽位 |

所有 uint64 标识/序号以规范十进制字符串编码，避免 JavaScript 精度丢失；
uint32 slotId、容量和普通枚举使用 JSON number/string。
禁止用设备名、MAC、投屏码或数组下标代替 SessionKey。
接收器 ID 在当前宿主内唯一；每路会话可回溯到唯一协议 owner，公开 DTO 不暴露内部指针。

单一宿主控制 lane 维护 provider 观察投影并标注各自 observedAt；
runtime 必须提供一次锁内的全量控制捕获，包括当前 sessions 和 slots。
禁止先 Snapshot 再循环 SessionSnapshot 拼成“同一版本”。
快照代表已纳入宿主的事实，不保证多个物理设备在同一纳秒采样。

## 4. 统一快照

必需字段：controlVersion、runtimeInstanceId、revision、eventSequence、
sampledAt、profile、receivers、sessions、presentation、audio、window。

- receivers：receiverId、protocol、state、observedAt、可用能力。
  state 取 disabled/starting/ready/degraded/stopping/failed。协议 Enabled 不等于 Ready。
- sessions：SessionKey、receiverId、protocol、receiverState、
  presentationEligibility、videoTrackOpen、audioTrackOpen。
  生命周期沿用 ReceiverSessionState，呈现状态沿用 PresentationEligibility，
  仅做命名投影，不新增另一套状态机。terminal session 被移除后从当前数组消失。
- presentation：configuredCapacity、validatedCapacity（可空）、effectiveCapacity、appliedCapacity、
  layoutMode、layoutSettling、lifecycleGeneration、slots。
  每个非空槽位含完整 controlTarget；空槽位的 controlTarget 为 null。
  appliedCapacity 取运行中 runtime 的实际配置；effectiveCapacity 是现有容量策略
  计算结果，不用它覆盖运行事实。PresentationCapability::Compute 在验证缺失时
  返回 0，该语义保留；正在运行的显式工程配置可能仍有非零 appliedCapacity。
  validated 的平台能力依据与人工真机/长稳覆盖分别说明，不互相替代。
- audio：controlMode、mixMode、enabledSessions、effectiveAudioSessions。
  enabled 是意图，effective 是已应用图参与集合；两者均不是听感证明。
- window：hasWindow、visible、mode、fullscreen、alwaysOnTop；
  为真实共享窗口的 UI owner 观察值，不能用旧协议窗口的零值替代。
- 视频/音频输入、提交、丢弃等计数仅作带单位的诊断；
  不纳入“全程实际画音正常”的判断，不因每帧计数增长推动状态事件。
- 密码和投屏码只报告 availability/challenge 摘要，不返回明文或其 hash。
  includeSensitive=true 不能绕过权限；本 v1 没有远程取密接口。

下例仅展示完整目标和快照核心字段的关系，不是省略项的默认值约定：

```json
{
  "controlVersion": 1,
  "runtimeInstanceId": "11111111-1111-4111-8111-111111111111",
  "revision": "42",
  "eventSequence": "83",
  "sampledAt": "2026-10-20T06:00:00Z",
  "profile": "unified",
  "receivers": [
    {"receiverId": "receiver-a", "protocol": "airplay", "state": "ready", "observedAt": "2026-10-20T06:00:00Z", "capabilities": ["presentation"]},
    {"receiverId": "receiver-b", "protocol": "webcast", "state": "ready", "observedAt": "2026-10-20T06:00:00Z", "capabilities": ["presentation"]}
  ],
  "sessions": [
    {"session": {"id": "session-a", "generation": "3"}, "receiverId": "receiver-a", "protocol": "airplay", "receiverState": "media-active", "presentationEligibility": "presented", "videoTrackOpen": true, "audioTrackOpen": true},
    {"session": {"id": "session-b", "generation": "1"}, "receiverId": "receiver-b", "protocol": "webcast", "receiverState": "media-active", "presentationEligibility": "presented", "videoTrackOpen": true, "audioTrackOpen": true}
  ],
  "presentation": {
    "configuredCapacity": 2, "validatedCapacity": 2, "effectiveCapacity": 2, "appliedCapacity": 2,
    "layoutMode": "auto-fit-content", "layoutSettling": false, "lifecycleGeneration": "2",
    "slots": [
      {"slotId": 0, "bindingGeneration": "7", "controlTarget": {"session": {"id": "session-a", "generation": "3"}, "slotId": 0, "bindingGeneration": "7", "lifecycleGeneration": "2"}},
      {"slotId": 1, "bindingGeneration": "2", "controlTarget": {"session": {"id": "session-b", "generation": "1"}, "slotId": 1, "bindingGeneration": "2", "lifecycleGeneration": "2"}}
    ]
  },
  "audio": {
    "controlMode": "automatic", "mixMode": "exclusive",
    "enabledSessions": [{"id": "session-b", "generation": "1"}],
    "effectiveAudioSessions": [{"id": "session-b", "generation": "1"}]
  },
  "window": {"hasWindow": true, "visible": true, "mode": "normal", "fullscreen": false, "alwaysOnTop": false}
}
```

这里没有 HID receiver 是合法的快照示例，不代表禁用 HID 的产品默认值。
最近一次 networkError 和当前 connection state 必须区分，不能把历史错误码表示成持续断线。

## 5. 重连同步

1. 完成 AXTP 握手并订阅上述两个 v1 事件；开始有界缓冲事件。
2. 请求能力与 getPresentation。返回快照附带同一投影的 epoch、revision、
   最后已发布 eventSequence，构成快照屏障。
3. 替换本地模型，丢弃同 epoch 且序号不大于屏障的缓冲事件，依序应用其余事件。
4. 重复/过期事件忽略；同 epoch 的序号缺口、缓冲溢出或不可识别字段版本触发
   重新取快照。未知可选字段可忽略，未知必需版本不能猜。
5. epoch 改变时清空旧目标/待操作缓存，再从当前快照恢复。禁止改写旧命令的 epoch
   后自动重发，也不保留旧 slot 选择作为新目标。
6. 断线期间旧操作结果用 getControlOperation 查询；结果不可知时标记 unknown，
   由当前状态校准，不把 timeout 当作“肯定未执行”。

presentationChanged 发布完整快照，允许合并中间状态；合并只跳过 revision，
不能凭空分配未发送的 eventSequence。两个 v1 事件必须一起订阅，
否则不能用本序号判断缺口。持续计数/媒体帧不属于此事件流。
事件队列有界；慢客户端溢出时明确中断其控制连接并要求重新同步，
不阻塞媒体提交，不重启接收端。

Event 的业务 payload 形状分别为：

- presentationChanged：controlVersion、runtimeInstanceId、eventSequence、revision、snapshot；
  snapshot 的 epoch/序号/版本必须与外层相同。
- controlOperationChanged：controlVersion、runtimeInstanceId、eventSequence、revision、operation。
  operation 是第 7 节的记录；只有状态发布事件能替换客户端的 presentation 模型。

上述 payload 放在既有 AXTP feature event 的数据位置，不改变 Event envelope。

## 6. 命令和 fencing

写请求必须提供 controlVersion、runtimeInstanceId、clientInstanceId、
commandId、target；开声还必须提供布尔 enabled。未知/缺失目标失败。
不提供“toggle”或“按当前第几个画面操作”的方法。

拟议请求示例（所有 ID 均为虚构）：

```json
{
  "sid": "example-control-connection",
  "op": 7,
  "d": {
    "id": 101,
    "method": "cast.setSessionAudioEnabled",
    "params": {
      "controlVersion": 1,
      "runtimeInstanceId": "11111111-1111-4111-8111-111111111111",
      "clientInstanceId": "22222222-2222-4222-8222-222222222222",
      "commandId": "33333333-3333-4333-8333-333333333333",
      "target": {"session": {"id": "session-a", "generation": "3"}, "slotId": 0, "bindingGeneration": "7", "lifecycleGeneration": "2"},
      "enabled": true
    }
  }
}
```

处理顺序：
1. 结构/权限/版本/epoch 检查，查去重记录；未受理的饱和请求返回 busy。
2. 有界排队。queued/accepted 只代表受理处理，不代表媒体已经变化。
3. 在 runtime owner 上将完整 target 校验与 mutation 原子执行；
   再次核验会话代次、槽位绑定和生命周期，关闭排队期间产生的 TOCTOU。
4. 调用既有 ApplyPresentationControl，禁止控制面直接调用 provider Stop 全局方法。
   内部 API 需要保留拒绝原因，不能从一个 bool 反推 stale/not-found 的具体原因。
   现有 StopCasting 可能在部分 Detach 成功后返回 false；新控制接缝必须区分
   未改变状态的 target rejection 与已部分改变状态的 execution failure。
5. 提交状态并发布状态事件，再发布操作事件。网络响应与事件可能交错，
   客户端必须允许 completion 先于 queued 回包到达，不能用迟到回包覆盖终态。

stopPresentation 的 applied 表示该精确上屏已被逻辑撤销/隔离，retention 已交给
匹配 owner；不是整个接收器或共享图退出。HID 可保留 parked lifecycle observer，
AirPlay/WebCast 按原 owner 发起对应发送会话退出。
owner 清理有 pending/complete/failed 诊断；后续清理失败另报，不把旧目标恢复，
不以共享重启代替清理。没有匹配 owner 的请求必须记录失败，不能静默丢弃。

setSessionAudioEnabled 的 applied 表示选择意图已提交。其余一路的音频变化
只能来自既有 exclusive/automatic 策略；不能用“只改 A”禁止合法的独占切换。
ready/effective 变化由图观察更新，不声称按钮响应证明真实出声。

## 7. 回执、重试和错误

OperationRecord 必需：operationId、clientInstanceId、commandId、
runtimeInstanceId、state、submittedAt。终态附 completedAt、appliedRevision
（未提交为 null）和 outcomeReason；目标原样关联用于诊断，不重新解析为当前槽位。

state 为 queued/applied/rejected/failed；后三者终态。
rejected 表示未执行逻辑 mutation，failed 表示执行未能完成，需快照校准；
意图提交成功与图效果分开报告，图故障不得伪装为有效媒体参与或实际画音正常。
已逻辑提交后的 owner 清理失败单独记录。

```json
{
  "operationId": "operation-example",
  "clientInstanceId": "22222222-2222-4222-8222-222222222222",
  "commandId": "33333333-3333-4333-8333-333333333333",
  "runtimeInstanceId": "11111111-1111-4111-8111-111111111111",
  "state": "applied",
  "submittedAt": "2026-10-20T06:00:01Z",
  "completedAt": "2026-10-20T06:00:01Z",
  "appliedRevision": "43",
  "outcomeReason": "INTENT_APPLIED"
}
```

去重键为 epoch＋clientInstanceId＋commandId；载荷按解析后规范值比较，
同键同值返回原操作，同键不同值返回 invalid_argument。
同值新命令不能重新触发音频模式重置；Stop 重试也不能再次作用于重用的槽位。

v1 有界去重窗口为 300000ms（能力发现报告 replayWindowMs）；窗口内必须保留结果，
不能为腾空间静默淘汰仍受保证记录。队列/缓存满则新请求 busy。
超窗或 epoch 已变后禁止客户端自动重放，查询无记录为 not_found/UNKNOWN_OUTCOME；
不存在跨重启 exactly-once 保证。客户端仅在窗口内重试相同命令，不生成新 ID 自动补发。
初始工程上限：全宿主 64 个未完成操作、每 clientInstanceId 16 个、
最多 1024 个保留终态；受理前为未完成操作预留终态记录空间，
确保完成时不会挤掉尚未过窗结果。时间度量使用服务端 monotonic 时钟。

错误必须使用 Axent 公开 ControlStatus，不另建 wire 错误号：

| 情形 | 公开状态 | outcomeReason/日志分类 |
| --- | --- | --- |
| 缺字段、类型错误、同键异载荷 | invalid_argument | INVALID_TARGET / COMMAND_ID_CONFLICT |
| 旧 epoch/代次/绑定、撤下或未上屏的目标 | invalid_state | STALE_TARGET / NOT_PRESENTED |
| 查询不到会话或操作 | not_found | NOT_FOUND / UNKNOWN_OUTCOME |
| 队列/去重存储饱和 | busy | CONTROL_BUSY |
| 版本/方法/profile 不支持 | not_supported | NOT_SUPPORTED |
| 宿主停止/未就绪 | unavailable | HOST_UNAVAILABLE |
| 等待超时 | timeout | OUTCOME_UNKNOWN；不代表取消或回滚 |
| 内部执行失败 | internal_error | CONTROL_FAILED |

操作 outcomeReason 是产品字符串，不是新增协议错误码。立即拒绝使用 AXTP
失败 status；异步终态通过 OperationRecord 表达。通用拒绝日志不含密码、
投屏码及其 hash、token、SDP/ICE、原始私钥路径或原始请求转储。

## 8. 既有协议兼容与设置边界

旧 getStatus 继续 snapshot-only，旧正式事件/required 字段保持原合同。
新增全量事件属于具名 feature event，不复活 cast.statusChanged。
新接口不把多路列表塞进旧单会话必需字段，也不注册覆盖既有 route ID。

Legacy profile 维持当前行为。Unified 显式 profile 下：
- 真实可映射的共享窗口/接收器只读状态可以兼容投影，并标识 profile。
- 不支持的旧单源 mutation 返回 not_supported；不对多路任意选第一路执行。
- 只有显式兼容适配并有对应测试的旧能力才对外宣告支持。
- 默认 profile 切换、旧客户端迁移是后续发布决策，不能因新端点存在自动发生。

P1 配置逐字段设置；layoutMode、audioControlMode、audioMixMode 复用现有 setter。
容量/profile/协议启用首版仅下次显式重启生效，区分 configured/applied/pendingRestart；
不自动重启。持久化必须单独明确请求与落盘结果，失败不能声称保存成功。
不持久化 SessionKey、slot binding、临时开声选择、密码、投屏码或媒体操作队列。

## 9. 验收与交接

审查项：完整目标、同版本捕获、订阅屏障、双事件排序、重复提交、排队后重绑定、
终态查询、owner 清理及错误映射均有明确规则。三个主要验收与并发/兼容案例
见[App 接入方案](../implementation/UNIFIED_APP_CONTROL_PLANE_PLAN.md)。

当前缺口：新增 wire 项登记尚未进行，原子聚合捕获、控制 lane 和去重服务尚未实现。
本文是可供后续实现评审的合同，不是 P0 PASS、已发布 API 或完成的编码执行包。

