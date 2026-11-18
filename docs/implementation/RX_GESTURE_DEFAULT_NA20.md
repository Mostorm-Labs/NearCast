# RX 分平台反控默认值与 NA20 Mouse 协商

2026-11-18 更新默认值。NearCast 产品策略；AXTP R2、控制面字段和依赖提交不变。
下文 NA20 协商保留 2026-11-13 的能力与边界。

| 发送端 | 默认模式 | 输入行为 |
|---|---|---|
| Windows | `touch-to-mouse`（手势操控） | 触摸手势转 Mouse；真实鼠标保持 Mouse |
| macOS | `touch-to-mouse`（手势操控） | 同上 |
| Android 原生客户端 | `native`（原生控制） | 按已协商类型保留 Touch / Mouse 语义 |
| NA20 | `touch-to-mouse`（手势操控） | 采用现有 Mouse 协商和能力校验 |

平台来自与当前媒体会话绑定的 `SourceInfo.platform`，不根据设备名称猜测。
NA20 的硬件来源保持原有手势默认；其他未识别来源沿用现有手势默认，并继续
受来源分类、能力、授权及总开关约束。默认值本身不能使不支持的来源开始采样。

手势模式将轻点、双指轻点/长按、滑动和拖拽转换为 Mouse Buttons/Move/Wheel。
用户可逐路显式选择另一模式；即使选择与当时默认值相同，也保留该路手动选择，
直至该目标退役。只编辑手势参数不改变模式的自动选择关系。
未手动选择时，来源平台更新会重新选择默认值；活动输入流通过原有来源变更
流程释放并重开，不改变旧流记录的解释方式。反控授权和总开关不因此自动开启。
原生输入不显示手势光圈。

## NA20 原因与修正

旧 `ReconcileDefaultSources` 在 NA20 尚无能力上报时，本地假定
`input_types=[Touch]`、`allow_mouse=false`。Axent relay 取本地能力与请求交集，
所以原生请求 `[touch,mouse]` 实际下发为 `[touch]`；手势模式会在本地被拒绝。
本机旧版日志在 2026-11-13 17:23:21（Asia/Shanghai）记录
`HID input enable failed: input_open_failed:not-supported:code=3`。
这证明对端拒绝该次 open，不能单凭错误码断言固件仅因类型拒绝。

兼容假定改为 Mouse-only：左右键 `buttonsMask=3`，`modifierMask=0`，
`allowChords=false`，`wheelUnits=[detent120]`，`continuousScroll=false`，
无 Touch contacts。此为用户指定的 NA20 bring-up 策略，不标记为设备实报。
通过现有认证集成设置的真实 source descriptor 始终优先，不扩大实报能力。

仍使用同一 AXTP session，真实媒体产生当前 target 后才创建临时
`na20-default-*` 来源引用。Enable 后请求示意：

```json
{
  "method": "input.openStream",
  "params": {
    "controlVersion": 1,
    "runtimeInstanceId": "<current RX runtime>",
    "target": {
      "sessionId": "<current session>",
      "sessionGeneration": "1",
      "slotId": "0",
      "bindingGeneration": "1",
      "lifecycleGeneration": "2"
    },
    "sourceBindingId": "<current na20-default reference>",
    "streamKind": "touchback",
    "format": "input-sample-v1",
    "inputTypes": ["mouse"],
    "maxDataBytes": 4096,
    "mouse": {
      "buttonsMask": 3,
      "modifierMask": 0,
      "allowChords": false,
      "wheelUnits": ["detent120"],
      "continuousScroll": false
    },
    "commandId": "<new command id>"
  }
}
```

实际预算还须和设备/传输约束取交集。只有合法成功响应中的
`acceptedInputTypes=[mouse]`、Mouse 约束与当前上下文均满足，才允许采样发送。
拒绝、超时和释放失败仍保留诊断并阻止输入，不能用假定能力代替开流确认。

## 为什么没有先调用 input.getCapabilities

锁定 R2 的 input domain 只登记 `input.openStream`（0x0A01）、
`input.closeStream`（0x0A02），未定义 `input.getCapabilities`。
`input.stream` 能力描述与 `inputTypes`/类型约束已定义；开流成功响应返回本次
实际接受的类型和限制。当前 NA20 路径不查询不存在的方法；能力来源为认证集成
报告或上述显式兼容策略，随后通过标准 open 验证。
`capability.getRegistry` 也仅在协议规划候选中，尚未纳入当前已采纳 registry，
不能把它作为本轮设备能力查询接口，更不能据此推断当前 native 权限或几何 readiness。

参考：

- [AXTP input domain registry](../../third_party/axent/third_party/axtp/contract/registry/domains/input/domain.yaml)
- [AXTP input stream §5](../../third_party/axent/third_party/axtp/specs/48-input-stream.md)
- [RX 控制合同](../contracts/RX_TOUCHBACK_CONTROL.md)
- [早期 NA20 handoff（历史 Touch 验证）](../superpowers/handoffs/2026-11-10-na20-nt10-input-integration.md)

模拟回归覆盖默认 Mouse-only open、Touch 转点击/滚轮后经过 AXTP framing 到达
NA20 模拟端、没有原始 Touch 泄漏、来源替换及释放阻塞。真实 NA20 固件是否
接受 Mouse-only 以及 NT10 应用效果，须单独记录，不能由模拟 PASS 替代。

## 本机验证

- 基线 `codex/touchback-rx-joint-debug` / `0f3db3e2804c4449706bba202a61433f3dfcdfa0`。
  本轮未改变 Axent、cpp-runtime、AXTP snapshot 或 UxPlay gitlink。
- 当前工作区 Release RX 与相关目标编译通过；采样、Mouse、手势、HID、
  总开关、发送端申请、窗口暂停、换屏和模式切换共 13 项相关回归最终通过。
- 独立干净递归检出使用临时验证快照 `6ba2130059a06aedee887acfdc887cb7be380cb4`，
  完整 `nearcast` 与相关目标重新编译，同组回归 **13/13** 通过。
  该快照未移动工作分支，也未暂存工作区改动。
- 两份源码的 AXTP 依赖边界检查和 `git diff --check` 通过。
- 原始干净构建证据：本机 `%TEMP%/nc-gesture-ba5a367d/` 的
  `configure.log`、`build.log`、`ctest.log`。
  工作区 `build-rx-latest-0f3db3e/gesture-clean-source.json` 保存重建路径与源码树标识。
- 验证阶段保留原投屏进程；随后按用户要求切换新版。2026-11-16 再次启动，
  HID、AirPlay、WebCast 均为 ready，四路上屏和 AirPlay 随机密码配置已确认。
  该启动检查不替代 NA20 Mouse 注入的真机效果验证。
