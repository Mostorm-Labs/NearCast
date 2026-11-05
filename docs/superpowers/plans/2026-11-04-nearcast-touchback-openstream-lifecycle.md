# NearCast Touchback 生命周期计划替代入口

日期：2026-11-05。状态：Superseded；旧格式/固定模式的执行计划已清退。

当前工作按 [Typed Input 迁移方案](../../implementation/TYPED_INPUT_MIGRATION_PLAN.md)
实施，共用执行状态、超时/迟到结果、清理失败与几何失效流程见
[统一平台适配层设计](../../architecture/TYPED_INPUT_AND_PLATFORM_ADAPTER.md)。

仍须保持的行为是 BIND 仅绑定目标、RX 发起 open、有效 open 结果后才发送、
关闭或失效先隔离旧队列并释放所有权状态，且输入故障不停止媒体。
不再沿用旧单模式切换和旧 payload 的任务步骤。

历史来源：NearCast 提交 `d7e3721cbeb1f4701b18505c412225d44afb0477` 中的同路径。
旧全文通过 Git 历史追溯；本入口不作为另一份协议或实现计划并行维护。
