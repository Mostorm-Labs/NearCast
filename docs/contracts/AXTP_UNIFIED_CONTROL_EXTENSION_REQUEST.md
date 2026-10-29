# AXTP 三协议多路控制扩展需求清单（r1）

日期：2026-10-20。状态：**提交 AXTP 规范任务前的需求提案；尚未采纳、分配 ID、生成或实施**。

## 1. 任务和依据

角色：业务协议建模（对象、字段、操作、事件和兼容流程）。
目标：将 HID/AirPlay/WebCast 多路控制所需的公开合同记入 AXTP 主规范，
随后生成 cpp-runtime 产物、经 Axent 接入 NearCast。
非目标：将投屏实现、GStreamer、布局算法、FIFO、音频选择政策或 UI 移进协议 runtime。

本清单替代[初步 r0 草案](UNIFIED_CONTROL_PLANE_V1.md)中的候选 wire 表面，
保留其目标隔离、异步回执、未知结果和单一产品所有者要求。
它不修改 AXTP 仓库、子模块指针、生成文件或运行软件。

| 依据 | 核验结果 |
| --- | --- |
| NearCast 基点 | d80986d437730d77e07570341bb644ceadaee17a，加本机 DPI 修复 |
| [实际 spec lock](../../third_party/axent/third_party/axtp-cpp-runtime/AXTP_SPEC.lock.yaml) | spec/v0.15.0；commit 1bf9e89ede12470e20733d4cea4e50edad989528 |
| [AXTP 锁定 cast 源](https://github.com/Mostorm-Labs/axtp/blob/1bf9e89ede12470e20733d4cea4e50edad989528/contract/registry/domains/cast/domain.yaml) | 已有 20 methods、12 events、7 capabilities |
| 上游 main 核验点 | a2a550313bcf570361f1bfe9872851141b847520；cast/domain.yaml 与锁定源相同 |
| [状态功能合同](https://github.com/Mostorm-Labs/axtp/blob/a2a550313bcf570361f1bfe9872851141b847520/workspace/protocol/cast/cast.status.md) | getStatus 为重连/校准快照；未采纳持续聚合 statusChanged |
| [协议总则](https://github.com/Mostorm-Labs/axtp/blob/a2a550313bcf570361f1bfe9872851141b847520/contract/registry/core/protocol_meta.yaml) | 复用既有 RPC/事件、WS JSON sid/op/d；不新增传输握手 |

版本必须区分：spec 仓库 tag 0.15.0、wire/protocol 自身版本、
cpp-runtime release version、产品 controlVersion=1 是不同概念。
旧 NearCast 文档的 0.13.0 描述不替代当前 spec lock。

## 2. 应进入各层的内容

| 层 | 本次需要记录/支持的内容 |
| --- | --- |
| AXTP 主规范 | cast 业务方法、事件、capability、schema/字段标识、错误绑定、兼容规则、流程和 conformance |
| cpp-runtime | 升级锁定 spec；由 generator 产生登记表、ID、类型/codec/manifest；必要的通用编解码及 client 支持 |
| Axent | 经公开控制合同暴露新项、事件及异步操作；保持产品 JSON 与策略在宿主，公有头不泄漏 cpp-runtime 类型 |
| NearCast | 会话/槽位实际所有权、原子捕获、队列/去重实现、retention 分发、布局/音频政策、UI/权限及设置 |

AXTP 记录“如何请求精确目标、怎样返回结果及同步状态”。实际下屏/开声和
自动音频/FIFO 决策由 NearCast 现有所有者执行。AXTP 控制握手与媒体投屏链路分开。
协议不固定本产品的 300000ms 去重窗口、64/16/1024 队列默认值、
容量选项或某个音频 DLL；它规定如何声明这些限制以及声明后的保证。

## 3. 相对现有协议的差异汇总

**P0 建议：新增 4 个方法、5 个功能事件、3 个 capability；扩展 getStatus 及
windowChanged 的可选字段。** 所有新增数值 ID、bitOffset、TLV field ID 由 AXTP 正式分配。

| 现有项 | 现状/缺口 | 建议 |
| --- | --- | --- |
| cast.getStatus / CastStatus | 已是重连校准快照，只有单 session/audio 等摘要 | 复用并增加有版本的多路 sections；撤回 r0 的 cast.getPresentation |
| cast.getSession | 有可选 sessionId，只有 receiver-local 字符串选择 | 保持原语义；多路强身份由新结构表达，不将 sessionId 当成完整 fencing |
| cast.stopSession | sessionId 可省略为当前一路；结果要求 accepted/receiverPhase | 保持兼容；新增严格 stopPresentation，避免异步结果伪造旧单源 phase |
| cast.setAudio / setMuted | enabled/muted＋可选 sessionId/scope；返回单路音频状态 | 保持兼容；新增精确 enable 意图操作，使用完整目标与 OperationRecord |
| device.getInfo.capability | 轻量 domains/features/profiles 摘要 | 可发现新 feature，但不能代替动态控制限制/同步保证查询 |
| 既有 cast.session* | 原有单会话阶段合同，无 generation/slot fencing | 不改变其必需字段；新 sessionsChanged 专门承载多路会话集合 |
| cast.audioChanged | 单路音频状态 | 保留；多路策略/有效集用新 audioPolicyChanged |
| cast.windowChanged | 真实共享窗口状态可复用 | 仅增加可选 controlContext，加入 v1 功能事件提交组 |
| r0 presentationChanged | 包含 receivers/sessions/audio/window 的全量快照 | 撤回此形状；同名拟议事件只属于 presentation 功能，不变相恢复 statusChanged |

旧 cast protocol 枚举通常只有 airplay/hid/unknown，backend 枚举通常只有 uxplay/unknown。
首版不批量更改旧枚举；新多路 DTO 明确支持 webcast。需要映射旧结构时只能返回
符合旧 schema 的真实值或明确 unsupported，不能将 WebCast 伪装为 AirPlay/UxPlay。

## 4. P0 新增方法

| 方法 | request schema | response schema | capability / 作用 |
| --- | --- | --- | --- |
| cast.getControlCapabilities | 复用 Empty | CastControlCapabilities | cast.presentation；版本发现、运行实例及限制查询 |
| cast.stopPresentation | CastStopPresentationParams | CastControlOperation | cast.presentation＋cast.controlOperations；精确撤销一次上屏 |
| cast.setSessionAudioEnabled | CastSetSessionAudioEnabledParams | CastControlOperation | cast.audioPolicy＋cast.controlOperations；设置显式 enabled |
| cast.getControlOperation | CastGetControlOperationParams | CastControlOperation | cast.controlOperations；断线/超时后的原操作查询 |

三种写入/查询标识不可混淆：
- AXTP request id：一次 RPC 请求响应配对。
- clientInstanceId＋commandId：同一用户意图的去重键，在同一 runtimeInstanceId 内生效。
- operationId：服务受理后生成的操作记录 ID，不代表媒体 session。

getControlCapabilities 在版本发现前用空 params；其余新方法必须指定 controlVersion=1。
能力未支持、版本未知返回 NOT_SUPPORTED；不能用 success＋空结果冒充支持。

## 5. 复用 getStatus，扩展原有 schema

### CastGetStatusParams 的新增可选字段

| 字段 | 类型/条件 | 含义 |
| --- | --- | --- |
| controlVersion | uint32，可选；本组使用 1 | 请求有版本的多路控制投影 |
| include | 复用现有 string[] | 新增 unifiedControl 分组，以及下列 section 名称；不改旧选择器语义 |

新客户端先确认 capability，再请求：
```json
{
  "id": 101,
  "method": "cast.getStatus",
  "params": {
    "controlVersion": 1,
    "include": ["unifiedControl"],
    "includeSensitive": false
  }
}
```

unifiedControl 展开为 controlSync、receivers、sessions、presentation、audioPolicy、window，
一次原子控制投影返回整组。声明支持该版本的服务不能返回半组；
捕获不可用时返回 UNAVAILABLE。旧服务可能忽略未知参数，因此新客户端还必须验证
新 sections 和 cursor，不能仅凭 SUCCESS 判断已取得 v1。

### CastStatus 新增可选字段

| 字段 | 类型 | v1 unifiedControl 分组内 |
| --- | --- | --- |
| controlSync | CastControlSnapshotCursor | 必需 |
| receivers | CastReceiverState[] | 必需，包含启用/禁用/故障等真实状态 |
| sessions | CastMultiSessionState[] | 必需，数组可空 |
| presentation | CastPresentationState | 必需 |
| audioPolicy | CastAudioPolicyState | 必需 |
| presentationSettings | CastPresentationSettingsState | 仅 P1 capability 支持并请求时返回 |

原 required 字段 receiver、sampledAt 保持不变；
旧 session/audio/pinCode/backend/flowControl 均不被新数组改写。
window 复用旧 CastWindowState。旧客户端省略 controlVersion 时保持旧合同。
新多路数组有界，最大数量/字节限制在 capabilities 中声明；不依赖高频全量轮询。

## 6. P0 新增功能事件

| 事件 | schema | 仅包含的功能数据 |
| --- | --- | --- |
| cast.receiversChanged | CastReceiversChangedEvent | context＋当前 receivers 集合 |
| cast.sessionsChanged | CastSessionsChangedEvent | context＋当前 sessions 集合 |
| cast.presentationChanged | CastPresentationChangedEvent | context＋当前 presentation；slots/布局/容量 |
| cast.audioPolicyChanged | CastAudioPolicyChangedEvent | context＋当前 audioPolicy；意图和有效集 |
| cast.controlOperationChanged | CastControlOperationChangedEvent | context＋一个 operation 的状态 |

各事件的功能数据是该 section 的提交后完整替换值，不是整个 CastStatus。
现有 cast.windowChanged 只增加可选 controlContext: CastControlEventContext；
其 changedFields/state 等 required 字段与旧 ID 不变。

新事件绑定各自 feature：receivers/sessions/presentation → cast.presentation；
audioPolicy → cast.audioPolicy；operation → cast.controlOperations。
不增加 cast.statusChanged，不让 getStatus 查询引发持续事件。

## 7. P0 共享字段和值类型

以下是 schema 字段要求；不是已分配的 TLV field ID。
表中 R=required，O=optional；条件必选在文字中明确。没有隐含的 schema 继承要求，
重复公共字段可由 generator 的既有能力表达。

| 值类别 | wire schema 要求 | 语义校验 |
| --- | --- | --- |
| Runtime/Client/Command instance ID | string，规范 UUID 文本，长度 36 | runtime 每次产品宿主启动新建；不从私钥/密码生成；client ID 不提供鉴权 |
| session/receiver/operation ID | string，非空，maxLength 128 | 不透明身份；显示名/MAC/数组索引不能替代 |
| 代次、revision、sequence、batchId | string，maxLength 20 | 规范十进制 0 或非零开头数字；解析值不超过 uint64；禁止负号/小数/指数/前导零 |
| 时间 | string，maxLength 64 | UTC RFC3339 展示时间；排序/去重过期不能依赖客户端墙钟 |
| slotId、容量、计数限制 | uint32 | 具体范围见字段；不以产品硬上限作为所有 AXTP 接收端的硬上限 |
| protocol | enum | hid / airplay / webcast / unknown；unknown 不等于任一已支持协议 |

十进制代次在本提案 schema 中就是 string：JSON 和既有二进制对象编码均按字符串字段处理，
不私自改动全协议 uint64 的 JSON 表达规则，也不把字符串在 TLV 中偷偷编码为 uint64。
新增字段的 codec、JS 精度和边界值需有成对向量。

### 7.1 标识、目标和同步元数据

| schema | 字段 |
| --- | --- |
| CastSessionRef | id:string R；generation:十进制字符串 R |
| CastControlTarget | session:CastSessionRef R；slotId:uint32 R；bindingGeneration:十进制字符串 R；lifecycleGeneration:十进制字符串 R |
| CastControlSnapshotCursor | controlVersion:uint32 R；runtimeInstanceId:UUID R；revision:十进制字符串 R；eventSequence:十进制字符串 R |
| CastControlEventContext | SnapshotCursor 的四个字段 R；batchId:十进制字符串 R；partIndex:uint32 R；partCount:uint32 R |

target 的 runtimeInstanceId 位于写入 params，所有其他 fence 位于 target，
两者整体构成精确目标。sessionRef.id/generation 属于共享运行时，不是协议局部 session id。

### 7.2 能力与限制

| schema | 字段 |
| --- | --- |
| CastControlCapabilities | supportedControlVersions:uint32[] R；runtimeInstanceId:UUID R；methods:string[] R；events:string[] R；statusSections:string[] R；presentation:CastPresentationCapability O；audioPolicy:CastAudioPolicyCapability O；operations:CastControlOperationsCapability O；profileHints:string[] O |
| CastPresentationCapability | protocols:string[] R；supportsAtomicSnapshot:bool R；supportsStrictTargets:bool R；maxPresentationCapacity:uint32 R；capacityChoices:uint32[] O；layoutModes:string[] R |
| CastAudioPolicyCapability | controlModes:string[] R；mixModes:string[] R；supportsPerSessionEnable:bool R；reportsEffectiveSet:bool R |
| CastControlOperationsCapability | supportsQuery:bool R；supportsDedup:bool R；limits:CastControlLimits R |
| CastControlLimits | maxPendingOperations:uint32 R；maxPendingPerClient:uint32 R；maxRetainedResults:uint32 R；replayWindowMs:uint32 R；maxEventBufferEvents:uint32 R；maxEventBufferBytes:uint32 R；maxRequestBytes:uint32 R；maxSnapshotBytes:uint32 R |

限制均需有界且非零；缓存/队列满时返回 BUSY，不静默淘汰仍受去重保证的记录。
协议不规定 NearCast 的默认参数；客户端只使用本次服务声明的保证。
轻量 device.getInfo.capability.features 可公布 feature 名，动态值由本查询返回。
该 feature 对不支持多路控制的其他 AXTP 设备完全可选。

### 7.3 接收器、会话、呈现与音频

| schema | 字段 |
| --- | --- |
| CastReceiverState | receiverId:string R；protocol:上述 enum R；state:enum R；observedAt:UTC R；displayName:string(max128) O；lastError:CastLastError O |
| CastMultiSessionState | session:CastSessionRef R；receiverId:string R；protocol:enum R；receiverState:enum R；presentationEligibility:enum R；videoTrackOpen:bool R；audioTrackOpen:bool R；audioReadiness:enum O；displayName:string(max128) O |
| CastPresentationSlotState | slotId:uint32 R；bindingGeneration:十进制字符串 R；occupied:bool R；target:CastControlTarget 条件必选 |
| CastPresentationState | started:bool R；lifecycleGeneration:十进制字符串 R；configuredCapacity:uint32 R；validationAvailable:bool R；validatedCapacity:uint32 O；effectiveCapacity:uint32 R；appliedCapacity:uint32 R；layoutMode:string(max64) R；layoutSettling:bool R；slots:CastPresentationSlotState[] R |
| CastAudioPolicyState | controlMode:enum R；mixMode:enum R；enabledSessions:CastSessionRef[] R；effectiveAudioSessions:CastSessionRef[] R |

枚举：
- receiver.state：disabled / starting / ready / degraded / stopping / failed。
- session.receiverState：opening / open / mediaStarting / mediaActive / stopping / closed / failed。
- presentationEligibility：notEligible / priming / mediaReady / presented / withdrawing / notPresented。
- audioReadiness：unknown / absent / priming / ready / recovering。
- controlMode：automatic / manual；mixMode：exclusive / mix。
- layoutMode 是 capability 中声明的模式标识；NearCast 目前使用 fixed-ratio、auto-fit-content，
  具体几何算法不写进 AXTP Core。

约束：
1. occupied=true 时 target 必需且与 slotId/bindingGeneration 及当前 lifecycle 相同；
   occupied=false 时 target 缺省。禁止把 JSON null 当成未定义的通用 nullable 扩展。
2. validationAvailable=true 时 validatedCapacity 必需且大于 0；false 时省略，
   表示未知。协议级“未知”采用 optional，不强迫 generator 新增 nullable。
3. configuredCapacity 大于 0；applied/effective 可为 0，并明确区分未启动、
   当前已应用配置和既有容量策略计算结果，不能由 0 推断无媒体。
4. started、session、slot binding、音频集合须来自同一控制捕获；
   provider observedAt 可不同，不声称各物理设备同纳秒采样。
5. enabled/effective 都不是人工听感证明；连接/认证、静态、无声也不能自动等同上屏/断线。
6. session 从当前集合移除后，旧目标立即失效；没有继续呈现的“幽灵槽位”。
7. 历史 lastError 与当前 Ready 状态分开解释，不将未清空的 STUN 错误视为持续断线。

### 7.4 命令 params 与操作记录

| schema | 字段 |
| --- | --- |
| CastStopPresentationParams | controlVersion:uint32 R；runtimeInstanceId:UUID R；clientInstanceId:UUID R；commandId:UUID R；target:CastControlTarget R；reason:string(max64) O |
| CastSetSessionAudioEnabledParams | 同上公共四个字段 R；target:CastControlTarget R；enabled:bool R |
| CastGetControlOperationParams | controlVersion:uint32 R；runtimeInstanceId:UUID R；clientInstanceId:UUID R；commandId:UUID R |
| CastControlOperation | operationId:string R；runtimeInstanceId:UUID R；clientInstanceId:UUID R；commandId:UUID R；kind:enum R；state:enum R；submittedAt:UTC R；target:CastControlTarget O；completedAt:UTC O；appliedRevision:十进制字符串 O；statusCode:uint32 O；outcomeReason:string(max64) O；ownerCleanup:enum O |

kind：stopPresentation / setSessionAudioEnabled / setPresentationSettings（P1）。
state：queued / applied / rejected / failed；后三者终态必须带 completedAt/statusCode/outcomeReason。
已发生逻辑提交时 appliedRevision 必需；未提交时省略。
逐路操作记录必须带原 target，设置操作不伪造槽位 target。
ownerCleanup：notApplicable / pending / complete / failed，不代表整个 receiver 退出。

### 7.5 事件 schema 的确切载荷

| schema | 字段 |
| --- | --- |
| CastReceiversChangedEvent | context:CastControlEventContext R；receivers:CastReceiverState[] R |
| CastSessionsChangedEvent | context:CastControlEventContext R；sessions:CastMultiSessionState[] R |
| CastPresentationChangedEvent | context:CastControlEventContext R；presentation:CastPresentationState R |
| CastAudioPolicyChangedEvent | context:CastControlEventContext R；audioPolicy:CastAudioPolicyState R |
| CastControlOperationChangedEvent | context:CastControlEventContext R；operation:CastControlOperation R |

只有窗口沿用旧 schema 新增 optional controlContext；新功能事件均要求 context，
不再复制控制连接 sid 到业务数据。名称、事件 schema、capability 绑定一起进入 registry。

## 8. 必须进入 AXTP 的流程合同

### F1 建连与首次同步

1. 复用 WS 建连 → Hello → Identify → Identified，不增加 opcode/CONTROL 子流程。
2. v1 客户端订阅 cast.*，有界缓冲含 v1 context 的功能事件；
   legacy 无 context 事件不参与本流的 sequence 计算。
3. 查询 getControlCapabilities，校验所需 feature、方法、事件、限制。
4. getStatus(controlVersion=1, include=[unifiedControl]) 返回 revision R 和屏障序号 S。
5. 原子替换客户端模型，丢弃同 epoch 且序号不大于 S 的缓冲项，继续处理完整提交组。

### F2 功能事件提交组、缺口与重连

- 一次逻辑提交可能同时改变 sessions、slots、audioPolicy，使用同 revision 的
  多个功能事件；客户端只在整组齐全后原子应用，避免中间不一致。
- batchId 等于本组第一个 eventSequence；partIndex 从 0 起且小于 partCount，
  eventSequence=batchId+partIndex。组内 epoch/revision/partCount 一致。
- 一个组完整排入事件流后才允许快照屏障越过该组；快照不能夹在一半提交之间。
- operation 事件可在状态提交组之后作为单独一组发布，引用相同 appliedRevision；
  不强迫 operation 事件推进 presentation 的 revision。
- 事件流序号只覆盖上述新功能事件和携带 v1 context 的 windowChanged；
  v1 完整同步客户端需订阅全部这些功能。其他 legacy cast 事件不推进此流。
- 相同序号重复忽略；缺口、组不完整、缓冲溢出或未知 required 版本立即重新取快照。
  慢客户端可明确断开控制连接；不阻塞媒体、不恢复或重启接收端。
- runtimeInstanceId 改变时废弃旧目标和未决操作缓存，重新同步，不给旧命令换 epoch 自动重放。
- 不要求无限事件持久化或 replay endpoint；快照校准即可恢复当前事实。
  合并未发布的中间状态不预分配序号，已声明的组不能静默丢一部分。

### F3 精确逐路下屏

1. 校验类型、能力、epoch，并按 epoch＋clientInstanceId＋commandId 查去重记录。
2. 有界排队；queued 不是媒体效果成功。
3. 在实际 mutation owner 上原子验证 session generation、slot/binding、lifecycle。
4. 逻辑撤销/隔离该呈现，retention 只交对应协议 owner。
5. 发布受影响功能组、操作终态；查询/回执如实区分未变更拒绝与部分执行失败。
6. applied 是精确呈现已撤销且清理请求已交 owner，不等于所有媒体/协议已关闭。
   HID parked observer、AirPlay scoped disconnect、WebCast leave/kick 由产品适配保持。

### F4 逐路音频意图

显式 enabled=true/false，无 toggle。同一目标重复设相同值不得反转状态或重置模式。
applied 表示选择意图提交，effective 集合另行报告；独占模式合法改变其他音源参与
不属于误停其视频/会话。音频选源与实际听感的关系由产品观察，协议不得宣称已听到声音。

### F5 超时、重试、过期与背压

同去重键同值返回原操作，同键异值 INVALID_ARGUMENT；
保证窗口内不淘汰结果，受理时预留结果存储，饱和返回 BUSY。
客户端仅在声明的 replayWindowMs 内重试同一意图；
超窗/断线后先查询原操作或重新同步，NOT_FOUND 表示 unknown outcome，不表示未执行。
TIMEOUT 也不等于取消、回滚或媒体停止。没有跨重启 exactly-once 保证。
比较载荷使用解析后的规范值，不用 JSON 字节顺序判断相等。

### F6 关闭与失败

产品退出先拒绝新命令并封交互，未决结果明确为未完成/不可知。
具体协议 callback join、provider、共享图和 HWND 退出顺序仍由产品所有者负责。
协议要求关闭后旧实例/旧目标失效，不规定 GStreamer 或各协议内部的 teardown 实现。

## 9. P1 配置协议（可独立后续采纳）

将 r0 的三个单字段 setter 收敛为一个方法，读取复用 getStatus 的新 optional section：

| 新项 | 类型 | 用途 |
| --- | --- | --- |
| cast.setPresentationSettings | method | 单字段设置；返回 CastControlOperation |
| cast.presentationSettingsChanged | event | 独立 settingsContext＋CastPresentationSettingsState |
| cast.presentationSettings | capability | 可配置字段、live/restart-only、可持久化能力 |
| CastStatus.presentationSettings | optional section | configured、applied、pendingRestart、保存状态 |

详细字段、流程、部分失败和实施验收见
[第二批呈现配置接口计划](../implementation/UNIFIED_PRESENTATION_SETTINGS_PLAN.md)。
本节与该计划共同构成待采纳的 P1 提案；不扩大 P0 必选字段或交付范围。

建议 schema 增量：
- CastSetPresentationSettingsParams：公共四个命令字段 R；
  expectedSettingsRevision:十进制字符串 R；patch:CastPresentationSettingsPatch R；
  persist:bool R（显式选择，不隐式落盘）。
- CastPresentationSettingsPatch：以下字段均 optional，但每个请求必须恰好一个：
  capacity:uint32(min1)、layoutMode:string、audioControlMode:enum、
  audioMixMode:enum、enabledProtocols:protocol[]、profileHint:string。
- CastPresentationSettingsValues：上述设置值的当前完整集合，实例支持字段由 capability 声明。
- CastPresentationStartupSettings：capacity、enabledProtocols、profileHint；
  只包含支持的 restart-only 字段。
- CastPresentationSettingsState：settingsRevision/settingsEventSequence:十进制字符串 R；
  configured/applied:Values R；activeStartup:StartupSettings R；pendingRestart:string[] R；
  persisted:bool R；unsavedFields/unappliedFields/lockedFields:string[] R；storageState:enum R；
  applicationIssues:CastPresentationSettingIssue[] R；persistedValues:Values O；
  storeRevision/appliedControlRevision:十进制字符串 O；persistError:string O。
- CastPresentationSettingIssue：field:string R；kind:enum R；reason:string(max128) O；statusCode:uint32 O。
- CastPresentationSettingsCapability：fields:string[] R；liveFields:string[] R；
  restartOnlyFields:string[] R；supportsPersistence:bool R；
  capacityChoices:uint32[] O；layoutModes:string[] O；profileHints:string[] O；minEnabledProtocols:uint32 O。
  对应字段支持时，其 choices/modes/minimum 条件必选；音频模式沿用 audioPolicy 能力。
- CastControlCapabilities.presentationSettings：新增 optional capability 对象；支持 P1 时条件必选。
- CastPresentationSettingsOperationResult：field、settingsRevision、configurationStatus、
  applicationStatus、persistenceStatus R；appliedControlRevision O。
- CastControlOperation.settingsResult：optional 增量；kind=setPresentationSettings 时条件必选。
- CastSettingsEventContext：controlVersion、runtimeInstanceId、settingsRevision、
  settingsEventSequence R；独立于 P0 CastControlEventContext。
- CastPresentationSettingsChangedEvent：settingsContext:CastSettingsEventContext R；settings:State R。

layout/audio mode 可声明 live；capacity/profile/protocol enable 首版由 NearCast
声明 restart-only；pendingRestart 比较 configured 与本轮 activeStartup，
不把能力限制造成的 applied 不同永久标成等待重启，不授权自动重启。
去重先于 settings revision 检查；同键重试不被自身提交误拒绝。版本冲突拒绝，
禁止最后写覆盖别人配置。persist=true 先仅保存 patch 字段，再提交配置并尝试 live apply：
保存失败不改 configured/applied；保存成功而 live apply 失败则如实报告部分提交，
不通过音频模式反向切换补偿。不得存 SessionKey/slot/临时开声选择/秘密。

设置事件不计入 P0 eventSequence；独立 settingsEventSequence 避免旧客户端误报缺口。
P1 客户端分别应用两个流的快照屏障；设置事件携完整设置替换值，
appliedControlRevision 关联已采用政策的 P0 版本。请求同时含两部分时在同一 host
提交边界捕获，跨流网络到达顺序不保证。P0 unifiedControl 不隐式要求 P1 section。
协议只定义可观察保证；文件路径、原子替换方法、默认选项由 NearCast 实现。

## 10. capability、错误和兼容增量

P0 新 capability：
- cast.presentation → CastPresentationCapability：统一呈现、会话/接收器投影与严格目标支持。
- cast.audioPolicy → CastAudioPolicyCapability：模式和逐路意图/有效集。
- cast.controlOperations → CastControlOperationsCapability：去重窗口、结果查询和队列限制。

既有 CastStatusCapability.sections 增加支持的新 section 名；
可增加 optional supportedControlVersions:uint32[] / supportsAtomicUnifiedSnapshot:bool。
不能改变已有 required fields，也不把未知 optional 值伪装成 false 或已验证。

复用现有 SUCCESS、NOT_SUPPORTED、INVALID_STATE、BUSY、TIMEOUT、
INVALID_ARGUMENT、OUT_OF_RANGE、NOT_FOUND、INTERNAL_ERROR、UNAVAILABLE。
精确方法在 registry 中绑定适用错误集合：
- capability query：SUCCESS / NOT_SUPPORTED / UNAVAILABLE。
- 精确写：SUCCESS / NOT_SUPPORTED / INVALID_ARGUMENT / INVALID_STATE /
  BUSY / UNAVAILABLE / INTERNAL_ERROR。
- 操作查询：SUCCESS / NOT_SUPPORTED / INVALID_ARGUMENT / INVALID_STATE /
  NOT_FOUND / UNAVAILABLE。
- P1 配置额外允许 OUT_OF_RANGE；异步失败通过 OperationRecord 关联标准 statusCode。
既有 getStatus 的 errors 绑定需补充 NOT_SUPPORTED（未知 controlVersion/未支持分组），
并记录 UNAVAILABLE（无法形成承诺的完整快照），保留旧参数请求的原有行为。
RPC 方法未知仍走现有 RPC_METHOD_NOT_FOUND；已登记但该实现不支持按原有 NOT_SUPPORTED 规则，
不关闭正常控制会话。不为本产品新增 frame、CONTROL、媒体 codec 或秘密字段错误码。

业务 outcomeReason 为新 schema 内的有界字符串，首批规范值包括
STALE_TARGET、NOT_PRESENTED、COMMAND_ID_CONFLICT、INTENT_APPLIED、
PRESENTATION_WITHDRAWN、OWNER_UNAVAILABLE、PARTIAL_EXECUTION、
CONTROL_FAILED、SETTINGS_ACCEPTED。它们不是另一个数值错误空间。

旧 method/event/capability ID 和字段 ID 不重排、不复用，不给旧字段增加 required 约束。
method/event/capability 是各自的登记空间，不能把跨类别相同数值误判为冲突。
不支持新 feature 的旧端继续原有工作。新客户端发现旧端后明确显示能力不足，
不从旧 activeProtocol 或零计数猜测多路状态。

## 11. AXTP 仓库实际修改落点

当前上游仓库使用 contract/、workspace/、tooling/ 布局；不能照旧 README 路径盲改。

| 路径 | 需要做什么 |
| --- | --- |
| contract/registry/domains/cast/domain.yaml | 新 method/event/capability/schema，扩展旧 optional 字段及错误/绑定/bitOffset |
| workspace/protocol/cast/ 对应功能说明 | 新 presentation/audioPolicy/controlOperations 功能解释；遵守文件 generated 标记，不手改生成说明 |
| workspace/flows/ 新多路接收控制流程 | F1–F6 时序、状态、拒绝/超时/重连分支 |
| conformance/cases/ | 下节正反向案例；manifest/profile 关联及 fixture 支持 |
| contract/protocol/axtp.protocol.yaml | 按工具生成，不手改 |
| contract/generated/**、contract/mcp/** | 刷新方法/事件/capability/schema 展示及机器合同 |
| tooling/generators/** | 仅在现有生成器不能表达已批准事实时改 emitter/validator；不能靠手改生成物补齐 |
| release/** | 变更说明、目标 spec 版本、产物和 runtime update 合同；版本号由规范发布流程确定 |

已核验 tooling/generators/package.json 的命令：
```sh
pnpm --dir tooling/generators install --frozen-lockfile
pnpm --dir tooling/generators build
pnpm --dir tooling/generators lint
pnpm --dir tooling/generators test
pnpm --dir tooling/generators validate:sources
pnpm --dir tooling/generators generate
pnpm --dir tooling/generators validate
pnpm --dir tooling/generators validate:protocol
tooling/scripts/validate-conformance.sh
tooling/scripts/check-generated-drift.sh
```

上列为 AXTP 任务将来执行的检查；本次没有在主规范仓库执行，也未伪造生成结果。
新增 adopted/draft 状态、capability/ID 及公开版本必须经规范流程确认。

## 12. 必须补的 conformance 案例

| 案例组 | 至少覆盖 |
| --- | --- |
| C01 capability | 旧端缺 feature、完整 v1、部分 capability、方法/事件绑定；未支持不关闭 session |
| C02 snapshot | 0/1/多路、三协议、缺失整组字段、同一版本交叉引用；无帧不能冒充无连接 |
| C03 reconnect | 订阅先后边界、快照屏障、断线期间加入/撤下/新代次、epoch 更换 |
| C04 feature batch | sessions/slots/audio 同提交，分片缺失/重复/乱序、半组快照禁止、慢客户端溢出 |
| C05 fencing | 错 session generation/slot/binding/lifecycle/runtime；排队后槽位重用；拒绝且新目标未变 |
| C06 dedup/result | 同键同值/异值、回执丢失、事件先于响应、超时已提交、过窗 unknown、队列/结果满 |
| C07 audio | 显式 enable 幂等、selected/effective 不同、exclusive 合法联动、不支持模式 |
| C08 stop | 仅目标 owner 清理；其他 session/图不被全局关闭；部分执行与未执行拒绝不同 |
| C09 encoding | JSON/既有合法对象编码，超过 2^53 的十进制值、uint64 上界及非法负数/指数/溢出 |
| C10 legacy | 旧 ID/字段兼容、未知 optional 忽略、旧单源结果不被改写、缺新 context 的事件不混入序号流 |
| C11 privacy | capability/status/事件/失败不泄漏密码、投屏码及 hash、token、SDP/ICE、私钥 |
| C12 P1 | 单字段 patch、去重先于版本校验、live/restart-only、容量限制与 pending 区分、禁止自动重启、字段级保存和部分失败、独立事件流/P0 兼容；详见配置计划 PS-01～PS-12 |

协议 conformance 使用参考模型/替身所有者证明消息与状态保证；
真实 HWND/GStreamer 和人的听感验收仍归 NearCast，不把它们变成 AXTP 协议测试。

## 13. 提交链与后续接入顺序

1. AXTP 主规范完成本清单的逐项评审、登记、schema、流程、生成和 conformance；
   记录最终名称、ID、字段 ID、版本、采用状态和实际验证输出。
2. cpp-runtime 将 AXTP_SPEC.lock.yaml 升级到批准 tag/commit，使用其自有 generator
   生成 C++ 产物并验证版本/codec/conformance，不手写 include/core/protocol/generated。
3. Axent 更新 runtime 指针并支持新公开控制项；不承接 NearCast 业务状态机。
4. NearCast 更新 Axent 指针，绑定实际采用的合同，实现共享宿主和控制服务，
   运行原定重连/旧目标/逐路隔离验收。旧表面留有明确修订映射。

本清单建议优先 P0；P1 独立登记。这里没有要求先在 cpp-runtime 中实现投屏业务。
当前自动检查继续停止，软件运行状态和既有工作区修改不因文档整理而改变。

