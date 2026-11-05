# Typed Input 现状审计与统一平台适配层

日期：2026-11-05。状态：保留固定基线的实现差异审计；R2 协议已采纳，Runtime/Axent
已增加共享 codec/适配合同，RX/TX 生产代码尚未迁移。当前依赖见
[TI-1 实施记录](../implementation/TI1_TYPED_INPUT_IMPLEMENTATION.md)。

## 1. 范围与依据

产品依据是用户确认的 [Typed Input 路线图](../implementation/TYPED_INPUT_ROADMAP.md)：
输入事件自己说明类型，TX 输出策略独立；初版仅 Touch 采集与保持语义的
`native` 输出。本文设计模块、平台边界和执行流程，不采纳新的 wire schema。
协议修订要求见 [协议重写要求](../implementation/TYPED_INPUT_PROTOCOL_REVISION.md)，
实际工作顺序见 [迁移实施方案](../implementation/TYPED_INPUT_MIGRATION_PLAN.md)。
R2 wire 合同见 [整体设计稿](TYPED_INPUT_PROTOCOL_R2_REVIEW.md)：Touch 7×N 同采样、
Mouse 事件、控制面 context 与 WebCast 完整 Frame。本节差异表中的旧字段仅作审计。

证据分层如下，避免把旧实现当作新合同，或把未合入当作未实现：

| 来源 | 本文用途 |
|---|---|
| 用户确认与路线图 | 初版行为和后续范围依据 |
| 下表固定提交的源码 | 已实现能力及缺口证据 |
| 当前 AXTP registry / generated snapshot | 现有 wire 事实；不是新模型的合同 |
| macOS 分支 verification JSON | 分支保存的历史测试/操作者反馈；不是本次复测 |
| 本文模块名、接口、候选字段族 | 待实施设计；不得据此手写生成 ID 或冒用旧格式 |

NearCast 的依赖遵循 [产品层边界](LAYER_BOUNDARIES.md)。产品 gate、目标选择、
采集和诊断属于 NearCast；Axent 提供合同、会话与适配；cpp-runtime 负责正式
AXTP wire 事实及机制。TX 桌面应用的本机注入策略留在 TX 产品层。

## 2. 审计基线

| 仓库/分支 | 固定提交 |
|---|---|
| RX `codex/touchback-rx-joint-debug` | `d7e3721cbeb1f4701b18505c412225d44afb0477` |
| RX Axent | `d34bab2bab6754b521879a7adb239b1ec84d2b38` |
| RX cpp-runtime | `1bfcfa80346d70a4bda648b7bf184ea071889133` |
| AXTP 规范源 | `e986dcfd80ddd3361b922541ba01357d2c457735` |
| TX Windows 集成 `codex/touchback-input-diagnostics` | `a8ba5173291d8388d5a9f384d022cc2fc7bbe78f` |
| TX `codex/macos-input-control` | `5eea9523c8073e3b5b4c7c0a08cb9b5fd7ddc5f7` |

RX 使用的协议 snapshot 为 `0.18.0-dev.041e48592d85`。TX 文件路径在下文均
相对于 TX 仓库，结论只覆盖上述提交；macOS 分支必须与 Windows 集成分开审计。
两条 TX 分支的合并预检发现 6 个冲突文件，尚未合并；具体集成安排见迁移方案。

## 3. 当前实现与初版的差异

| 位置及固定审计证据 | 审计基线行为 | 初版所需改动 |
|---|---|---|
| AXTP `contract/registry/domains/input/domain.yaml`；`workspace/protocol/input/input.stream.md` | `touch-batch-v1`；open 含 preferredMode/supportedModes/modeRequirement，结果 acceptedMode；整个 epoch 按一种模式解释 | 新格式显式 typed batch；协商允许输入类型集合；去掉固定模式解释 |
| RX [TouchbackCodec](../../src/webcast/TouchbackCodec.h) | 裸 STREAM header 16B、旧业务 header 28B、record 16B；没有完整 Standard Frame；kind 是 Batch/Reset/Close 等帧种类 | 补完整 Frame/CRC16，再替换为类型+记录；不能以为外层已存在，也不能把 kind 偷当输入类型 |
| RX [UnifiedCastHost](../../src/casting/UnifiedCastHost.cpp) | touchbackModes / SetTouchbackMode；切换时 reset-close-open；advertise Touch/Mouse；SendTouch 发接触，buttons/modifiers/wheel 为零 | 删除类型模式配置，统一 gate；真实声明 Touch；显式 typed Touch，不再让对端猜零按钮记录 |
| RX [PresentationControlsHost](../../src/ui/PresentationControlsHost.cpp)、[PresentationControls](../../src/ui/PresentationControls.cpp) | 采集 PT_TOUCH/PT_PEN；鼠标用于本地导航；过滤 touch-promoted Mouse；触点绑定初始目标并有取消和队列界限 | 保留捕获/去重/取消基础；初版只把 PT_TOUCH 发送为 Touch，Pen 留在本地，待独立策略明确后扩展 |
| RX [WebCastUnifiedHost](../../src/webcast/WebCastUnifiedHost.cpp)、[Router](../../src/webcast/WebCastTouchbackRouter.h) | BIND/open/close/epoch 已有；open 请求旧模式；错误分支移除 pending 后有停留 Opening/Closing 风险，未形成统一超时恢复 | 按新能力打开；加入失败/超时/晚结果的归一处理；状态不能仅凭 UI 开关宣布 Active |
| RX [TouchbackControl](../../src/control/TouchbackControl.cpp)、[调试台](../../control-plane-ws-debugger/src/control-console.ts) | requestedMode/negotiatedMode、setMode、偏好/必须选项与 UI | 去掉输入模式操作；保留 enabled、实际状态、accepted types、原因及几何/质量偏好 |
| TX `platform-input.mjs`、`windows-input.mjs`、`macos-input.mjs` | 已有平台 factory 和不同 sink；Windows 也已有真实 Touch 和 Mouse 路径，状态仍围绕全局 mode | 复用平台实现；提取共同 InputEngine 和 provider 合同，禁止再由全局 mode 解释线上记录 |
| TX `webcast/touchback-sender.mjs`、`launcher-compatible-sender.mjs`、`touchback/session.mjs` | 控制/绑定、队列、解码、模式激活与逻辑触点状态分散；acceptedMode 驱动 setMode；帧队列未形成统一预算 | transport 交付受认证的上下文；统一引擎负责验证、排队、状态、输出与清理 |
| TX `tauri-native-bridge.mjs`、`windows_mouse.rs`、`dist/app.mjs` | Touch viewport 来自 screen.width/height；Mouse 用主屏绝对坐标；不等价于已绑定的真实采集显示器/区域 | native 返回有单位的目标几何；统一映射契约；不能默认 CSS 屏幕尺寸等于物理像素 |
| TX Windows native | Touch 初始化/注入、Mouse SendInput、reset 及部分失败处理已存在；平台静态布尔与实际 probe 仍有距离 | 如实探测类型与限额；共用结构化结果和所有权清理；不重写已有正确原生机制 |
| TX macOS 新分支 | 本地 mouse/touch-scroll 选择、切换释放、忽略旧 contact 尾部；接触转点击/拖拽或连续滚动 | 保留已有成果；把转换从默认 native 路径分离，未来以明确转换策略接入；不伪装成原生 Touch |

旧 RX 方案让 RX 负责 Touch 手势转 Mouse，而当前 RX 实际发送的是接触。
macOS 新分支为修复实测在 TX 将 buttons=0 的接触解释为主键，这解释了为何旧链路
可以工作，也暴露了合同缺口。新格式必须靠输入类型消除歧义，不能将该兼容补丁
推广为默认解析规则。旧固定模式 Mouse review `da80bd7` 已被新方向替代。

## 4. 平台能力与证据边界

| 平台/分支 | 已有本机输出 | 输出策略/限制 | 证据与初版资格 |
|---|---|---|---|
| Windows 集成 a8ba517 | InitializeTouchInjection/InjectTouchInput；SendInput Mouse | Touch provider 上限 10；已有 mode 切换清理；目标映射仍需补齐 | 有实现及模型/原生测试基础；新的 typed Touch 真机验收尚未完成 |
| macOS 集成 a8ba517 | CoreGraphics Mouse | 单接触 Mouse sink | 仅说明该集成提交，不代表最新 macOS 分支 |
| macOS 分支 5eea952 | CGEventCreateMouseEvent；CGEventCreateScrollWheelEvent2 | mouse：点击/选字/拖拽；touch-scroll：轻点点击、单指连续像素滚动；主屏、单接触、Accessibility 授权 | 分支记录两种策略操作者验证；没有原生多点 Touch 注入，native Touch-only 初版应报不支持 |

macOS 的 `src/touchback/macos-input.mjs` 仍声明 supportedModes=['mouse']；
`interactionMode` 才是本地 mouse/touch-scroll。Rust `macos_input.rs` 使用
CGMainDisplayID/CGDisplayBounds 的桌面 points，并发送 Mouse/Scroll 事件。
这已是可配置的本机交互策略，值得复用，但与 typed Touch 的保持语义输出不同。

该分支 `docs/verification/2026-11-05-macos-touchback.json` 记录 injectionCount=931、
operatorConfirmedMouseResponse=true、两种模式实测，且明确 close/reopen during
held gesture 尚未验收。记录同时标有 buildIncludesUncommittedFix=true，并提供
模块/可执行文件 hash，不能仅凭分支 SHA 推定当时二进制完全一致。本文未在
macOS 上重新执行这些测试。Windows 的历史协议联通也不能替代接收应用实际
收到 Touch 事件的证据。

因此初版能力表可以不对称：Windows 可在准备就绪时接受 Touch；macOS 新引擎
与拒绝/清理流程同步实现，native Touch 未就绪时不接受 Touch。macOS 现有交互
成果在后续独立验收的显式转换策略中复用，不能在新 native 模式暗中回退。
初版不交付旧协议双栈；当前协议文档与生成合同按迁移方案 TI-1 清退旧模型。

## 5. 模块与依赖

```mermaid
flowchart LR
  RC[RX 原生 Touch 采集] --> RN[RX 目标/坐标规范化与 gate]
  RN --> EC[Axent/正式输入 codec]
  EC --> TR[AXTP WebRTC 或其它 provider]
  TR --> DC[TX 格式解码与边界校验]
  DC --> IE[TX InputEngine: fence/状态/有界队列]
  IE --> OP[OutputPolicy: 初版 Native]
  OP --> GM[GeometryMapper]
  GM --> PA[PlatformInputAdapter]
  PA --> WI[Windows Touch/Mouse]
  PA --> MI[macOS Mouse/Scroll]
```

| 模块 | 职责与禁止跨越的边界 |
|---|---|
| RX CaptureNormalizer | 输入来源分类、触点 ID 生命周期、touch-promoted Mouse 去重、目标锁定、归一坐标；不按 TX 策略提前转 Mouse |
| RX InputGate/StreamOwner | 产品启用、授权、控制面来源绑定/open/close、几何与 target fence；不直接依赖 runtime 头文件 |
| Protocol codec | 消费正式格式版本、大小/CRC/记录类型；不探测 OS、不执行注入；两种语言使用相同 vectors |
| TX ControlAdapter | 认证会话、控制消息与 InputEngine 的 open/close；transport callback 不直接调用系统输入 |
| TX InputEngine | 格式后的语义验证、序号与本地 generation、独立类型状态、单执行队列、native ownership、取消与失败恢复 |
| OutputPolicy | typed input 到 typed native action；初版仅 Native；以后转换器在此实现手势，不能嵌入 codec/平台 sink |
| GeometryMapper | 归一坐标到有单位的本机区域；统一舍入/边界/版本规则；平台提供几何描述及 API 单位约束 |
| PlatformInputAdapter | probe、native initialize/apply/release、结构化结果；不接受网络 bytes，不猜输入类型、不重做协议协商 |
| Diagnostics/UI | 展示实际 readiness、类型、策略、错误；不自行改变 engine 的 active 状态 |

平台 factory 已存在，应逐步演进而非另建一条并行生产通路。公共引擎可先沿用
TX JavaScript，原生 ABI/权限/Win32/CoreGraphics 留在 Rust。RX 的可复用协议
机制优先走 Axent，不把 TX 产品策略放入 Axent Core。

## 6. 共用接口草图

以下为进程内接口，不是 wire schema 或已冻结的类名：

```text
InputEngine.open(authenticatedBinding, acceptedContract, outputPolicy, geometry)
InputEngine.accept(decodedInputSampleOrMouseEvent)
InputEngine.close(reason) / invalidateBinding(reason)
InputEngine.changePolicy(nextPolicy)                 // 后续策略使用
InputEngine.snapshot()

PlatformInputAdapter.probe() -> CapabilitySnapshot
PlatformInputAdapter.prepare(owner, geometry) -> Ready | Failure
PlatformInputAdapter.apply(nativeActions, executionContext) -> ApplyResult
PlatformInputAdapter.releaseOwned(owner, reason) -> CleanupResult
PlatformInputAdapter.dispose() / snapshot()
```

CapabilitySnapshot 分别描述可注入类型、每类型限额、授权状态、几何就绪及平台
限制；不能用 touchback=true 或 UI 下拉选项代替真实 probe。解码类型、原生类型、
转换器支持关系和当前物理设备清单分开记录。初版 acceptedInputTypes 必须落在
RX 实现采集、TX 可解码、native 可注入及本次授权/几何准备的交集内。

执行上下文至少带 owner、认证 session/streamId、engine generation、不可变几何。
网络包只传 inputType 与记录；采样 cursor 在 STREAM，RX 设备 ID/布局保持本地。
nativeActions 是已校验、有明确类型和单位的动作。ApplyResult 区分完整提交、
可证明的部分提交、拒绝和状态未知，携带应用前缀/原生错误与可恢复性。
CleanupResult 区分已清理和无法确认清理；禁止把 false/null/字符串随意当成功。

Windows SendInput 的成功前缀可用于更新实际所有权账本；Touch API 的一组提交
依照其结果更新。macOS CGEventPost 没有应用接收 ACK，只能报告已提交 API，
不能宣称目标应用已处理。按 API 成功提交维护的账本与应用实测证据必须分开。

Rust 仍须做 ABI 参数、范围与 owner 校验。它不重复实现网络序号/格式解析。
原生层现有全局状态不能被 JS 的多个 engine 实例当成隔离：初版每个系统输入域
只允许一个活动 controller owner；第二个请求明确拒绝，未来多 owner 再单独设计。

## 7. 状态、并发与失败恢复

共同执行模型：transport 可并发接收，逻辑及 native 修改通过一个有界串行执行域。
控制取消必须先同步提升 generation、停止入队，再等待已在飞的 native 调用与
release；迟到回调只能更新其旧 generation 的结果，不能重新激活新 owner。
异步 prepare/open 结果也必须核对 generation 和 binding；迟到成功要释放其资源。

| 状态 | 进入/退出条件 |
|---|---|
| Bound/Disabled | 控制面来源绑定有效但无反控；未完成 open 的采样不注入 |
| Opening | 双方授权、格式/类型/限额及几何检查，native prepare；设置有界超时 |
| Active | open 成功对应当前 binding，允许类型非空，native 和几何仍就绪 |
| Draining/Closing | 禁止新输入，隔离旧队列，释放本 owner，再确认关闭 |
| Closed | 清理已确认，可按明确的新 open 创建新 streamId；同 session 不复用 |
| Faulted | 拒绝该 stream 后续输入，尝试释放；不会影响视频 |
| CleanupBlocked | 清理失败或所有权不明，不允许新 owner/新 open 绕过；需清理成功或明确恢复 |

逻辑接触与本机已提交状态分开：先在候选状态验证批次，生成 native action，
再依据执行结果更新 native ledger。不能先把整个 batch 标成已注入，之后才发现
部分 native 调用失败。所有权键按认证 session/streamId、本地 generation 和
输入类型隔离；Touch 另带逻辑 contactId，Mouse 本版一只逻辑鼠标。RX 物理 deviceId
不进入 wire；TX native ID 池是另一个映射，不能直接使用 wire contactId。
Touch 按整次 7×N 采样校验和提交，不逐指异步推进；native 完整帧容量决定协商上限。

正常输入类型交错不触发 reset，Touch 与 Mouse 状态独立。未来全局修饰键也是
明确的共享所有权问题，不能让 Mouse UP 释放 Touch 或物理键盘按键。初版只
RX 采集只交付 Touch；Mouse 规则见已采纳的 R2，不能按旧实验位值实现兼容。

必须覆盖的流程：

1. **启用：** 绑定/双方授权有效 → native/几何 probe → open 协商新合同 →
   确认当前 context/generation → RX 允许新 Touch Down → TX 校验、映射、提交。UI 分开显示
   requestedEnabled、pending、effectiveEnabled 及失败原因。
2. **关闭/断线/目标失效：** fence generation → 停止采集与发送 → 隔离队列 →
   本地可靠释放已拥有状态 → close/记录结果。断线不能依赖收到远端 Reset 才释放。
3. **未知类型、损坏、序号缺口或溢出：** 在任何相关注入前拒绝；对活动流 fence
   并释放。不能跳过不认识的状态事件后继续同一触点生命周期。
4. **native 部分失败/权限撤销：** 记下可确认前缀 → fault → releaseOwned；
   清理不明则 blocked。不能自动重新发送 Down 或重放已经执行的前缀。
5. **几何变更：** 停止旧 revision → release → 新几何绑定/新 streamId；晚到的旧
   batch 被拒绝。视频可继续重配置，输入须等新映射准备好。
6. **后续输出策略切换：** fence 旧队列 → release 旧策略状态 → 增加本地策略
   generation → prepare 新策略 → 仅新生命周期进入；不能 Down 用 Touch、Up 用 Mouse。

open/close/prepare 都需明确超时、晚结果和重试规则。重试限于控制/清理操作并遵守
幂等身份；不自动重放输入。具体超时值由实施时量测并记录，不借用视频重试策略。

## 8. 坐标与采集目标绑定

共同几何描述至少包括 capture target identity、区域 origin/extent、坐标单位、
方向/裁剪变换、geometry revision，以及原生桌面区域的映射是否已证明。
RX 先去除画面 letterbox 并按目标内容归一化，TX 再映射到同一个采集区域。
无效、零尺寸、NaN、越界和旧 revision 在提交前拒绝；不可静默钳制攻击性坐标。

离散像素的角点可使用 `origin + round(u * (extent - 1))`，其中 u 是合同定义的
归一值；CoreGraphics points 与 Windows physical pixels 是不同单位。Windows
Mouse 的绝对 16-bit 映射属于 native API 编码步骤，不能与网络归一坐标混淆。
每一步只转换一次，舍入/端点规则纳入几何 fixtures，禁止多个 bridge 各自缩放。

初版以可证明对应的主显示器全屏采集为验收边界。不能仅凭 screen.width/height
判断；若无法将捕获 track 可靠对应到本机显示器，应禁用反控并给出原因。
窗口、区域、副屏、跨 DPI/旋转等未验证映射不提前宣称支持；后续扩展同一描述。
macOS 新分支的 CGDisplayBounds points 和滚动余数累积实现应复用，不能照搬
Windows 的物理像素计算。显示拓扑改变必须使现有几何绑定失效。

## 9. 有界资源、可观测性与优化边界

队列同时限制 frames、records、bytes 和 oldest age；控制等待也需上限。
上限取双方协商及本地安全预算的较小值，实施前给出可运行配置与压力结果。
当前 RX 有采集队列保护，仍需补齐 TX 的统一预算及控制清理优先通路。
不得让 release 被排在无界输入队列后，也不能不计内存先解码巨型 payload。

初版不跨 Down/Up/Cancel 合并事件，不引入推测手势或自动重发。性能数据至少
记录解码、排队、native 提交时延、队列峰值、溢出与清理耗时；目标值在同一
设备/负载基线下确认，不能把合成测试耗时宣称为真机端到端触控延迟。

诊断应包含 contract fingerprint、streamId/本地 generation、输入类型、输出策略、允许类型、
native readiness、geometry revision、队列长度、失败阶段和 cleanup 状态。
不得输出认证密钥或 binding secret；状态统计区分 received/validated/submitted/
failed，injectionCount 本身不能证明应用收到了 Touch。

该设计的回归边界是媒体隔离和已验证的旧 native 实现。协议迁移应成套升级，
不支持新格式时保持视频并禁用反控；不能靠退回旧猜测模型掩盖失败。
