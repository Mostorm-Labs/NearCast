# TI-2 / TI-3 本地验证与真机交接

日期：2026-11-06，Windows x64。实现与完整流程见
[TI-2/TI-3 实施记录](../implementation/TI2_TI3_TYPED_INPUT_IMPLEMENTATION.md)。

## 固定版本

| 项目 | 提交 / 状态 |
|---|---|
| RX 代码 | `48147d6cba2425feea3e92d7fb927a8f94b338cd`，`codex/touchback-rx-joint-debug` |
| Axent | `c2210c023205f7c8c4d7037e7fe24354f8a1e994`，`codex/typed-input-ti2` |
| Runtime | `22a21721f6ccb7d48eb980c1a94ff309325e446f` |
| AXTP | `48144141775da6c35e579d2498d88c0b0449ed61` |
| TX | `142550fcd2db95d3216706b1084f5541e9f4cd35`，`codex/touchback-input-diagnostics` |
| 合同 | `0.18.0-dev.feac6fa2a4b9`，`published=false` |
| fingerprint | `feac6fa2a4b9c927708c077746166259ffeb7d5f06dc6972b29f1fc30954c2d0` |

本记录之后的文档提交不改变上面的代码或 wire。协议归属与依赖方向维持
NearCast → Axent → Runtime；这轮没有修改 AXTP 正式字段或发布状态。

## 已验证的行为与证据边界

- 标准 CONTROL / RPC / APP_READY、产品 target/source 描述、Touch-only open、
  完整 Standard Frame、两指同采样、严格流状态、确认 close、失败阻止重开。
- 真正 GStreamer/WebRTC：多指数据、输入 DC 故障后 RTP 继续、同一个
  PeerConnection 重建 DC 后重新握手/open；旧 generation 不进入新上下文。
- 独立 Axent C++ probe 与已提交 TX 的 JS 标准 server / InputEngine 互通：
  5 个采样、双指分片、普通输入无 ACK、清理失败、显式 close 重试、streamId
  1→2。provider 是确定性 fixture，没有 OS 注入。
- RX owned-window 原生采集覆盖完整两指 Down、一指 Up 加另一指 Move、最后
  一指 Up、关闭 Cancel、Mouse 不伪造 Touch；最终连续 **20 次通过**。
- QPC 换算、旧 Down 开启边界、时钟偏差/过期/溢出、同 frameId 去重、
  pointer capture 丢失仅取消对应触点，都有模型测试。
- debugger 单元、Vite 生产构建、真实 Edge DOM 的统一开关和 pending/effective
  区分通过；TX 122 项 Node 测试在本会话复跑通过。TX 会话另外保存了 Windows
  Rust 32 pass / 3 opt-in ignored、构建和 Edge 媒体回归记录。

最后一次完整 RX 构建后的 101 项 CTest 中，100 项通过，原生 Touch 用例暴露
时钟边界问题。没有把这次运行写成 101/101：修复后模型与原生连续 20 次复跑
通过，最终代码再执行受影响目标与干净递归检出验证。对应原始日志保存在
忽略目录 `build-inputs/`：

| 检查 | 日志 |
|---|---|
| 101 项全量，保留原失败 | `ti23-final-tests.log` |
| 最终原生连续 20 次 | `ti23-conversion-native-tests.log` |
| 最终采样模型 | `ti23-conversion-model-tests.log` |
| 最终 Host / WebView / 核心受影响项 | `ti23-last-tests.log` |
| 独立双端互通 | `ti23-final-interop.json` / `.log` |
| 干净递归复核 | `ti23-clean-checkout-result.json` / `ti23-clean-verified-final.log` |
| 开发包启动文件匹配 / GStreamer smoke | `ti23-bundle-launch-test.log` / `ti23-bundle-runtime-test.log` |

probe SHA256 为
`ced94787766918c7e3b3028a24d74c451dceababb2ac43081ff5073474d11ffa`。
Axent 全量 29 项通过；随后资源边界收紧的 framed client 专项及干净树 6 项
通过。Runtime 干净树 12 项通过；这些不替代正式 TI-1 conformance 记录。

最终代码 `48147d6` 的受影响重建检查为 **5/5**（含完整 WebView2 和真实 Host），
连续原生采集 **20/20**。六个固定子模块的干净递归检出通过源状态检查、
Runtime **12/12**、Axent **6/6**、RX **4/4**（含实际 WebRTC）、两层依赖
边界和 diff check。最初从无构建缓存的树验证迁移提交，后续切换最终修复提交，
再次确认递归干净并重建受影响目标；没有把本地未提交文件带入这个检出。

## 回归中实际修正的问题

1. ControlPlane 注册表遗漏旧 setTouchbackMode，造成真实 endpoint 启动失败；
   删除旧入口后，统一 Host / AirPlay / 隐藏启动 / WebCast 显示与 receiver
   flow 复跑通过。
2. RPC 反向请求的结果对象必须显式序列化成 JSON 文本再交给 Axent provider；
   新测试先复现 object→string 异常，再验证标准 response 的对象内容。
3. 原生 trace 复现了合法 Up 的 dwTime 比粗粒度 GetTickCount64 快 7ms，导致
   unsigned age 被误判过期；QPC 路径又复现 128.9µs 的转换偏差。当前使用统一
   QPC 和有界 1ms 容差，开启边界额外覆盖该窗口，既保留终止事件，也拒绝旧
   Down。临时逐触点追踪已移除；错误日志只保留时钟偏差，不记录坐标。
4. 原生 capture 丢失按 pointer 释放，避免一个手指结束取消另一手指。整帧
   去重只使用近期 frameId。原生测试等待明确终止采样，允许合法中间 Move。
5. 无关夹具问题也保留原因：多个 tracer 重复计数同一 appsrc、激活点击尚未
   处理就判断 idle、设置字段数量仍断言旧 13 项。只修正夹具事实/时序；当前
   产品设置为 18 项，没有改音视频业务策略。

综合 Host 测试严格使用锁定音频依赖，未降低 SHA 校验。初始共享 SDK DLL
不匹配时，从正式锁定 archive 提取到隔离测试目录：archive SHA256
`6caa839a231c4a7e686fd517dd386acac42bedaf360626fd1e2128308300aa70`，
audio DLL SHA256
`2df776577bf00774845b25f0ea7a53773498bab15e5de3fae5f0124238aa6e6b`。
共享 SDK、用户正在运行的 NearCast 和其它会话文件均没有被替换。

## 开发包与真机步骤

正式打包脚本拒绝 unpublished AXTP，发行校验保持原样。本次另外提供明确标注
`development-joint-debug`、`published=false` 的本地联调包，不是正式 release。
包内 `DEVELOPMENT-BUNDLE.json` 保存双端提交、EXE SHA 和依赖锁。
RX EXE SHA256：`95daa5d690f8344bac19d053dea80907e6a0f41e87b133a108c6a12d069e6274`；
TX EXE SHA256：`1f7f1b76f2f37d0ec2ea5a6f0f047a580d52539603f02bdcdb37b35aedaed173`。

RX 运行 `RX/Run-Typed-Input-RX.bat`，明确带 `--protocols webcast --log`；
NearCast 默认仅启用 HID/AirPlay，不能省略这个 WebCast 启动选择。
TX 运行 `TX/nearcast_desktop_tx.exe`。使用独立目录并保留完整 runtime 结构。

TX 采用单个活动主屏、无旋转、原生分辨率的全显示器采集。建立 WebCast 后，
TX 允许反控；RX 对对应 slot 开启统一 Enable control，等待真实 Active。
用真实触屏验证单指/双指及 held gesture 下的关闭、Esc、断开、重开、停止分享
与采集变化，目标应用必须收到 pointerType=Touch，且没有残留接触。

已知 streamId 的释放失败可在 RX 重试；未取得 ID 时到 TX“重试释放输入”，
确认后再“重建反控连接”，随后 RX 重新显式开启。禁止伪造 close ID 或绕过
native pending ledger。

当前主机双屏，TX OS 测试在单屏前置检查处停止，没有进行注入。**TI-4 真机
端到端 Touch 尚未完成**。Windows TX typed 通路仅开放 Touch；macOS 原生
Touch 不支持，macOS 构建/签名/本机验收未在本 Windows 主机完成。Mouse 采集
与显式转换继续按 TI-5/TI-6 推进。
