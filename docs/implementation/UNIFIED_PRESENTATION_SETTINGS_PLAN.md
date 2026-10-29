# 第二批：呈现配置接口与落地计划（P1）

> 2026-10-24 启动配置更新：正式 Unified 接收端不再读取或保存投屏配置。
> 启动值仅来自参数与 EXE 默认值，Launcher 负责记忆。实时控制保持可用，
> capability `supportsPersistence=false`，`persist=true` 明确拒绝。下文的保存流程
> 属于历史设计／通用存储合同验证，不能当作当前产品能力；见
> [当前启动合同](../../scripts/STARTUP_CONTRACT.md)。


日期：2026-10-20。状态：**Proposed / 文档计划；尚未采纳、分配 ID、实现或部署**。

用户授权：将第二批配置接口纳入文档计划。本稿细化
[AXTP 扩展请求 r1 第 9 节](../contracts/AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md)，
不扩大 P0 的完成范围，不要求已开始的 P0 任务顺带实现 P1。
以下是待采纳的明确设计选择，采用前应由 AXTP 规范与 NearCast 产品合同共同核对。

## 1. 工作界定

| 项 | 内容 |
| --- | --- |
| Role | 配置对象、schema、mutation 和失败/同步行为建模，附后续实施分步计划 |
| Authority | 用户本次授权；已有布局/音频政策、层级边界、r1 精确命令及版本合同 |
| Objective | 用户可读写布局、音频模式、容量及启用协议等设置，并准确知道生效/保存结果 |
| Non-goals | 不改 FIFO/音频仲裁/时钟，不热重建共享图，不自动重启，不实现远程权限或新设置 UI |
| Required Analysis | 配置版本竞争、延迟生效、去重、落盘与 live apply 部分失败、P0 客户端兼容 |
| Required Output | 字段表、接口/schema 增量、状态定义、操作/事件流程、实施依赖和验收清单 |
| Quality / Evidence Gate | 每字段有 owner/生效方式；每失败有可观察结果；不伪称配置已保存或实际画音正常 |
| Handoff | AXTP 采纳 P1；下游按批准合同封包、实现、验证；本次没有执行编码/媒体验收 |

依据：
[层级边界](../architecture/LAYER_BOUNDARIES.md)、
[音频政策](../architecture/PRESENTATION_AUDIO_POLICIES.md)、
[布局政策](../architecture/PRESENTATION_LAYOUT_MODES.md)、
[App 接入方案](UNIFIED_APP_CONTROL_PLANE_PLAN.md)。
已有 runtime 三个 live setter 和 AudioPolicyEngine 是实现依据，非新的产品政策授权。

## 2. 最小协议表面

| 项 | 用途 |
| --- | --- |
| cast.setPresentationSettings | 单字段配置命令；复用 P0 命令身份、去重及操作查询 |
| cast.presentationSettingsChanged | 完整设置状态事件，使用独立 settings 同步上下文 |
| cast.presentationSettings | 可选 capability；报告支持字段、live/restart-only 以及保存能力 |
| cast.getStatus 的 presentationSettings section | 设置快照；不新增专用 getter |
| CastControlOperation.settingsResult | P1 配置结果详情；对 P0 是 optional 字段 |

getControlCapabilities 的响应增加 optional presentationSettings:CastPresentationSettingsCapability；
仅支持 P1 时返回该对象，并同时公布对应 method/event/status section。
P0 其他 required 字段不变；只公布一个方法名不等于完整实现此 feature。

读取示例：getStatus(controlVersion=1, include=[unifiedControl, presentationSettings])。
presentationSettings 只有支持 capability 且明确请求时必需；
P0 unifiedControl 分组不自动增加 P1 required 字段。
不支持该 feature 返回 NOT_SUPPORTED，不向旧接口填伪成功的默认值。

## 3. 字段、范围与生效方式

| patch 字段 | 类型/支持值 | NearCast 首版生效方式 | 实际 owner / 观察点 |
| --- | --- | --- | --- |
| layoutMode | capability 声明的 string；当前 fixed-ratio / auto-fit-content | live | 既有 SetLayoutMode；policy 已采用与 layoutSettling 分开 |
| audioControlMode | automatic / manual | live | SetAudioControlMode / AudioPolicyEngine |
| audioMixMode | exclusive / mix | live | SetAudioMixMode / AudioPolicyEngine |
| capacity | uint32，必须属于该实例 capacityChoices | restart-only | 宿主启动配置及 PresentationCapability；不运行中重建图 |
| enabledProtocols | 不重复的 hid/airplay/webcast 数组；整体集合替换 | restart-only | 三协议产品组合装配；不是逐路清退命令 |
| profileHint | capability 声明的不透明 string；产品可映射 legacy/unified | restart-only | App 全组合 profile；不借用 HID-only 环境变量冒充全局 profile |

产品容量选择维持 1/2/4/9/16，内部 1..16 与硬上限不等于全都已真机验证。
字段数值在 choice 范围内不代表相应物理性能通过；实际限制继续使用已有政策，
并在 presentation 的 configured/validated/effective/applied 中如实呈现。

enabledProtocols 的空集合可表示下次启动关闭三种接收能力，但控制服务/设置界面保留；
该行为仅在 App 能独立启动控制服务且能力明确声明允许空集合后开放。
首个不支持此组合的实现返回 OUT_OF_RANGE，并公布 minEnabledProtocols=1；
不得在当前投屏中立即断流。

profileHint 是产品 profile 标识，不是 AXTP wire/header profile。允许值必须显式声明，
不能因字符串可解析就承诺整个对应产品组合已实现。

capability.fields 是可表达的字段；liveFields/restartOnlyFields 恰好分区。
支持 capacity/layoutMode/profileHint 时，对应 capacityChoices/layoutModes/profileHints
条件必选且非空；支持 enabledProtocols 时，允许集合来自 presentation.protocols
中的已支持协议，并必须声明 minEnabledProtocols。音频可选模式沿用
audioPolicy.controlModes/mixModes，不用隐藏默认补齐未声明的模式。
当前权限/部署锁定见 lockedFields，执行时再次校验。外部显式启动覆盖若锁定字段，
报告该来源并拒绝写入；不把所有历史 CLI 参数擅自都升级成永久锁。
App 装配实施时需固定启动覆盖与用户设置优先关系；工程接收端不是 P1 首发入口。

## 4. 设置状态的确切含义

| 字段 | 含义 |
| --- | --- |
| settingsRevision | 当前 runtimeInstanceId 内设置状态的单调版本，十进制字符串；用于乐观并发校验 |
| settingsEventSequence | 独立 settings 事件流的发布序号；不是 P0 eventSequence |
| configured | 用户当前期望的配置；包含未保存及等待重启的值 |
| applied | 运行组合实际采用的配置值；audio mode 指政策，不代表真实出声 |
| activeStartup | 当前运行组合启动时接纳的 restart-only 配置意图 |
| pendingRestart | configured 的 restart-only 字段与 activeStartup 不同的字段名集合 |
| persistedValues | 当前已知持久启动配置的投影；存储未知/损坏时省略 |
| persisted | configured 与已知 persistedValues 完全一致；未知时 false；不代表本次发生磁盘写入 |
| unsavedFields | 已知持久配置与 configured 不同的字段集合；未知时列全部支持字段 |
| unappliedFields | live 字段期望与已确认政策值不同；不能把 layout 动画未结束放在这里 |
| storageState | absent / loaded / saved / invalid / unavailable |
| storeRevision | 有效设置文件的版本，十进制字符串；无文件/未知时省略 |
| lockedFields | 当前不允许修改的字段名；原因可在 applicationIssues 描述 |
| applicationIssues | limitedByValidation / limitedByHardLimit / liveApplyFailed / startupFailed / locked / unknown 等字段级问题 |
| appliedControlRevision | 已确认应用政策对应的 P0 控制状态版本，可省略；用于跨流校准 |
| persistError | 脱敏保存错误摘要，可省略；无原始请求、秘密或私钥路径 |

applied 中无法确认的字段省略并记录 applicationIssues，不用 configured 值补成已应用。
activeStartup 在启动配置解析和显式覆盖后捕获，表示本轮接纳的配置意图；
它不是运行中重新计算的 effective capacity，也不是上次文件值的别名。

settingsRevision 在 configured/applied/persistence/问题状态等设置事实发生提交时推进；
媒体计数、逐路开声、布局插值进度和普通帧到达不推进它。
相同配置、同样保存状态的 no-op 不推进；只有保存元数据改变也应推进。
进程重启用新的 runtimeInstanceId 重新建立版本，不跨实例比较大小。

activeStartup 解决容量受限造成的区别：期望 9、启动已接纳 9、实际容量被限制到 4，
应显示 applied.capacity=4 和限制原因，pendingRestart 不应永远包含 capacity。
新改为期望 2 时才重新标记等待重启。协议 enable 的 applied 是采用的启用政策；
各协议是否 Ready 继续看 receivers，不以启用配置证明连接正常。

无设置文件时，persistedValues 可为明确的当前构建默认启动投影、storageState=absent；
这不构成“文件已经写入”。persisted 表示与已知启动投影一致，
具体写入是否成功必须看操作的 persistenceStatus。

## 5. 请求与操作结果

请求公共字段：controlVersion、runtimeInstanceId、clientInstanceId、commandId。
另需 expectedSettingsRevision、patch、persist。patch 恰好一个字段；
空 patch、多字段 patch、未知字段/类型均拒绝。没有隐式“保存全部”。
全局设置不带 session/slot target；它针对当前宿主设置集合，不针对一次上屏。

```json
{
  "id": 201,
  "method": "cast.setPresentationSettings",
  "params": {
    "controlVersion": 1,
    "runtimeInstanceId": "11111111-1111-4111-8111-111111111111",
    "clientInstanceId": "22222222-2222-4222-8222-222222222222",
    "commandId": "44444444-4444-4444-8444-444444444444",
    "expectedSettingsRevision": "7",
    "patch": {"capacity": 4},
    "persist": true
  }
}
```

所有 ID/数值均为虚构示例，不修改当前测试配置。

处理顺序必须是 epoch/格式/权限检查 → 查同键去重 → 在 settings owner 处再次
比较 expectedSettingsRevision/能力/锁定状态 → 执行。去重优先于版本检查，
否则原命令重试会被其自己推进的版本误拒绝。
排队期间另一个配置请求已提交，则本请求 INVALID_STATE / SETTINGS_REVISION_CONFLICT；
客户端重取快照，由用户决定是否再提交，不自动替换 expected revision。

CastControlOperation 对 kind=setPresentationSettings 增加 required-on-this-kind 的
settingsResult，P0 其他 operation 不要求：

| 字段 | 类型/含义 |
| --- | --- |
| field | 本次唯一 patch 字段名 |
| settingsRevision | 此操作记录最近确认的设置版本；终态为完成后的版本，拒绝时为检查到的版本 |
| configurationStatus | notCommitted / unchanged / committed |
| applicationStatus | notAttempted / unchanged / applied / pendingRestart / failed |
| persistenceStatus | notRequested / pending / unchanged / stored / failed |
| appliedControlRevision | P0 政策版本，可选；不能拿它替代 settingsRevision |

P1 的 applied 终态表示配置意图已接受且本次应完成的 live apply/保存步骤完成；
restart-only 请求可 applied＋applicationStatus=pendingRestart，明确不是软件已重启。
failed 可能已有保存或配置提交，结果必须逐项说明；不得声称“失败所以什么都没发生”。
queued/executing 阶段尚未提交时 configurationStatus=notCommitted、
applicationStatus=notAttempted；保存请求等待 worker 时 persistenceStatus=pending。
这些是操作进度，不允许客户端将中间记录当作终态成功。

P0 appliedRevision 继续定位 P0 控制投影；P1 设置版本由 settingsResult.settingsRevision
表达。仅配置 metadata 变化时不需要伪造新的媒体/slot 控制 revision。

## 6. live、延迟应用与保存的时序

### L1 不保存（persist=false）

1. 完整校验后提交该字段 configured。
2. live 字段调用既有 setter，并从 owner 捕获实际政策值；restart-only 仅计算 pendingRestart。
3. 发布设置状态和操作结果；持久配置不变，重算 unsavedFields。
4. live apply 失败保留 desired/applied 差异与真实错误，不通过反向模式切换“回滚”。

### L2 保存（persist=true）

1. 完整校验，预留单个设置写事务；在存储 worker 上仅更新 patch 字段的持久 override。
2. 原子替换成功后，提交 configured/持久投影，再尝试 live apply 或标记 pendingRestart。
3. 落盘失败时不改变 configured、不调用 live setter；报告 failed、notCommitted、
   notAttempted、failed。保存失败诊断可使 settingsRevision 推进，配置值本身保持。
4. 文件已写但 live apply 失败时，报告 failed＋committed＋failed＋stored，
   保留可观察差异。不能用恢复旧音频模式补偿，因为它可能重新选择音源。
5. 不保证磁盘与媒体图跨资源原子提交。若进程在落盘后、回执前退出，
   下次启动可加载新值；旧操作结果依 P0 规则保持 unknown，不自动重放。

同值 persist=true 可仅保存该字段；它不隐式保存其他字段的临时修改。
如果对应 override 已存在且相同，则 persistenceStatus=unchanged。
无文件/字段依赖默认值但用户明确要求保存时，应写入该字段的明确 override。
同值不重新执行已确认的音频模式变更；同一 commandId 重试只返回原结果。
若前次 configured 已提交而 live 政策未采用，新 commandId＋最新 revision 可显式重试；
不能据 configured 相等直接吞掉重试。

### L3 既有音频/布局语义

- manual 禁用当前选择；automatic 依现有准入顺序选择；设置相同模式不重新重置选择。
- mix→exclusive 保留最近启用；exclusive→mix 不恢复之前禁用的来源。
- 政策应用不重建视频/音频图，不推进无关的 session/track/slot 身份。
- layout setter 采用模式后仍可能 layoutSettling=true；配置成功不等于动画已经结束。
- graph 故障或静音内容不自动变成“设置失败”；政策值、effectiveAudioSessions
  和人的听感是不同证据。必须按 setter 的结构化结果和实际快照报告，不能猜 bool=false 的原因。

### L4 延迟配置恢复与显式重启

P1 没有重启 API。取消某字段的等待重启，可显式把它设回 activeStartup 值；
不改变当前会话。不保存的临时配置在进程退出后丢弃，不做退出时自动保存。
用户明确触发的软件重启由 App 的独立退出/启动路径负责，新的运行实例重新读取配置；
旧 runtimeInstanceId 的待命令不能自动带入。

## 7. 事件同步与 P0 兼容

P1 设置事件使用独立的 settings 同步流，不加入 P0 的 feature-batch 序号：
- CastSettingsEventContext：controlVersion、runtimeInstanceId、settingsRevision、
  settingsEventSequence，全部 required。
- CastPresentationSettingsChangedEvent：settingsContext:CastSettingsEventContext R；
  settings:CastPresentationSettingsState R。
- settings 中 revision/sequence 与 settingsContext 相同；事件是完整设置状态替换。
- P0 eventSequence 的计算范围保持 r1 的 5 个新事件＋带 context 的 windowChanged；
  未支持 P1 的客户端忽略新设置事件，不因此误报 P0 丢事件。
- P1 客户端先订阅设置事件，再取同时含 P0/P1 section 的 getStatus；
  对两个流分别按各自屏障丢弃过期缓冲，不比较不同流的序号。
- 设置事件允许合并未发布的中间状态；缺口/溢出/epoch 更换重新取快照。

settingsEventSequence 在每次发布设置事件时推进，同一运行实例内所有订阅者共享；
合并未发布状态不预占序号。快照本身不推进事件序号。

设置模式变化会产生 P0 audioPolicy/presentation 的真实功能事件，
保存 metadata 本身不会冒充媒体变化。跨流无网络到达顺序保证；
appliedControlRevision 是对应已应用政策的 P0 版本下界。
需要同时呈现模式和有效音源的客户端，等待 P0 模型达到该版本，或重取合并快照。
新的 getStatus 捕获必须保证设置和相关 runtime 政策属于同一 host 提交边界。

## 8. 持久化与并发边界（NearCast 实现）

存储是每用户设置，不与身份/设备选择文件混写。
建议新文件使用 settingsSchemaVersion、storeRevision、overrides：

```json
{
  "settingsSchemaVersion": 1,
  "storeRevision": "12",
  "overrides": {"capacity": 4}
}
```

仅白名单设置字段可落盘。禁止写入 SessionKey、binding/lifecycle、临时逐路开声列表、
密码、投屏码及 hash、token、SDP/ICE 或私钥内容。身份仍走已有独立 ACL/provisioning。

单写者租约与专用 worker 保护用户设置；另一实例没有写租约时只提供真实能力或 BUSY。
写入前在租约/锁保护下重读 schemaVersion、storeRevision 和已知字段，
与已知持久投影比较。若外部已修改，则刷新存储观察、拒绝覆盖并返回
SETTINGS_STORE_CHANGED，要求客户端重新同步；不能把原子文件替换误当成跨实例 CAS。

建议同目录临时文件、校验完整内容、flush/原子替换。磁盘满、ACL 拒绝、
替换失败均保留原有效文件；不截断原文件，不在控制/图锁内等待文件 I/O。
旧/损坏/未知更高 schemaVersion 文件不静默重写；报告 invalid/unavailable，
保留原文件。有效启动默认可用于只读运行，但不能假装已经恢复或保存了原配置。
不新增文件监听自动改变 live 政策。

设置事务占用的是逻辑写预留，不是 UI、媒体或全局宿主锁。等待落盘时 P0
逐路控制、provider poll、snapshot 和媒体提交应继续；其他设置写有界等待或 BUSY。
退出时封新写入并 join 写 worker，不能让迟到回调作用于新运行实例。

## 9. AXTP P1 schema 追加清单

P1 仍复用 controlVersion=1，通过独立 capability 协商；不新增 wire opcode、
request envelope 或通用事件机制，不手编 ID。

| schema/增量 | 字段要求 |
| --- | --- |
| CastSetPresentationSettingsParams | 公共四个命令字段、expectedSettingsRevision、单字段 patch、persist 均 R |
| CastPresentationSettingsPatch | §3 六字段均 O，语义校验恰好一个；不将 schema 可选误解成允许空对象 |
| CastPresentationSettingsValues | 当前支持的六字段值；字段类型同 §3；不支持的字段缺省并由 capability 说明 |
| CastPresentationStartupSettings | capacity、enabledProtocols、profileHint；只包含本实例支持的 restart-only 字段 |
| CastPresentationSettingsState | §4 中 revision/sequence、configured/applied/activeStartup、pendingRestart、persisted、unsavedFields/unappliedFields、storageState、lockedFields、applicationIssues 为 R；persistedValues/storeRevision/appliedControlRevision/persistError 为 O |
| CastPresentationSettingIssue | field:string R；kind:enum R；reason:string(max128) O；statusCode:uint32 O |
| CastPresentationSettingsCapability | fields/liveFields/restartOnlyFields:string[] R；supportsPersistence:bool R；capacityChoices:uint32[] O；layoutModes:string[] O；profileHints:string[] O；minEnabledProtocols:uint32 O |
| CastControlCapabilities.presentationSettings | 新 optional capability 对象；支持 P1 时条件必选 |
| CastPresentationSettingsOperationResult | §5 六字段；appliedControlRevision O，其余 R |
| CastControlOperation.settingsResult | 类型为 SettingsOperationResult；对 kind=setPresentationSettings 条件必选，其他 kind 为 O |
| CastSettingsEventContext | §7 四字段 R，独立于 CastControlEventContext |
| CastPresentationSettingsChangedEvent | settingsContext R；settings R |
| CastStatus.presentationSettings | 新 optional section；P1 支持且请求时必需 |

十进制版本字段沿 r1 的 string/uint64 边界规则；不是 AXTP request id。
能力里 restartOnlyFields/liveFields 不能重叠；未知模式不能当作自动默认。
P0 schema 必需字段与错误码不变，P1 增量正式采纳前不得暴露为已支持。

## 10. 错误与部分结果表

| 情形 | 标准状态 / reason | 允许的状态变化 |
| --- | --- | --- |
| 空/多字段 patch、类型错、同键异值 | INVALID_ARGUMENT | 无配置 mutation |
| 数值不在声明选择范围、协议集合太少 | OUT_OF_RANGE | 无配置 mutation |
| capability/字段/模式不支持 | NOT_SUPPORTED | 无配置 mutation |
| epoch 或 settings revision 过期、字段锁定 | INVALID_STATE / SETTINGS_REVISION_CONFLICT 或 SETTINGS_LOCKED | 无本请求配置 mutation |
| 其他写事务/队列/缓存饱和 | BUSY | 无配置 mutation |
| 保存前发现外部 store 改动 | INVALID_STATE / SETTINGS_STORE_CHANGED | 只刷新存储观察，不覆盖文件或 live 政策 |
| 文件保存失败 | INTERNAL_ERROR / SETTINGS_PERSIST_FAILED | configured/applied 不变，保存错误可观察 |
| 保存后 live apply 失败 | UNAVAILABLE 或 INTERNAL_ERROR / SETTINGS_LIVE_APPLY_FAILED | configured/已保存值可变，applied 如实捕获 |
| 同值已生效，仅保存成功 | SUCCESS / SETTINGS_SAVED | 不重置音源、不重建图 |
| restart-only 配置成功 | SUCCESS / SETTINGS_PENDING_RESTART | 当前图和会话不变 |
| 相同请求重复查询/重试 | 返回原 operation | 不再次写盘或执行政策 |
| 客户端超时或跨进程未知结果 | P0 原有规则 | 不代表取消，不自动补发或重启 |

错误 reason 是有界产品字符串，statusCode 使用已有标准 registry；不分配新数值错误空间。

## 11. 分步实施计划与证据

| 步骤 | 内容 | 退出依据 |
| --- | --- | --- |
| P1-A 协议采纳 | AXTP 登记 method/event/capability 与本稿 schema、独立流、部分结果；生成及 conformance | P1 公开版本/ID/字段/向量可定位；P0 兼容用例通过 |
| P1-B 读模型 | settings owner、启动采用记录、capability、合并快照；先不暴露写支持 | configured/applied/持久值、容量受限、两个同步屏障真实 |
| P1-C live 写入 | 单字段版本检查、去重、三个既有 setter、结果和事件 | 同值不重置、失败不伪造、P0 精确控制可并行 |
| P1-D 延迟配置 | capacity/protocol/profile 的 configured 与 activeStartup | 不清退当前源、不热重建图、不自动重启；明确 pendingRestart |
| P1-E 持久化 | 白名单文件、原子写、单写者、外部变化检测与故障结果 | 原文件保护、单字段保存、跨退出/重启语义明确 |
| P1-F 验收/产品接入 | 下表所有纳入字段的用例，逐项开放 capability 和设置入口 | 声明的字段都有真实可用实现，不支持项保持不支持 |

后续封包前明确 App 启动配置来源/锁定映射、实际设置文件位置及迁移策略，
并固定测试命令；这不授权当前会话开始代码或跨仓库实现。
GUI 完整设置页面、远程鉴权和默认 profile 推广不属于这些接口的隐含完成条件。

验收案例为计划，未注册新 CMake 测试、未执行：
- PS-01：能力缺省、字段集合/两种生效分类、非法/空/多字段 patch。
- PS-02：排队后 revision 冲突、同键同值、异值、同值保存/显式失败重试。
- PS-03：mode 切换沿既有选择语义；相同值不重置逐路禁用；layoutSettling 不误报。
- PS-04：restart-only 不改变当前 pipeline/branch/session/slot，不自动关闭或重启。
- PS-05：容量被限制、未验证、当前实际生效不同于期望时，pendingRestart 不永久误标。
- PS-06：磁盘满、权限拒绝、替换失败，旧文件与当前 live 政策不被误改。
- PS-07：保存成功后 live apply 失败；单字段保存不夹带其他未保存修改。
- PS-08：落盘后回执丢失/进程退出、有效/损坏/未知版本文件、跨实例旧命令。
- PS-09：第二写者、外部文件改动、写 worker 阻塞时 P0 控制和媒体服务继续。
- PS-10：P0-only 客户端遇 P1 事件不误报缺口；P1 两个流分别重连并校准。
- PS-11：设置与实际政策合并快照不拼接；应用结果可关联 P0 控制版本。
- PS-12：文件、快照、错误及事件均无秘密/临时会话；旧 cast.* 兼容保留。

存储故障使用独立临时目录/替身 store，媒体效果使用合成图/PCM；
人的实际画音验收与自动指标分开，不使用当前运行现场作为主动测试对象。
本次仅交付计划，不恢复已暂停自动观察、不变更当前配置、不声称 P1 已实现。

