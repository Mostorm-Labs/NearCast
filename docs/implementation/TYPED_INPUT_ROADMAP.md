# Typed Input 反控路线图

更新时间：2026-11-06（Asia/Shanghai）。

状态：R2 已在 AXTP 采纳并生成；TI-1 协议/依赖实现及干净递归构建验收完成。
TI-2 RX 采集/统一开关/标准会话与 TI-3 TX 共用引擎接入已实现；
[双端实施记录](TI2_TI3_TYPED_INPUT_IMPLEMENTATION.md) 记录实际边界与验证。
[最终本地交接](../verification/TYPED_INPUT_TI23_LOCAL_20261106.md) 固定双端版本、复测证据和运行步骤。
TI-4 真机 Touch 和 macOS 构建/本机验收尚未完成，不能由协议互通替代。
精确提交、已验证结果与剩余范围见 [TI-1 实施记录](TI1_TYPED_INPUT_IMPLEMENTATION.md)。

## 已确认的方向

输入事件类型与系统输出策略分离。RX 忠实采集并规范化事件，事件批次明确声明
类型；TX 统一执行解码、校验、坐标映射及本机注入。一个输入 stream 可在双方
允许的类型集合内交错承载不同类型的批次，不因为输入设备变化重开整个 stream。
每包保持一种类型：Touch 是一次采样的 7×N 触点记录，Mouse 是一个鼠标事件；
Touch 与 Mouse 的状态独立维护。当前合同见 [R2 整体设计稿](../architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md)。

TX 的默认输出策略为 `native`（界面可称“按输入类型/自适应”）：保持输入语义，
Touch 走 Touch 注入，Mouse 走 Mouse 注入；不做隐式类型猜测或静默转换。
后续的 `force-touch` / `force-mouse` 是明确、有损、需独立验收的指针转换策略。
键盘、文本及其它输入类型各自扩展，不要求都能转成指针。

## 初版交付范围

- RX 只实现真实 Touch 采集；已有 Pen 被当作 Touch 的路径在初版排除，Pen
  留在本地，后续按明确类型/策略扩展。未知或未声明类型不得发送。
- 协议本轮同时设计 Touch/Mouse，data 只带类型与记录；初版 RX 实际采集/请求
  的类型集合只有 `touch`。Touch 每条 7B，同一次采样的 N 条同包。
- RX 取消 Touch/Mouse 选择、preferred/required 及模式切换操作，保留按 target
  的统一反控启用/关闭；目标授权、几何绑定、排序、取消和关闭责任继续保留。
  全流释放走控制/本机生命周期，不新增 input 二进制 Reset 包。
- TX 提供统一适配入口，初版只有保持语义的 `native` 输出策略可用。
- 平台如无真正的 Touch 注入能力，初版必须明确返回不支持；不能把 macOS
  现有 Mouse 路径当作 Touch 注入，也不能偷偷启用 Touch->Mouse 转换。
- 屏幕分享、视频/音频、配对、停止分享和离开接收端保持既有行为。

## 后续里程碑

| 阶段 | 工作 | 完成依据 |
|---|---|---|
| TI-0 现状与设计 | 固定现有协议/RX/TX 基线，列差异，明确模块、生命周期和迁移路径。 | 有代码证据的差异表、平台能力表、接口与失败/恢复设计。 |
| TI-1 AXTP 新合同与旧协议清退 | 重写 input.stream、cast.touchback 和 flow，修订 input/cast registry，生成 Touch 7×N / Mouse 类型集合合同，补齐 WebCast 完整 Frame，清除旧正文/示例。 | A1～A9 完成，无旧有效声明；正式 vectors/conformance、生成 drift 和 Runtime/Axent 精确绑定通过。 |
| TI-2 RX Touch-only | Touch 采集规范化、类型批次、统一 gate、能力如实声明；退役旧模式入口。 | RX 单元/原生输入/控制面测试，旧模式不能改变新流解释。 |
| TI-3 TX 统一适配 | 共用解码/验证/状态/队列/坐标映射接口，Windows/macOS provider 只实现系统差异。 | 相同输入与失败矩阵在两端运行；无能力平台如实拒绝，清理失败阻止后续注入。 |
| TI-4 初版真机验收 | Windows Touch 输入到真正的本机 Touch 注入；关闭/重开/断开/几何变更无残留。 | 两端状态、原生结果及可见 Touch 应用事件三类证据，视频持续。 |
| TI-5 动态多类型 | RX 增加真实 Mouse 采集，按已允许类型交错发送，保留 Touch/Mouse 独立状态和去重。 | Touch 未抬起时 Mouse 到达不串状态；设备移除、混合类型和重放检查通过。 |
| TI-6 显式转换 | 定义 force-touch / force-mouse 支持矩阵、损失、手势规则和策略切换屏障。 | 每种转换单独验收；不支持动作可观测，不伪造“全部无损转换”。 |

TI-2 与 TI-3 必须消费 TI-1 的同一精确合同。TI-0 的接口设计可以先完成，
但候选字段名、类型编号和布局不能自行变成生产 wire 常量。

## 历史方案与当前基线

以下是迁移前的历史固定输入；新生产路径已清退旧协议，不能以这些历史
提交替代上方 TI-2/TI-3 的构建与实测版本：

- RX NearCast：`d7e3721cbeb1f4701b18505c412225d44afb0477`。
- Axent：`d34bab2bab6754b521879a7adb239b1ec84d2b38`。
- AXTP Runtime：`1bfcfa80346d70a4bda648b7bf184ea071889133`，生成协议
  `0.18.0-dev.041e48592d85`。
- TX Windows 集成基线：`a8ba5173291d8388d5a9f384d022cc2fc7bbe78f`，含 Windows
  native Touch、Mouse/reset 基础；并未完成新 typed-input 协议。
- TX macOS 分支：`codex/macos-input-control`，审计到
  `5eea9523c8073e3b5b4c7c0a08cb9b5fd7ddc5f7`。已实现本地 `mouse` 与
  `touch-scroll` 交互策略，并记录两种策略的真机反馈；后者把接触转换为点击或
  CoreGraphics 连续滚动，不等同于原生多点 Touch 注入。该成果应作为后续显式
  转换策略复用，不能因为未进入 Windows 集成基线而判作未实现。
- AXTP 单模式 Mouse review 分支候选 `da80bd7e5089b4bfb55728573825209cb54920fb`
  未获用户采纳；该方向不再进入生产，字段候选不得作为新合同/golden。

新方案替代旧文档中的 stream 模式选择、按类型 reset-close-open、RX 必须先将
Touch 识别为 Mouse 的默认路径，以及 TX 基于一个全局 mode 解释所有 records。
既有 target fence、授权、CRC、序号、按所有权 release、断开清理和媒体隔离仍需保留。

## 协议事实源与阶段边界

本路线图和后续架构设计记录产品要求与候选模块，不直接修改 AXTP 数字 ID、
registry、生成头文件或 payload bytes。正式修改由 AXTP 主规范的协议 owner
完成 review/adopt/amend -> source -> generator -> conformance -> exact binding，
Runtime/Axent/RX/TX 再统一升级。没有正式采纳的 typed batch 不得冒用旧
`touch-batch-v1` 的未声明 flags/kind 来实现自动模式。

AXTP 修改是 TI-1 必需交付，具体文件、A1～A9 任务及清退扫描见迁移方案。
旧单模式正文不能仅加横幅后继续留在活动协议资料中；旧版本从 Git 历史追溯。
初版不交付旧协议双栈。现状审计提及旧字段不等于将其保留为新合同。

## 文档产物

- [R2 整体设计稿](../architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md)：完整 Frame、精简 data、
  多指采样、Mouse、控制/异常流程与 R2 采纳裁决；同步于 AXTP 当前开发合同。

- [现状差异与统一平台适配层](../architecture/TYPED_INPUT_AND_PLATFORM_ADAPTER.md)：
  分支证据、模块接口、生命周期、坐标、能力与失败处理。
- [协议重写记录](TYPED_INPUT_PROTOCOL_REVISION.md)：已采纳合同的关键规则、
  清退范围及后续生产接入边界；wire 数值以 AXTP 正式源为准。
- [迁移实施方案](TYPED_INPUT_MIGRATION_PLAN.md)：跨仓库顺序、具体改动位置和验收矩阵。

本路线图作为产品范围依据。TI-1 的协议与依赖产物见实施记录；TI-2～TI-4 仍需
生产代码迁移与实际设备证据，不能由本轮协议/模型验证代替。
