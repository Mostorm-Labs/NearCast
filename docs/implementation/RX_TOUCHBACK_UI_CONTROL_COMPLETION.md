# RX 反控界面与控制面完善

日期：2026-11-06。范围：接收端本地面板、ControlPlane 实现与控制台界面。
沿用已采纳的 R2 typed-input 合同，不新增私有 AXTP 字段或修改二进制布局。
本轮不扩展 Mouse 采集、输出转换策略或 TX 显示器映射。
完整调用、状态表、业务流程与错误恢复见
[RX Touchback 控制合同](../contracts/RX_TOUCHBACK_CONTROL.md)。

## 控制契约

- 软件能力来自 `cast.getControlCapabilities.touchback`；`format` / `streamId`
  描述实际建立的上下文。尚未 open 的合法状态不依赖虚构 format 才允许启用。
- receiverOptIn 是接收端本地授权，controllerRequested 是控制请求；Active
  只来自两者及真实输入上下文。远程请求不授予本地授权。
- opening 可取消；closing 不建立新流；cleanup_blocked 禁止启用新流。
  停止请求不受本地授权撤销限制。未知 streamId 的清理在发送端完成。
- 故障与释放状态优先保留真实原因，不能被 DISABLED 或授权提示覆盖。
- 状态事件的 changedFields 反映实际变化，包含原因、上下文与 gate；目标
  退役撤销权限并发布终止状态，查询不得返回已退役缓存中的 Active。
- 画质偏好独立于输入。当前 RX 没有实现 source-quality 调整，不宣告该写入
  方法可用；状态明确反映继承画质。协议定义保留供实现该能力的后端使用。

## 界面

- 本地设置提供明确的 Remote control 入口与逐路卡片；移除旧模式提示。
- 两处界面共用状态/原因/动作推导与卡片渲染，显示 Off、Preparing、On、
  Stopping、Unavailable、Release pending，以及权限、请求和实际输入类型。
- 始终允许撤销当前请求/本地同意；已知流允许重试释放，未知流指导到发送端。
- 同一 target 保留 DOM 节点、焦点和在途状态；移除旧 target 的待处理项。
  本地请求有界等待，迟到回复不能清除新请求；状态变化不会虚构成功。
- 控制台按当前 capability 与完整快照决定操作，断线/旧 target 不自动重发。
  技术身份放在可展开详情；主要提示使用可操作的用户语言。

## 验证与完成条件

先补失败用例，再实现：C++ 控制状态/事件/能力测试；共享视图模型的 gate、
故障、清理、格式与目标测试；真实 Edge 和 WebView2 的交互、焦点、目标替换
与异步确认测试。验证受影响 Windows Host/采集/媒体目标、依赖边界、
diff check 和干净递归检出。记录视觉截图与限制，提交并推送可复核结果。
真机端到端 Touch 继续属于 TI-4，不以界面或 fixture 验证替代。

## 已实施

| 文件 | 实施内容 |
|---|---|
| `TouchbackControl.*` | 软件 typed 就绪与实际 open context 分离；合法 Active 校验；故障优先；关闭/清理时拒绝新 enable；停止不要求仍有本地授权；精确 changedFields 和目标终止事件 |
| `UnifiedCastHost.cpp` | 真实失败原因保留，统一 UI/ControlPlane 状态投影；本地 ACK 反映实际请求接受结果；撤销/关闭与旧目标清理 |
| `UnifiedControlService.*` | 仅有真实后端时宣告画质写方法；当前 RX 返回 NOT_SUPPORTED 并保持 inherit |
| `touchback-view.mjs/.css` | 两个 UI 共享纯状态推导与 DOM 卡片；两道 gate、实际输入、故障恢复、准确操作；按完整目标保留节点和展开详情 |
| `control-console.ts` | 真实 capability + 完整快照驱动反控区；移除模式提示；可用画质操作只发一次；刷新保留卡片但冻结写入 |
| `PresentationControlsPage.h` / `Host.cpp` | 独立 Layout / Remote control 页签；44 DIP 以上主操作按钮；菜单与原生 clip 共用高度；本地 requestId 5 秒等待、过期反馈和迟到 ACK 隔离 |
| `TouchbackUiScript.h.in` / CMake | 构建时从同一 JS/CSS 源码生成本地嵌入资源；不需 Node 才能编译 RX，也不需在线加载 |

AXTP、Runtime、Axent gitlink 均未改变；线上仍为 R2 Standard Frame 与 typed samples。
内部 UI payload 加入真实 revision / acceptedInputTypes / format / streamId，
这些字段来自现有正式状态，不新增输入 payload 头。

## 本地证据

- 控制合同、共享视图、本地 DOM、原生按钮尺寸均保留 RED → GREEN 记录。
- 调试器 `npm test`、TypeScript/Vite build、真实 Edge 浏览器测试通过。
  浏览器验证取消、撤销后停止、已知/未知清理、画质 capability、单次写入与 390px 无横向溢出。
- Windows `nearcast` 和受影响 target 编译通过。WebView2 验证请求/Active 分离、
  本地卡片保留、页签、5 秒超时、迟到 ACK、拒绝反馈和主操作触摸尺寸。
  Home / End / 方向键按可用页签顺序选择；补充 RED → GREEN 与真实 WebView2 回归通过。
- 视觉文件保存在本工作区：`build-touchback-rx/touchback-controls-preview.png`、
  `build-inputs/ui-control-visuals/touchback-console-desktop.png` 与 mobile 图。
  均为合成 UI fixture，无真实视频或配对密钥。
- 原生窗口回归曾在临时置顶的两个 SetWindowPos 之间读取状态而失败；保留原日志
  `ui-native-green-tests.log` / `ui-final-tests.log`。测试改为等待“抬升且退出置顶”
  同时成立，未改变生产窗口抬升行为；修正后真实 WebView2 全项通过。
- 最终本地回归 9/9 通过：`build-inputs/ui-final-regression-tests.log`；依赖边界：
  `ui-final-boundary.log`；调试器：`ui-debugger-final-tests.log` /
  `ui-debugger-final-build.log` / `ui-browser-final.log`。

## 干净递归检出与交接

- 代码提交：`814e3a9bc20fe859e7ee3b937fa85ccb6c029121`，主实现为 `f22be42`。
  当前分支 `codex/touchback-rx-joint-debug`；本轮后续提交只补验证文档。
- 独立目录：`C:/Users/Chado/AppData/Local/Temp/nc-ui-jdtasz0q`。
  六个递归 submodule 均按 gitlink 检出，构建前后所有仓库无 tracked/untracked 改动。
- `f22be42` 从空构建目录完成 Runtime 12/12、Axent 6/6、RX 9/9；随后在同一干净
  副本检出 `814e3a9`、重建 UI/Host，再跑 RX 9/9 全过。Runtime/Axent 提交完全相同，
  复用其独立构建验证。RX/Axent 边界和递归 `git diff --check` 通过。
- 初次结果：`build-inputs/ui-clean-initial-result.json`；最终结果：
  `ui-clean-checkout-result.json`、`ui-clean-final-rx-tests.log`、`ui-clean-final-root-boundary.log`。
- 开发联调包：`build-inputs/NearCast-RX-UI-814e3a9-TX-142550f-windows-dev.zip`，
  旁边 `.sha256` 文件用于校验。包内 `DEVELOPMENT-BUNDLE.json` 固定双端提交、
  依赖、协议和 EXE 哈希，`verification/` 带干净检出结果。
  完整 ZIP CRC 检查和双端 EXE/锁定音频依赖哈希校验通过；ZIP SHA256：
  `728cf494870089ca4eecac4c3e0b88781626e9806c951c68499d80b18b36be9b`。
- RX EXE SHA256：`012d9ba0001455d15779c43e646d2b7b19495dbe5ba3228a00745170cc9d53f6`。
  TX 保持 `142550f`；协议依旧为 `0.18.0-dev.feac6fa2a4b9`、`published=false`。
  包沿用已校验的锁定依赖并替换 RX，不作为正式发行版本。

真机使用完整解压目录：TX 开启允许反控并建立 WebCast，RX 齿轮 → Remote control →
对应 Slot → Enable control；以 On / Input=Touch 为实际就绪标准。请求已接受、
Preparing 或本地授权开启都不代表注入已成功。执行 TI-4 单指/多指及按住时关闭、
断线、重开、目标变化后，仍须在 TX 目标应用确认真实 Touch 与无残留接触。
