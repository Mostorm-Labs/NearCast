# RX 原生输入与手势操控模式：分析与实现

状态：已实现 RX 产品模式、手势转换、输入仲裁、WebCast/HID 协商和 UI/控制面选择。Windows/macOS 真实应用效果仍需真机验证。

## 决策

两种产品模式命名为“原生输入（Native Input）”和“手势操控（Gesture Control）”。
已增加 RX 产品层的显式“手势操控”模式，保留“原生输入”模式。前者把触摸手势
转换为标准 Mouse，真实鼠标也经过同一个逻辑鼠标仲裁器；对端只需支持协商后的
Mouse 注入。它适合只有鼠标注入能力的 Windows/macOS 消费端。macOS 原生 Touch
能力仍由对端如实声明，不能由 RX 推断或伪造。

冻结 R2 原文禁止隐式类型回退，并把 force-touch/force-mouse 留作后续有损策略。
这里是用户明确选用的 RX 产品转换策略，消费触摸后发出真正的 Mouse 记录；不修改
线上 decoder、不把 Touch bytes 贴成 Mouse，也不在 AXTP/Axent Core 中识别手势。
此文记录显式产品策略；基础 Mouse 映射沿用现有 R2 wire，不修改冻结协议。

## 数据流与状态

```text
真实 Touch -> 手势识别/转换 ----+
                             +-> 单逻辑鼠标仲裁/状态账本 -> 有界队列 -> Axent -> AXTP
真实 Mouse -> 原生鼠标采样 ----+
原生输入模式的 Touch -------------------------------> Touch 发送
```

转换器放在 NearCast 的坐标/target gate 之后、序号分配/编码之前。保留原始采样时间、
DPI 与接触位置供识别，输出归一坐标/标准 Mouse 事件。UI 和控制面共享同一模式状态；
区分本地采集类型 `[touch,mouse]` 与本次 wire 输出集合：原生模式按交集发送，
手势操控模式请求/发送 `[mouse]`。不对 Mouse-only 对端发送原始 Touch。

切换模式时先取消并确认旧 owner 清理，再建立新 stream/accepted constraints；保留
用户“反控已开启”的意图，实际能力不满足时显示具体原因。关闭、后台、失焦、换源、
几何失效均取消手势并释放本模式持有的按钮/滚动/合成修饰键。清理失败阻止新 owner。

## 手势映射

| 手势 | Mouse 输出 | 判定/限制 |
| --- | --- | --- |
| 单指轻点 | 原位置 Buttons Left down，然后 Left up | 抬手、时长和位移均合格后确认；Down 时不立即合成左键 |
| 双指轻点 | 两指中心位置 Right down/up | 可选“双指轻点 / 长按 / 两者都可”，默认两者；不能先发单指左键 |
| 单指静止至右键阈值 | 原位置 Right down/up，仅一次 | 默认 2000 ms，可调 600–2000 ms；触发后锁定直到抬手，不补左键 |
| 单指移动超过阈值 | Wheel | 尚未长按进入拖拽时锁定滚动；默认反转原有转换方向，横纵轴均生效，可配置 |
| 单指静止长按后移动 | 原位置 Left down，随后 Move（Left 保持），抬手 Left up | 长按超过初始约 500 ms 阈值；一旦进入拖拽，不再切为滚动/右键 |
| 双指捏合 | 暂无默认通用映射 | 现有 Mouse 没有应用无关 Zoom 类型；见下一节 |

500 ms 静止仅进入可拖拽状态（绿色），不发送 Left down；随后移动超过 10 DIP 才提交拖拽。继续静止至 2000 ms 默认右键阈值则发送 Right down/up；双指轻点也可立即触发右键。
时间/距离阈值使用 DPI 无关单位，右键时长与方式由逐路产品设置提供，仍需真机调整；两指加入的短暂时间窗避免误发单击。
手势一旦提交动作即锁定语义；第二指中途加入时不能重解释已发出的拖拽或滚动。
不合格轻点/额外手指/取消不补发点击。第一版不加惯性，避免跨应用失控滚动。

优先在双方支持时输出 `regionQ16_16` 连续滚动，保留 Began/Changed/Ended/Cancelled、
固定 anchor 和小数余量。当前 RX 只声明 `detent120`，首阶段可按明确的本地灵敏度
输出离散 Wheel 并保留余量；这是有损映射，不能声称像素级/连续滚动。禁止把像素值
直接当 detent 或跳过协商。当前默认 `reverse`：向右/下手指位移输出正 wheelX/wheelY；
显式 `follow-finger` 保留旧映射，输出负位移。此选择是 RX 产品配置，不改 AXTP Wheel 定义。

## 捏合与缩放

现有 Mouse 支持 Move/Buttons/Wheel/Cancel/Modifiers，没有 Zoom 或普通键盘记录。
Windows 部分应用可用 Ctrl+Wheel；这只能作为明确应用配置，不能定义成所有软件的
通用缩放。macOS 的 Ctrl+Wheel 可能触发系统辅助功能缩放，Cmd +/- 则属于普通
键盘输入，当前 Mouse 记录无法表达。不能假定两个系统映射相同。

建议第一阶段默认关闭捏合缩放；只在显式应用配置、双方协商 modifierMask 非零且
终点可靠管理合成修饰键释放后，启用已验证的 Ctrl+Wheel 配置。当前 RX 的
modifierMask=0，因此本版本不能发送这种组合。若要 Cmd +/- 或真正语义化 Zoom，
需独立定义键盘/Zoom 能力与协议，不把它伪装成 Mouse。来源切换清除缩放余量。

## 真实鼠标与触摸共存

可以共存为两种本地输入来源，但 R2 只有一只逻辑绝对鼠标，不能承诺两个独立光标。
不能只把两路消息按时间拼接：一次触摸拖拽的 Left=1 会与真实鼠标完整 buttons 位图
冲突，可能误松键或拉动光标；某一路 Cancel 也不能清掉另一来源的按压。

建议第一阶段采用手势期间的独占所有权：

- 空闲时两路可轮换，hover 不长期占有 owner；第一个实际按压/触摸候选取得归属。
- 触摸手势从候选到最终释放期间，真实鼠标移动/按钮/滚轮不插入远端；反向亦然。
  被阻挡的输入不积压，也不在结束后回放。
- 被阻挡来源已经按住的按钮，必须先在本地松开，再接受下一次新按下；恢复不能
  补造远端 Down。候选触摸的取消未产生 Mouse 时，不发送会取消别人的 Mouse Cancel。
- 只有统一仲裁器构造完整 buttons/modifiers 位图；归属有效、输出序号/时间递增。
- 阻挡来源的离开/失效不释放当前 owner；owner 失效立即按账本释放，失败则 blocked。
- 过滤 Windows 触摸/笔提升的 Mouse 副本，避免一根手指出现重复点击。

这允许用户交替使用鼠标和触屏。真正同时操作只有一个光标的桌面缺少稳定语义；
第一版不建议按键 OR 合并或强行混用拖拽。发送端本机真实键鼠仍可能影响系统指针，
那属于终点的本机输入协调，RX 无法单独提供全局独占保证。

## 分阶段验证

1. 当前版本先验真实 Touch 与真实 Mouse 的 Windows/macOS 结果；消费端能力和权限
   不同，协议 accepted、native submitted 与应用效果分别记录。AirPlay 不启用反控。
2. 单独实现 RX 转换器、仲裁器和控制面模式；先交付点击/右键/滚动/长按拖拽。
3. 覆盖轻点被滚动抑制、双指右键无额外左键、阈值边界、额外手指、真实鼠标交叉、
   后台/close/换源释放、有界队列和恢复不回放，再做两系统真机应用验证。
4. 捏合缩放作为明确应用配置的后续功能，不能靠通用 Mouse 能力宣称支持。

参考：`third_party/axent/third_party/axtp/specs/48-input-stream.md` 与生成展示文档
`third_party/axent/third_party/axtp/workspace/protocol/input/input.stream.md`（能力、Mouse、
Modifiers、排序与所有权章节）；Axent `include/axent/input/input_stream.hpp`。

## 已实现的控制接口与生命周期

接收端“反控 / Remote control”逐路卡片的 Input mode 显示“原生输入 / 手势操控”，
下方解释 Native Input / Gesture Control 的区别。内部值仍为 `native` / `touch-to-mouse`，保持兼容。
控制台显示同一选择，按真实模式查询结果刷新。模式按精确 target 保存于本次运行；
退出该 target 后清除，不持久化。模式选择与反控启停独立，关闭期间选择不会自动开启。

冻结 R2 `CastTouchbackState` 与 capability 不新增字段，退休的 `cast.setTouchbackMode`
不恢复。通过 Axent 现有 private route 注册 NearCast 产品扩展，并在 capabilities.methods
广告：

- `nearcast.getInputMode`（0x7F30）：`{target}`。
- `nearcast.setInputMode`（0x7F31）：`{target,commandId,inputMode?,gestureSettings?}`，至少选择一项；inputMode 仅接受
  `native` 或 `touch-to-mouse`，gestureSettings 见下文。
- 响应 `{target,inputMode,gestureSettings,switching,state}`；state 沿用 R2 状态投影。
- 精确 target 校验、有界命令去重、冲突拒绝；模式变化通过现有 touchback revision 通知
  重新查询，模式查询失败显示不可用，不推断为 native。

开启期间切换先停止本地采样并丢弃本 target 的旧队列，再确认旧 stream 释放，重新
协商。其他 target 排序保留；视频不会因模式切换重启。清理失败阻止新上下文；能力
不足显示 INPUT_MODE_UNSUPPORTED，保留用户 intent，用户可改回 Native 恢复。
转换要求实际接受 Mouse、左右键、detent120 以及至少 22 bytes 的 Mouse payload；
NA20 默认兼容能力目前仅 Touch，必须由设备上报 Mouse 才能启用转换，RX 不伪造能力。

当前参数：10 DIP 位移、单击 300 ms、双指加入 150 ms/释放 450 ms、长按 500 ms。
滑动每 DIP 转换 `3 × scrollSpeed` 个 detent120 单位，`scrollSpeed` 默认 2（原速度的两倍），
可调 0.5–4，保留小数余量、识别阈值前累计位移与抬手末段。真实滚轮输入不应用此倍率。
开始滚动时，若累计位移的主轴至少为另一轴的 2 倍，本次手势锁定该轴，直到抬手／取消；
过滤手指轻微斜偏，避免 Windows 把分开发送的微小横轮先锁为横向滚动。主轴倍率、反向和末段
小数余量保持，明显斜向（两轴比例在 1:2 与 2:1 之间）仍保留双轴。新手势重新选择方向，
实体鼠标双轴滚轮不经过该过滤。`motionDip` 仍统计原始位移，`generatedDetent120` 统计过滤后输出。
同方向、同锚点、同 target 的相邻手势 Wheel 在分配序号前累加，保留最早采样时间；
方向反转、按钮边沿、其他输入及 target 均是合并边界。Move 可合并，队列上限 64，
过载停止并释放，不积压回放。真实鼠标和触摸手势轮流持有同一逻辑鼠标；被阻挡的
按压必须先松开再重新操作。捏合不输出点击或缩放。

验证包括手势状态机、实际 WebView/控制台选择、控制 RPC 精确 target/重放、
WebCast Mouse-only 协商、HID 同 session 模式切换，以及真实 Windows 指针经过
WebRTC 到独立 R2 endpoint 的模式往返/释放/失败恢复回归。上述自动化结果不能替代
Windows/macOS 对端系统注入及应用可见效果验证。

## 手势配置与反馈（2026-11-11）

RX 反控页签与控制台共用设置：右键方式 `two-finger-tap / long-press / both`、
右键静止时长 `rightHoldMs`（600–2000，默认 2000）、滚动方向 `follow-finger / reverse`（默认 `reverse`）、
滚动速度 `scrollSpeed`（0.5–4，默认 2）、光圈 `feedback`。编辑后显式 Apply，不随状态刷新自动写入；设置按精确 target 在本次运行保留。
旧四字段设置仍接受，缺失 `scrollSpeed` 时使用默认 2；查询返回完整五字段设置。
设置变更取消旧合成手势、释放按钮并等待手指重新按下，已有 AXTP stream、启用意图与媒体保持。

复用 NearCast 私有扩展 `nearcast.getInputMode` / `nearcast.setInputMode`（0x7F30 / 0x7F31），
Get 返回增加 `gestureSettings`，Set 接受可选 `inputMode` 和/或 `gestureSettings`，另需 `target`、
`commandId`。严格校验、旧 target 拒绝、同 commandId 幂等和冲突校验仍适用；不修改冻结 R2 schema。

```json
{"target":{"sessionId":"…","sessionGeneration":"1","slotId":"0","bindingGeneration":"1","lifecycleGeneration":"1"},"gestureSettings":{"rightClick":"both","rightHoldMs":2000,"scrollDirection":"reverse","scrollSpeed":2,"feedback":true},"commandId":"unique-command-id"}
```

接收端使用 owned layered popup 显示触点光圈：蓝色蓄力旋转、500 ms 绿色可拖拽、亮绿拖拽、
琥珀色滚动、紫色双指、粉色右键。窗口带 `TRANSPARENT / NOACTIVATE`，不抢焦点、不吞指针，
裁剪到 RX 客户区；抬手、取消、失焦、隐藏、最小化、换模式/几何、关闭与退出均隐藏。
光圈表示 RX 的手势识别阶段，不代表发送端注入成功。

AXTP 正 Wheel 表示视口向右/下。根据现有 TX 真机反馈，RX 的转换滚动默认改为 `reverse`，
相较旧默认反转横纵轴，用户仍可显式选择旧映射。只改变触摸转换输出，真实鼠标滚轮保持原值。
本次不改 TX、wire 或生成物，不能声称 RX 能自动识别远端系统滚动方向；Windows/macOS
的实际内容跟手效果分别由真机验证。右键默认两者可用：双指轻点或静止长按 2000 ms。
