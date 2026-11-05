# NearCast Touchback 协议设计替代入口

日期：2026-11-05。状态：Superseded；旧协议正文已从当前文档清退。

本文件原有的单模式协议审核稿已整体替换，不再作为设计或实现依据。
替代原因是输入事件类型与 TX 系统输出策略分离，初版采用 typed Touch 与
保持语义的 native 输出。旧模式协商、记录布局与示例不在此保留。

当前入口：

- [Typed Input 路线图](../../implementation/TYPED_INPUT_ROADMAP.md)。
- [协议重写要求](../../implementation/TYPED_INPUT_PROTOCOL_REVISION.md)。
- [AXTP 重写、清退与迁移任务](../../implementation/TYPED_INPUT_MIGRATION_PLAN.md)。
- [实现差异与统一适配层](../../architecture/TYPED_INPUT_AND_PLATFORM_ADAPTER.md)。

历史来源：NearCast 提交 `d7e3721cbeb1f4701b18505c412225d44afb0477` 中的同路径。
通过 Git 历史追溯，不在当前协议目录复制旧全文。

全局画布设置和独立源质量偏好的现有正式合同不因这次输入模型替换而取消；
授权、目标/几何绑定、关闭释放和媒体隔离要求已纳入新设计。
本入口及新 RX 设计不代替 AXTP 正式采纳；正式 wire 升级仍须完成 TI-1。
