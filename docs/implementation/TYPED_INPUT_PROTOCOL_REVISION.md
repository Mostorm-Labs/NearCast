# Typed Input 协议修订与实施状态

日期：2026-11-05。R2 已确认采纳为未发布开发合同；生产采集/注入切换属于 TI-2/TI-3。
完整业务流程和字段见 [当前 R2 合同](../architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md)，
精确版本与验证见 [TI-1 实施记录](TI1_TYPED_INPUT_IMPLEMENTATION.md)。

## 已落实的协议规则

| 位置 | 当前规则 |
|---|---|
| 完整包 | Standard Frame12 + STREAM16 + input data + CRC16；WebCast 新路径必须完整承载 |
| 控制上下文 | 一次确认认证 session、完整 target、TX sourceBindingId、format、类型集合和限额 |
| input data | 只有 inputType:u8 与实际记录；没有独立 input header、重复长度/count/CRC32 或逐包绑定字段 |
| Touch | 每条 contactId:u16、phase:u8、x:u16、y:u16 共7B；同次完整采样7×N，共享 cursor，包含本次终态 |
| Mouse | Move/Buttons/Wheel/Cancel/Modifiers record 分别11/11/21/1/3B；每包单事件；类型状态独立 |
| source 与几何 | RX 布局/设备映射本地维护；TX 验证真实来源和区域；绑定失效清理旧流，新开非复用 ID |
| 类型与策略 | native 默认保持输入语义；不以按钮/长度猜类型，不自动回退；显式转换未来单独实现 |
| gate | RX 统一开关意图仍受双方授权/readiness限制；accepted、pending、effective 与 cleanup 分开 |
| 状态与关闭 | 复用 stream.getState/stateChanged 子集；native 释放确认才 closed，cleanupPending 阻止重开 |
| 所有权与代数 | wire 不带 epoch，仍保留本地 generation、有界队列、晚回调隔离和 native ledger |
| WebRTC | AXTP-WEBRTC-DC 标准 Frame/APP_READY 绑定认证媒体 peer，每个 binary message 一个 Frame |
| HID | 中继保持端到端逻辑 context；不在 input parser 翻译路由，不声明两独立 RPC session 桥接 |

## 已确认的 R2 裁决

T1 完整采样、M1 Mouse 变体与位图、M2 滚动单位/方向/阶段、M3 Modifiers 生命周期
均已进入源事实与正式规范。B1 由认证媒体/设备集成提供来源描述，缺少就拒绝开流；
C1 明确完整 DC 承载，C2 用具名 profile 声明状态子集，C3 收窄为保持端到端 context。
这些是协议义务，不能将登记/模型通过等同于产品已实现全部能力。

不变 method/event/field ID 保持；退役 method/mask/field 槽由机器元数据保护，
不复用。旧当前正文已替换，Git 历史保留原始方案；无旧协议双栈承诺。

## 下一阶段接口边界

Runtime 提供生成事实、packed codec、候选逻辑状态校验和完整 Frame 重组；Axent
提供 JSON-free 公共类型与私有 Runtime 适配。NearCast 不直接 include Runtime。
来源选择、现场 gate、实际采样、native probe/坐标映射、队列与注入所有权由产品
及其平台适配层负责，按 [迁移方案](TYPED_INPUT_MIGRATION_PLAN.md) 接入。

初版 RX 实际仍只采真实 Touch，不能因协议和共享 codec 定义 Mouse 就宣称已采集。
TX 当前旧路径尚未切换；两端实际消费新 fingerprint 后再做联合及真机触摸注入验证。
