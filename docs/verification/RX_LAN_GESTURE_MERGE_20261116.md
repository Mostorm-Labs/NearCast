# RX LAN 与手势滚动合并验证

2026-11-16（Asia/Shanghai）。目标分支 `codex/touchback-rx-joint-debug`，
目标基线 `a98e923c2c6d655b704e7fade43ecaac9341441b`，合入
`codex/share-stop-return-to-waiting` 的 `f95213d391b5f65449166e951b6ded60453abfc2`。

## 合并行为

- 引入手势滚动主轴锁定、位移与输出诊断，以及显式 LAN 信令、后台本地房间、
  mDNS readiness、按 backend/runtime 显示配对码。
- 保留目标分支的默认手势操控、NA20 有界 Mouse 兼容能力、真实设备能力优先，
  原生输入无手势光圈。
- 修正合并回归发现的配对码提示问题：旧 v1 显示请求也固定当次 backend label
  与 code。云端转为本地或码轮换时撤下提示，等待新请求；即使码文本相同也不能
  继承另一 backend 的提示。真实 WebView 和产品 HTTPS/owner 测试覆盖该行为。
- AXTP R2、生成物与全部子仓库 gitlink 均不变。

## 验证与证据

工作区完整 Release `nearcast` 和受影响目标编译通过。首次 19 项回归发现
`UnifiedWebCastCodeDisplayTest` 的提示撤下问题；修正后两项配对码专项回归通过。

最终源码使用独立干净递归检出验证快照
`de01581fd0d87200106fe602d494876791cf79ad`，tree
`a7b45d68c2258df2e5e6ca650386f7d4abf28e2f`。完整 RX 与相关目标构建通过，
19/19 项相关回归通过，包含本地 HTTPS/WSS、Bonjour TXT 更新、云端/LAN
会话并存、配对码、采样与滚动、NA20 模拟端、总开关、窗口恢复和换屏。
两份源码的依赖边界检查及 whitespace 检查通过；最终提交只再增加本文档。

本机原始证据：

- `build-rx-latest-0f3db3e/merge-build.log`、`merge-ctest.log`、
  `merge-code-prompt-ctest.log` 和 `merge-clean-source.json`。
- `%TEMP%/nc-lanmerge-63d6bec8/` 的 `configure.log`、`build.log`、
  `final-build.log`、`final-ctest.log`。
- 合并版 EXE：`build-rx-latest-0f3db3e/share-stop-merge/nearcast.exe`。
  SHA256：`2EA735DC597D043A4EB4615A418851FA8DEFAFA939537B2AE92A4EAFEC586A06`。

本轮没有重启现有 RX（PID 1504，仍运行 `gesture-default/nearcast.exe`）。
模拟和 loopback PASS 不替代真实 LAN 画音、Windows/macOS 和 NA20 物理操作验收。
