# Typed Input 协议重写要求

日期：2026-11-05。状态：R2 设计评审；生产协议、registry、生成物及依赖尚未迁移。

详细字段、业务时序、二进制布局、控制示例和失败矩阵见
[R2 整体设计稿](../architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md)。本文记录迁移约束；
不能仅凭候选字段名在某一端手写新 wire。文件级任务见
[TI-1 迁移方案](TYPED_INPUT_MIGRATION_PLAN.md)。

## 1. 本轮替换范围

旧合同将 stream 输入类型与 TX 输出策略绑定，导致 RX 已采集真实接触，TX 却要
猜测其按钮含义。新方向将二者分离：data 显式声明输入类型，TX 默认 native 保持
类型，后续转换策略独立实现。协议本轮同时设计 Touch 与 Mouse；初版 RX 实际
采集和允许发送的集合仍只有 Touch，不能把共享 decoder 能力当作采集能力。

撤回的 40B 公共 input header 及测试属于实验，不进入正式合同。新候选为：

```text
Standard Frame 12B
  STREAM 16B: streamId | seqId | cursor
  data: inputType(1B) | 本次输入记录
CRC16 2B
```

沿用 AXTP 标准大端、逐跳地址、重组及 CRC；不在 input data 再加入 magic、version、
headerLen、flags、payloadLen、eventCount 或 CRC32。业务 format 在 open 一次确认，
不能用外层 Version 代替业务兼容性。WebCast 当前缺少完整 Frame，必须同步补齐。

## 2. 上下文与数据分工

| 位置 | 内容 | 约束 |
|---|---|---|
| open/Stream Context | 认证 session、完整 RX target、TX 授权来源绑定、format、允许类型、各类型限额 | 绑定只在控制面确认；TX 本机输入区域由 TX 验证 |
| RX 本地 | 布局、画布、物理设备/指针 ID、采样分组与去重 | 不必逐包发给 TX；不能因布局变化把按压转到另一路 |
| STREAM | 非零 streamId、全流 seqId、采样 cursor | 同 session 不复用 ID，Touch/Mouse 共用序号域 |
| input data | inputType 与实际记录 | 无 wire epoch/canvasToken/geometryToken/sourceId/deviceId |
| 两端本地执行 | generation、不可变几何、所有权账本和有界队列 | 删除 wire epoch 不取消对旧任务/晚结果的隔离 |

TX 来源/坐标含义、权限、目标或 session 失效时先 fence 和释放，再新 open/new ID。
纯 RX 显示变换可本地管理；已允许类型正常交错不重开。开流 sourceBindingId
具体复用哪个现有产品控制事实，在 R2 的 B1 中明确待确认。

## 3. Touch：同一次采样是 7×N

```text
inputType=1:u8 | {contactId:u16, phase:u8, x:u16, y:u16} × N
```

每条 7B；N=(dataLength-1)/7，精确整除并受协商上限限制。一个包只表达一个
逻辑采样，所有手指共享 cursor，不把不同时间的 Down/Move/Up 压成无边界数组。
Down=0、Move=1、Up=2、Cancel=3；位置为内容归一 u16；ID 是 stream 内逻辑接触。
双指 data 为 15B，五指 36B；未分片完整 AXTP 包分别为 45B、66B。

R2 建议完整采样集合：持续活动指包含 Move（可以静止），本次终止指包含 Up/
Cancel，下一采样才移除。示例依次为 7Down+8Down、7Move+8Move、7Up+8Move、
8Up。整组校验后 native 提交；缺失活动 ID 不推断成 Up。完整集合与仅变化集合的
取舍标为 T1，不能把这项候选误写成用户已经确认的事实。

## 4. Mouse：本轮一并设计

data 为 inputType=2 加单个 Mouse record。R2 候选按 eventKind 精确区分 Move /
Buttons / Wheel / Cancel / Modifiers，record 分别为 11/11/21/1/3B。
Move/Buttons/Wheel 具有完整 buttons、modifiers、归一位置；Wheel 另带单位、
阶段和双轴有符号增量。Cancel 释放本逻辑 Mouse，不取消 Touch。

按钮 bitmap、组合转移、Modifiers 可靠释放及 detent120/regionQ16_16 滚动语义
见 R2 M1～M3。它们是详细候选，尚未分配正式 schema fieldId 或生成 wire 常量；
不支持动作必须协商收窄或拒绝，不能默认转成 Touch。RX 实际 Mouse 采集仍在 TI-5。

## 5. 控制和失败流程

认证承载 APP_READY → 能力/状态订阅/当前来源绑定 → 双 gate → open/prepare →
RX 核对当前请求/generation → Active → 新输入生命周期。开流允许集合非空，
权限、坐标和 native 独占 owner 都准备好才成功。开关不能直接代表 Active。

正常关闭、断线、几何变化、权限丢失、跳序、队列溢出或 native 失败先 fence，
再按所有权释放。控制重试幂等，输入不重放；不确认释放就保留 cleanup blocked，
禁止新 owner 绕过。每类型 Cancel 与整个 context close 分开。

本稿建议复用 stream.getState/stateChanged 状态子集；不新增 input 二进制 Reset/
Bind/Capability/Close，也不因此要求其它 ACK/window 功能。状态子集 discovery、
业务清理确认和 WebRTC 完整 Frame profile 的正式落点见 C1/C2；HID 中继 session/
stream 路由见 C3。它们未定稿前不得声称正式合同完整。

## 6. 清退与采纳顺序

1. 在 AXTP workspace 详细重写 business、flow、input.stream、cast.touchback，
   逐项记录 REVIEW；旧正文只从 e986dcf Git 历史追溯。
2. 精确事实评审后修订正式 specs、input/cast registry，保留未变 ID；退役 method/
   fieldId 不复用；更新生成器和正式 Touch/Mouse corpus。
3. 生成并验证 schema/IR/headers/MCP/vectors，扫描旧模式、旧 header 和旧格式
   的有效声明。旧字节可以是拒绝测试，不能仍是默认协议示例。
4. Runtime/Axent 精确绑定同一 snapshot/fingerprint，RX/TX 再成套迁移。

当前正文替换为 R2 评审稿不代表机器合同已更新。TI-1 仍须完成 A1～A9、正式
conformance、生成 drift 和 Runtime/Axent 绑定；文档样例检查不能代替这些条件。
