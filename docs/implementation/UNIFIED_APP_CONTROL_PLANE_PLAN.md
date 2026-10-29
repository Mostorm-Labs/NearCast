# 正式 App 接入三协议 Unified 控制面

日期：2026-10-20。状态：**架构与分步接入提案；未实施、未部署**。

协议修订：后续登记与实现按 [AXTP 扩展请求 r1](../contracts/AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md)，
以 spec/v0.15.0 为当前锁定基准。P0 是 4 个新方法、5 个新功能事件及 getStatus 扩展；
同步采用功能事件提交组。原控制契约 r0 留档，不直接作为 wire 登记依据。

## 1. 工作合同

| 项 | 本次界定 |
| --- | --- |
| Role | NearCast 产品宿主架构、模块接口、运行时流转及平台控制契约（P14–P17） |
| Authority | 用户批准本次三份交付；[层级边界](../architecture/LAYER_BOUNDARIES.md)和已有音频/布局/逐路控制语义 |
| Objective | 正式 App 复用三协议共享运行时，对 UI/外部端提供同一套精确会话控制 |
| Non-goals | 不改媒体/认证/重试语义，不新增协议，不默认切换 profile，不重启或操作当前接收端 |
| Required Analysis | 工具与 App 组合差异、状态来源、线程/生命周期、兼容、fencing 和重连竞态 |
| Required Output | [能力清单](../architecture/UNIFIED_CONTROL_CAPABILITY_MATRIX.md)、[AXTP 扩展请求 r1](../contracts/AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md)、本接入方案；控制契约 r0 留档 |
| Quality / Evidence Gate | 文档间一致、源码依据可定位、每项 P0 能力有所有者及验收方法；不把设计完成当作功能通过 |
| Handoff | 后续完成 wire 项登记、验证设计和编码任务封包，再执行下面的分步实现 |

采用 Standard 深度。没有 .aegis 项目状态目录，不生成控制清单冒充已有批准。
本次没有冻结 P31 编码执行合同，也不自动进入代码实现。

## 2. 基线和须保留的现场

- 源码基点 d80986d437730d77e07570341bb644ceadaee17a；
  在现有 fix-maximized-admission 工作树中保留尚未提交的 DPI 修复。
- 当前三协议组合入口为 [airplay_protocol_probe.cpp](../../tools/airplay_protocol_probe.cpp)
  中的 AirPlayUnifiedReceiver 构建分支。普通 App 的 ControlPlane 仍有单源分支。
- 用户已报告最新版本没有显示范围问题，并确认当时动态画面及实际声音正常。
  显示验收不扩大为完整稳定性验收。
- 自动观察按用户要求于本地 2026-10-20 13:51 停止。最后观察到的
  确认后输入/提交覆盖约 840.293 秒，8 小时目标未完成；不能继续推算时长。
- 音频依赖必须保留本机核验的修补版 GStreamer 1.28.4：
  gstaudio-1.0-0.dll SHA256
  `2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B`。
  正式打包需关联补丁来源和回归结果，禁止静默回退原版。
- 身份继续使用每台机器独立生成的稳定身份，不复制或散列 receiver.pem。
  当前运行实例不用于新实现的主动复现、调试或自动验收。

## 3. 目标所有者

下列新增类/路径为提案，尚未存在；既有媒体所有者继续复用。

| 模块 | 归属/责任 | 不拥有 |
| --- | --- | --- |
| UnifiedCastHost（拟 src/casting） | 产品组合与串行 host lane；统一启动、poll、退出，唯一 retention 队列消费者 | 协议 wire、媒体解码或新的音频/布局政策 |
| 既有 HidConcurrentPresentationRuntime | 共享图、session/slot、fencing、媒体政策及原子 CaptureControlSnapshot 接缝 | WebSocket JSON、持久化、控制连接 |
| ProtocolOwnerRegistry（宿主私有） | SessionKey 到精确 HID/AirPlay/WebCast owner/fence 的映射；生命周期注销 | 按协议名任意查找“当前一路” |
| UnifiedControlService（拟 src/control） | 有界队列、命令去重/回执、版本、DTO、权限及事件投影 | 直接执行 GStreamer/设备关闭 |
| UnifiedStateProjection（控制服务内） | 同一版本 runtime 捕获＋已收 provider/UI 观察；snapshot 屏障与事件序列 | 从帧计数猜人眼/听感 |
| 既有 ControlPlane | AXTP route/broker 适配；安装身份、请求响应和事件传输 | 产品 session 状态机 |
| UnifiedControlCompatibilityAdapter（拟） | 选择 Legacy 或 Unified 的真实合同投影，显式声明 unsupported | 用旧后端零计数覆盖 Unified |
| 既有 PresentationControlsHost＋视图适配 | native 窗口、码栏和逐路按钮；提交同一控制服务操作 | 第二套布局、媒体播放、直接调用 provider |
| App | profile 选择、安装身份/设置装配、启动/终止意图 | 三协议各建一套最终输出窗口 |

依赖保持 NearCast → Axent → cpp-runtime。新的 DTO 可在 NearCast JSON 边界序列化，
不向 Axent Core 放 cast.*、隐私、布局或产品重试逻辑。

```mermaid
flowchart LR
  App[正式 App] --> Host[UnifiedCastHost]
  Probe[工程测试入口] --> Host
  External[本机 AXTP 控制端] --> CP[ControlPlane]
  CP --> Control[UnifiedControlService]
  UI[WebView 逐路按钮] --> Control
  Control --> Host
  Host --> Runtime[既有共享 PresentationRuntime]
  Host --> HID[UnifiedHidReceiverHost]
  Host --> AP[AirPlayProtocolService / Provider]
  Host --> WC[WebCastUnifiedHost]
  HID --> Runtime
  AP --> Runtime
  WC --> Runtime
```

## 4. 并发和生命周期

### 启动与组合

1. App 先解析显式 profile、安装身份、依赖及启动设置；旧默认 profile 保持。
   Unified 与 Legacy 在一个进程中只选一个输出组合，不重复打开设备/端口。
2. 全进程 DPI manifest 在创建线程前生效；正式 nearcast.exe 需采用已经验证的
   PerMonitorV2 声明，不能只迁移工具目标的资源。
3. native UI HWND 必须先就绪，并在媒体图整个生命周期内有效。
4. 启动一对共享音/视频管线，注入三个启用的 provider；
   HID Axent host 不因 AirPlay/WebCast 会话而取得产品媒体所有权。
5. 安装独立于可选 HID 的 ControlPlane 身份和路由。禁用 HID 或 HID 启动失败时，
   安装 source endpoint 仍有效，控制服务仍可报告真实能力与故障。
6. 启动失败按已成功创建的所有者逆序清理，保留明确错误。
   不静默回退 Legacy；ControlPlane 端口失败不得顺带关闭正在工作的媒体。

### 处理 lane

- Native UI message pump 只由窗口线程运行。WebSocket handler 只做解析、入队和回执，
  不等待图锁、网络清理或设备 lease teardown。
- host lane 负责 provider poll、retention 分发及控制命令推进；
  media/GStreamer/协议 callback 维持现有 reserve/copy/queue 边界。
- 新增 CaptureControlSnapshot 在 runtime 一次锁内取全 session/slot/policy；
  锁外序列化，再和 host lane 的 provider/UI 观察形成发布投影。
- 禁止持有控制队列锁调用 runtime，禁止持有图锁等待 UI/协议回调或 socket send。
- 实现必须展示锁顺序和队列饱和处理；状态事件按语义提交发布，
  不每帧查询全量状态、不启用高频 native/GST 日志。

### 精确下屏和异常

1. 控制请求排队后，owner 再原子验证完整目标并执行既有 ApplyPresentationControl。
2. runtime 隔离目标并生成 retention；唯一消费者按 SessionKey/fence 找 owner。
3. WebCast 调其原有 ApplyRetention；AirPlay 调精确 RetirePresentation/Disconnect；
   HID 保留已有 parked observer/recovery 准入规则。
4. 未匹配 owner 是显式错误；不丢弃请求，不关整个协议，不重启共享图。
   慢 helper 清理由现有 retirement worker 负责，不阻塞其他源。
5. 独占音频的合法 peer 静音/回退保留；A 操作不得使 B 的视频、会话代次或共享
   pipeline epoch 发生无关变化。

### 停止

全局停止是 App 明确退出流程，与逐路 Stop 分开：
先封交互/新命令 → 终结或标明未决操作 → 停协议回调并 join helper →
停 provider/HID host → 停共享 runtime → 销毁借用的 HWND → 停控制端点。
窗口关闭、隐藏、托盘动作按正式 App 原语义逐项核对，不能照抄工具 while-loop
把隐藏解释为全局退出。新设计不授权自动退出/重启。

## 5. 分步实现与前置关系

| 步骤 | 具体变更范围 | 前置/退出依据 |
| --- | --- | --- |
| S0 基线整理 | 独立保留 DPI 修复/回归，固定补丁依赖；新增 wire 项登记或批准的私有映射 | 新 API 数值不能由编码者临时猜；旧 schema/route 兼容记录齐全 |
| S1 产品宿主提取 | 从工具提取组合、UI 生命周期、poll/retention/退出；工具复用宿主 | 混合工程入口行为保持，三协议共享同一输出；不加外部新 API |
| S2 原子只读状态 | 原子捕获、owner registry、receiver/UI 投影、epoch/revision | 能区分连接/呈现/音频意图/有效参与；无拼接状态竞态 |
| S3 首版控制服务 | 两个精确命令、去重/回执、snapshot/事件屏障；UI 走同一服务 | 拒绝旧目标、合法音频政策保留；无第二套状态修改路径 |
| S4 正式 App 显式 Unified | 安装身份、profile 装配、ControlPlane bindings 与 Legacy 兼容适配 | 普通 App 可提供同一三协议运行时；Legacy 默认不变且可单独使用 |
| S5 P1 设置 | 按[第二批配置计划](UNIFIED_PRESENTATION_SETTINGS_PLAN.md)接入单字段 patch、live/延迟设置、持久化及独立同步流 | P1-A～P1-F 与 PS-01～PS-12；区分期望/应用/保存及部分失败，不自动重启 |
| S6 发布评审 | 真机与故障清单、安装/升级/回退及默认 profile 决策 | 新控制面通过不等于历史故障关闭或已完成长稳 |

S1/S2 可在 schema 工作期间推进内部接缝；S3 的外部 route 注册依赖 S0。
S5、S6 不是首版三项控制闭环验收的隐含阻塞项。
先完成 S1–S4 的最小垂直闭环，再接完整设置 UI。

S4 的 App 级 profile 必须显式装配整个组合；现有仅 HID 使用的
NEARCAST_HID_PRESENTATION_PROFILE 环境变量不能冒充三协议产品级切换。
Legacy 分支继续走既有装配，Unified 分支不再同时创建旧 hidSource_／airPlayHost_
输出所有者；ControlPlane 的安装 endpoint 身份保持独立。

## 6. 首版验收建议

本节是后续验证设计输入。新测试名为建议，**当前 CMake 尚未注册**；
不将下表写成已经执行或通过的测试。

| 用例/建议目标 | 缺口与判定方法 | 与已有覆盖的关系 |
| --- | --- | --- |
| T1 UnifiedControlReconnectTest | 订阅/快照边界分别注入加入、移除、重入；重连模型与一次独立 expected model 相等；缺口/重复/epoch 更换均校准 | 旧 WebSocket characterization 不覆盖多路 snapshot 屏障 |
| T2 UnifiedControlServiceTest | 排队 A 后同槽位换成新 generation，再执行旧命令；终态 rejected，任何新目标未变 | 既有 PresentationControlsTest 覆盖本地 fencing，不覆盖外部排队及去重 |
| T3 UnifiedControlIsolationTest | 两路以上混合替身协议 owner；Stop A 只有 A owner 收到精确 retention；B 仍有实际合成输出，pipeline/track/binding 身份符合已有不变量 | 不能只检查“向 A 发了调用”或 B 进程存活 |
| T4 UnifiedControlSnapshotTest | 在捕获边界注入 cutover；全部 slots/session 引用属于同一提交，无旧 binding＋新 session 拼接 | 当前两个 Snapshot 接口各自锁安全不能独立证明聚合一致 |
| T5 UnifiedControlServiceTest | 同键同值并发、同键异值、重复 enabled、响应丢失、超窗、满队列、注入单个 Detach 失败 | 有界去重/异步终态是新增控制机制；部分执行失败不能冒充无状态变化的 rejected |
| T6 UnifiedAppHostTest | 三协议组合、部分启动失败、重复 Start/Stop、窗口寿命、ControlPlane 端口占用 | 复用现有混合/启动测试，再覆盖 App 装配差异 |
| T7 旧 ControlPlane 两测试扩充 | Legacy 原结果保持、Unified 无歧义能力声明、无目标旧写接口拒绝、无新 ID 覆盖 | 保护既有路由与老客户端 |
| T8 同进程 local UI/WS 交错 | 按钮与 WS 同时开关/下屏，只有一个 owner 顺序和最终状态，无原生回调死锁 | 现有 UI 测试没有双入口竞态 |

可复用当前目标：ControlPlaneBrokerTest、ControlPlaneWebSocketCharacterizationTest、
PresentationControlsTest、PresentationAudioPolicyTest、PresentationControlsWebViewTest、
PresentationNativeViewportTest、MixedUnifiedReceiverIntegrationTest、
AirPlayUnifiedReceiverTest、WebCastNativeMediaTest、WebCastSignalingTest、
WebCastTransportTest。运行命令应使用对应构建中实际启用的目标；
条件构建未启用的测试需记录为未覆盖，不能算通过。

能力映射：UC-01 → S2/S3、T7；UC-02 → S2、T4；UC-03 → S3、T1；
UC-04 → S3、T2/T3；UC-05 → S3、T2/T5/T8；UC-06 → S3、T5；
UC-07 → S1/S4、T6。UC-08/UC-09/UC-11 → S5，配置验收见
[PS-01～PS-12](UNIFIED_PRESENTATION_SETTINGS_PLAN.md#11-分步实施计划与证据)；
UC-10 的窗口/名称/认证既有接口映射单独核对，不夹进这次六字段 patch；
UC-12/UC-13 不属于首版范围。

物理验收另表记录：HID/AirPlay/WebCast 两两组合及三协议顺序上/下屏、
重新加入、声音实际选择、DPI/最大化、码栏常驻、控制端断线重连。
合成图像/PCM 证据与人工实际画音观察分开；未执行项标未覆盖。
不得恢复当前已暂停的自动任务、录桌面或录音来完成这些步骤；
新的真机操作计划须遵守当时用户授权。

## 7. P1 配置与敏感信息

完整计划见[第二批呈现配置接口](UNIFIED_PRESENTATION_SETTINGS_PLAN.md)，
为 Proposed，尚未登记或实施；不要求 P0 任务同时完成 S5。

- 单个 cast.setPresentationSettings，每次一个字段，带 expectedSettingsRevision、
  commandId 与 persist；去重先于版本校验，不覆盖冲突或自动补发。
- layout/audio mode 复用 live setter；容量/profile/协议启用首版不热切换。
  configured、applied、activeStartup 与持久值分开；pendingRestart 比较启动意图，
  不因有效容量受限永久误标，也不触发重启。
- persist=true 仅保存该字段后再尝试 live apply；保存失败不修改当前配置和政策，
  保存成功/应用失败通过 settingsResult 逐项报告。persist=false 不隐式保存其他设置。
- settingsRevision 是运行实例内版本；settingsEventSequence 是独立事件流，
  不推进 P0 序号。合并快照同一 host 边界捕获，以 appliedControlRevision 校准政策。
- 每用户文件使用 settingsSchemaVersion/storeRevision/overrides，单写者和存储 worker
  执行原子替换；外部修改拒绝覆盖。损坏/未知版本保留原文件并报告，
  不在媒体锁内等 I/O，不自动监听文件改变 live 政策。
- configuredCapacity、validatedCapacity、effectiveCapacity、实际 appliedCapacity 分开显示；
  validated 未知时按 r1 缺省并报告 validationAvailable=false；已有 Compute 的未知验证结果为 0，不覆盖当前工程运行事实，
  不声称硬上限 16 已全部真机验证。
- 每机私有身份由现有 provisioning/ACL 机制管理；设置仅引用本机身份，不搬运密钥。
- 接收密码/投屏码的 native 展示沿用当前生命周期；
  JSON snapshot、日志和设置不返回明文或 hash，不原样存储 SDP/ICE/token。
- 完整设置 UI、远程鉴权、默认推广与自动恢复属于独立后续工作；
  本计划仅定义必要的 capability 和设置入口接入，不扩展这些产品流程。

## 8. 完成判据、风险和后续动作

设计交付可以完成：三份文档一致，既有能力/新能力明确，模块和事件/命令有边界。
首版实施前仍需：正式 wire/schema 项确认，以及依据上述不变量冻结验证与编码范围；
不因“有设计文档”宣称实现已授权封包或功能测试全绿。

持续保留：
- EmbeddedAxentSourceTest 的间歇 lease 归属失败；
- 码栏 native clip/fade 首次失败及后续 DPI 探测修正记录；
- 音频加速/畸变、WebCast 断线/STUN、上下屏恢复的独立故障证据；
- 没有人工判别的输入间隙，维持未知分类。

本轮文档检查不触发 C++ 构建、媒体测试、软件切换、功能部署或提交已有 DPI 修改。
后续实现的每个步骤运行受影响 Windows 测试、边界检查、diff --check 和
干净递归检出验证；发生上游契约变化时更新封包，不由实现者即兴扩大范围。

