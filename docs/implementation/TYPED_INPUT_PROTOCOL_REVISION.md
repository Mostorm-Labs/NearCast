# Typed Input 协议重写要求

日期：2026-11-05。状态：产品要求与协议变更说明，尚未采纳的新合同。

依据：[路线图](TYPED_INPUT_ROADMAP.md)；实现证据与平台约束见
[统一平台适配层](../architecture/TYPED_INPUT_AND_PLATFORM_ADAPTER.md)。
本文件替代旧 RX 审核稿中的单 stream 固定 Touch/Mouse 模型，供 AXTP owner
重写正式草案。没有分配数值 ID、字段偏移或新的 golden bytes。
AXTP 文件级任务与无残留验收见 [迁移方案的 TI-1](TYPED_INPUT_MIGRATION_PLAN.md)。

## 1. 要解决的问题

旧 `acceptedMode` 同时决定记录的解释和系统输出方式。RX 实际发 Touch 接触，
TX 在 Mouse 模式下却须决定 buttons=0 是否隐含左键；macOS 分支为此已有实测
兼容转换。这种歧义不能继续扩展为自动模式。

新模型中，事件类型说明线上语义，输出策略说明 TX 的处理方式。输入设备可以
先后或同时出现，只要类型已允许，就不应仅为类型变化 reset-close-open。
初版实际只开放 Touch，未来 Mouse 使用新的类型记录，不重解释 Touch 记录。

## 2. 保留与替换

| 保留的职责/约束 | 要替换的旧约束 |
|---|---|
| 认证、双方授权、target/session/slot/binding fence | 一条 stream 只能选 Touch 或 Mouse |
| BIND 不是开启；RX 对 WebCast 发起 open | preferredMode、modeRequirement、acceptedMode 作为新流语义开关 |
| epoch/sequence、CRC、大小上限、幂等控制、关闭释放 | 按输入类型变化 reset-close-open |
| 几何版本绑定、媒体隔离、不逐帧应用 ACK | 由 buttons 等内容猜测记录类型；RX 默认替 TX 转换 |
| 正式 AXTP 外层 framing、Registry/生成流程 | 冒用旧 touch-batch-v1 的保留位表达新结构 |

“保留”指继续满足职责；是否能原样复用某段字节布局，须由正式合同验证。
旧格式结构与新格式不同，不能只改名字继续发送旧 payload。

## 3. 新合同应明确的字段族

下列英文名称仅表达职责，最终字段名、必填性、编号和布局由正式 AXTP 草案定稿。

| 位置 | 必须表达的事实 | 初版要求 |
|---|---|---|
| capability | 可解码格式/版本、实现的输入类型、各类型限制 | RX 真实采集 Touch；不能只因为共享 codec 有 Mouse 字段就宣称可采集 Mouse |
| open 请求 | 格式版本、请求输入类型集合、target/geometry fence、限制请求 | 请求集合只有 Touch；不再请求一个全局输入 mode |
| open 结果 | 允许的类型集合、类型限额与通用大小上限、绑定身份/epoch | 原生 Touch、授权和几何都就绪后才接受；空集合是明确失败 |
| batch | 显式 inputType、payload 结构版本/可校验长度、记录计数、序号与绑定上下文 | 每批一种类型；批次可按流顺序交错，不把帧 kind 当 inputType |
| Touch 记录 | contact 身份、Down/Move/Up/Cancel、位置及明确的坐标域 | 不携带需要猜成 Mouse 的含义；不宣称 Pen/压力等未实现语义 |
| source/device 身份 | contact ID 的唯一性范围、设备消失时状态归属 | 初版可限定一个逻辑 Touch 来源，但必须防止重用碰撞；不能让未来多来源无法扩展 |
| reset/close | 取消范围、原因、epoch 和清理责任 | 初版可先定义 stream 全部释放；设备级局部取消是否在本版提供须明确 |
| 状态/错误 | 不支持类型/版本、未授权、几何失效、native 不就绪、清理失败 | 不把 unsupported 转成静默 Mouse；区分控制成功和实际 Active |

outputPolicy 是 TX 本地产品配置，不是每批的类型，也不应用它改变 decoder。
初版只有 native；后续 force-touch/force-mouse 是显式转换器。策略改变若影响
允许输入类型，仍需更新能力/重开合同；已允许类型的正常交错无需控制往返。

能力声明应区分软件实现与当前设备清单。已允许 Mouse 时插入鼠标可直接产生
Mouse；若双方根本未允许 Mouse，则不能直接发送。键盘、文本、Pen 等未来
扩展各自定义合同，不继承“所有内容都必须能转 Touch/Mouse”的承诺。

## 4. 时序与失败要求

```text
认证连接/控制通道 -> BIND 目标与几何（不能注入）
-> RX 统一反控 gate / TX 授权
-> open（格式、输入类型集合、限额、目标与几何）
-> TX 检查 binding + native + geometry，返回接受结果
-> RX 校验当前 pending/epoch 后才允许新 Touch Down
-> typed Touch batches -> TX 校验/排队/映射/native 提交
-> disable / invalidation / fault -> fence + release + close
```

- 类型、版本、长度、CRC、fence、限额和序号在相关 native 提交前验证；未知或
  未允许类型不能降级按 Touch 解码，也不能跳过后继续活动触点状态。
- 同一 epoch 下 batch 交错仍保持同一序号域；不得因类型变化重置序号或清空
  另一类型状态。重开/回绕规则必须明确。
- Reset/Close 和断线都触发本机按所有权清理；不能依赖网络 Reset 必达。
- 旧请求的迟到结果不能替换新 binding。open/close 有超时和错误状态出口，
  超时不能在后台继续注入；迟到 native prepare 成功必须清理。
- 控制幂等键只能复用同一语义请求；不得用缓存旧 open 结果跳过当前权限或
  几何检查。缓存成功不等于新 epoch 已准备好。
- 初版不增加逐帧应用 ACK，不把本机结果当成应用消费证明；可观测错误通过
  正式允许的状态/关闭机制表达，具体方法/事件由规范分配。

## 5. 与旧实现的兼容边界

采用独立、显式协商的新格式/版本；候选名称可以讨论，但不得冒用
`touch-batch-v1`。新 RX/TX 不能自动把旧流重新解释成 typed 流。
首个联调版本优先成套升级。仅有旧格式的对端获得“反控协议版本不匹配”，
视频/音频不随之中断。

初版不交付旧协议双栈；新合同不保留旧 acceptedMode 或默认 Mouse 回退。
旧 macOS 接触转 Mouse 的成果按明确的输出策略复用，不进入新 native 默认路径。
若未来另立旧版本兼容项目，必须另行定义隔离边界，不能把旧协议重新并入
当前正文、schema、默认 profile 或有效示例。

## 6. 旧协议正文清退

AXTP 的 input.stream、cast.touchback 和相关 WebCast/HID flow 必须全文按新模型
重写；registry 及所有生成资料同步清理。不能只追加 typed 章节、加 deprecated
横幅、换文件名，或在同一当前文档后半段继续保留旧 open/result、二进制布局和
模式切换示例。旧内容从 Git 固定提交追溯，当前入口只保留简短替代记录。

RX 的旧统一协议审核稿、AXTP 登记计划与旧生命周期计划已改为替代入口。
当前 AXTP 正式合同在 TI-1 执行前仍是旧版本；本次文档修改不能被报告为已完成
AXTP 协议升级。清退以迁移方案 A1～A9 的源文件、生成物与引用扫描结果为准。

全局画布设置、独立源质量偏好、授权、目标/几何 fence、标准 STREAM 外层及
媒体隔离仍按其正式合同保持；清退仅针对已替代的输入模式语义和陈旧实现说明。

## 7. AXTP 定稿与实施前置条件

在正式规范中逐项确认，不能以 RX 文档代替：

1. 新格式名/版本、类型枚举和扩展机制、精确布局/字节序/长度计算与 CRC 范围。
2. Touch 状态语义、坐标端点、contact/source 身份及重用、Cancel 与序号回绕。
3. open 请求/结果的集合与限额约束、状态/错误、Reset/Close 范围和超时交互。
4. 未知类型、未知字段/flags、旧版本以及超限输入的精确拒绝与清理规则。
5. Registry 数值及生成器输出、正式 vectors 和 C++/JS conformance。

实施链：AXTP specs/registry 与正式草案评审采纳 → 生成产物和 conformance →
cpp-runtime 精确 snapshot → Axent 公共合同/adapter → RX 与 TX 消费同一 fingerprint。
不手改 `contract/protocol/axtp.protocol.yaml` 或 generated 输出；也不把
workspace review 的候选 vector 当作已采纳 golden。

未来 Mouse 的按钮组合/状态、hover、滚轮单位、修饰键所有权应单独正式定义。
本次方向已确认，不需要重开旧 Mouse 单模式评审；初版也不以该 Mouse 语义的
完成作为 Touch-only 的前置条件。
