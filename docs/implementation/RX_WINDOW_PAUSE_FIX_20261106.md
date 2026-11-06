# RX 窗口变化保留反控

日期：2026-11-06。代码：`b2fd9d36112d3c5d35fc23ad315fffd487f7ce25`；基线：`9dec3b2`。

## 原因

原生窗口最小化、隐藏和取消模式调用了 `ExitTouchback()`，清掉本地采集授权。
窗口尺寸不可用时，采集模型也会执行 `SetEnabled(false)`。产品 owner 又将
“active context 的本地采集关闭”解释为用户撤销，清除本地许可/控制请求并
关闭 R2 stream。恢复窗口没有重新授予许可，因此只能手动启用。

## 修改

- 将 retained authorization（Armed）与 effective capture（Enabled）分开。
- 最小化、隐藏、后台只暂停采集，保留两道 gate 和健康的 R2 context。
- 暂停产生一次完整 Cancel；owner 允许已授权上下文发送这条终止采样，避免
  因本地采集已暂停而丢失释放。
- 恢复时重新限制可接受 Down 的时间边界，旧 Down 和孤立 Move/Up 不会复活。
- 普通缩放继续取消旧坐标下的触点，但不撤销授权。
- 保持原有 R2 字段：健康 context 仍为 active，暂停时 effectiveEnabled=false、
  diagnosticReason=INPUT_WINDOW_INACTIVE；RX 和控制台共用视图显示 Paused。
- 明确 Off、原生 Esc、目标退役和真实采集/协议错误仍停止并释放，恢复窗口不
  覆盖这些决定。未改协议、生成物、gitlink 或 Mouse 功能。

## 验证

模型、原生最小化恢复、状态投影和共享视图测试先失败再通过。独立 R2 endpoint
与真实产品 Host/WebRTC 的测试，以真实本地 UI 点击授予许可，并向 fixture 自有
窗口注入触摸，验证后台 Cancel、同 stream 恢复、视频持续、窗口缩放、最小化期间
open 成功，以及暂停时 Off/Esc。原 owner 单独回退时，该集成测试失败；修复后通过。

相关回归初次 10/10；补充 resize / queued Esc 后，核心 4/4。六组 Node 脚本通过。
完整 Windows Release 构建、干净递归检出、依赖边界与 diff check 通过。
完整 CTest 最终结果 **102/102 通过**，223.29 秒；原生/协议 fixture 结果与物理验收分开记录。

一次独立只读审查未发现 Critical / Important / Minor 问题。

## 使用和证据边界

新进程需要重新配对并开启一次反控。之后窗口最小化、隐藏或切后台再回来，
无需重新点开关，新的手势可直接开始。

取证目录：`C:\Users\NearHub\Documents\ChatGPT\NearCast-TX-RX\results\rx-window-pause-20261106`。
EXE：`C:\Users\NearHub\Documents\ChatGPT\NearCast-TX-RX\build-rx-touchback\Release\nearcast.exe`。
SHA256：`A3FD59BF84A120FB8E840BA248BE77DC99FC80972C06C21907622B51E13194BD`。

- 审查不替代物理触屏 → 真实 TX → 普通应用验收；本轮 fixture 注入不是硬件 PASS，
  否则会高估真实设备行为，需用户在重启后复测窗口变化。
- 浏览器焦点下的实体 Esc 投递路径保持基线行为，本轮只验证原生 queued Esc；
  该独立键盘焦点路径没有新增验收结论。
