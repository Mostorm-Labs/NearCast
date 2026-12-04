# NearCast ControlPlane 协议实现方案

> 2026-11-06 Touchback R2：当前 RX 反控控制面以
> [RX Touchback 控制合同](contracts/RX_TOUCHBACK_CONTROL.md) 为准，包含逐路授权、
> 真实输入上下文、取消/释放、事件与 UI 流程。其开发基线为
> `0.18.0-dev.feac6fa2a4b9`，未发布；下文历史版本背景不适用于 R2 输入链路。

> 2026-11-20 起，Unified RX 自行保存设备偏好。持久化能力、AirPlay 名称和随机密码设置、
> 备份恢复以 [RX 设备配置合同](contracts/RX_RECEIVER_SETTINGS.md) 和
> [启动合同](../scripts/STARTUP_CONTRACT.md) 为准。


最后更新：2026-07-16

2026-10-20 多路迁移提案：[能力清单](architecture/UNIFIED_CONTROL_CAPABILITY_MATRIX.md)、
[Unified 控制契约 v1](contracts/UNIFIED_CONTROL_PLANE_V1.md)、
[正式 App 接入方案](implementation/UNIFIED_APP_CONTROL_PLANE_PLAN.md)。
这些新增接口尚未注册或实现；本文继续记录既有 Legacy 兼容合同，
不以多路提案改写已发布方法、事件或数值 ID。

登记修订以 [AXTP 扩展请求 r1](contracts/AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md) 为准。
第二批配置字段、生效/保存语义及后续验收见
[P1 配置接口计划](implementation/UNIFIED_PRESENTATION_SETTINGS_PLAN.md)，同为未实施提案。
当前 cpp-runtime 实际锁定 spec/v0.15.0；下文 0.13.0 为本文件历史版本背景，
不能用它替代实际 spec lock，也不能直接采用 r0 未登记的方法/聚合事件形状。

本文档记录 NearCast 顶层 ControlPlane 默认在 `ws://127.0.0.1:7020/` 上应实现的 `cast.*` 控制协议方案。协议面按 AXTP `spec/v0.13.0` 的 `cast` domain 收敛：`cast.getStatus` 只做当前快照查询，持续变化由 feature-specific events 表达；示例 payload 默认只填写 AXTP schema 的 required 字段，optional 字段只在文字里说明。

已退役的 HID 7010 AXTP media bridge 不再属于产品接口。本文也不描述 UxPlay 内部 `--airplay-ws-port`。

ControlPlane 兼容基线是 `v0.1.65` tag 和已安装 v0.1.65 的运行态行为；后续实现不应回退该版本已经可用的 HID flow/audio/window、PIN getter/event、session/backend/status 能力。

## 1. 传输与会话

### 1.1 WebSocket 地址

```text
ws://127.0.0.1:7020/
```

ControlPlane 在 Legacy 和 Unified 中均默认只监听本机回环地址。
Unified 可用 `cast.getReceiverSettings` 读取正在使用和下次启动的端口与监听范围。
使用 `cast.setReceiverSettings` 持久化 `controlPort` 或 `controlListenOnLan`，重启后生效。
读取、保存和恢复使用 [AXTP 接收端启动配置规范](../third_party/axent/third_party/axtp/specs/46-cast-settings.md#receiver-startup-preferences) 中注册的 JSON RPC。
字段和恢复流程见 [RX 设备配置](contracts/RX_RECEIVER_SETTINGS.md)。
也可通过显式启动参数为本次运行开启局域网监听。

```powershell
.\nearcast.exe --profile unified --control-lan
.\nearcast.exe --profile unified --control-bind 0.0.0.0 --control-port 7020
.\Run-NearCast.bat -r -lan -protocols "hid,airplay,webcast" --airplay-password
```

远端机器连接时使用接收端真实局域网地址，例如 `ws://192.168.1.20:7020/`。`--control-bind local|localhost|loopback` 会归一化为 `127.0.0.1`，`--control-bind lan|any|all` 会归一化为 `0.0.0.0`。端口占用时 NearCast 记录错误，但 HID/AirPlay 接收能力继续运行。当前未实现鉴权，LAN 调试需要可信网络，并可能需要 Windows 防火墙放行 nearcast 或 TCP 7020。

### 1.2 AXTP JSON envelope

当前 WebSocket payload 使用 AXTP WebSocket JSON profile，不是标准 JSON-RPC 2.0。

通用字段：

- `sid`：会话 id。客户端 identify 前为空字符串；identify 后使用服务端返回值。
- `op`：AXTP RPC 操作码。
- `d`：业务数据对象。

当前相关 op：

| op | 名称 | 方向 | 说明 |
| --- | --- | --- | --- |
| `0` | `Hello` | server -> client | 连接建立后服务端自动发送 |
| `2` | `Identify` | client -> server | 客户端必须先 identify |
| `3` | `Identified` | server -> client | identify 成功 |
| `6` | `Event` | server -> client | feature-specific 事件推送 |
| `7` | `Request` | client -> server | 方法调用 |
| `8` | `RequestResponse` | server -> client | 方法响应 |

### 1.3 握手

服务端 hello 示例：

```json
{
  "sid": "",
  "op": 0,
  "d": {
    "axtpVersion": "0.13.0"
  }
}
```

客户端 identify 请求：

```json
{
  "sid": "",
  "op": 2,
  "d": {
    "randomSeed": 1,
    "eventMasks": "cast.*"
  }
}
```

`eventMasks="cast.*"` 可以订阅所有 `cast` 事件。客户端也可以收窄到 `cast.session*`、`cast.audioChanged`、`cast.pinCode*`、`cast.windowChanged`、`cast.backendChanged`、`cast.flowControlChanged`。

服务端 identified 响应：

```json
{
  "sid": "1",
  "op": 3,
  "d": {}
}
```

后续所有 request 都使用 identified 返回的 `sid`。

### 1.4 请求与响应格式

请求：

```json
{
  "sid": "1",
  "op": 7,
  "d": {
    "id": 1001,
    "method": "cast.getStatus",
    "params": {}
  }
}
```

成功响应：

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 1001,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {}
  }
}
```

失败响应示例：

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 1002,
    "status": {
      "ok": false,
      "code": 12,
      "msg": "INVALID_ARGUMENT"
    }
  }
}
```

未 identify 就请求会返回 `CONTROL_OPEN_REQUIRED`；客户端应始终先完成 identify。

## 2. 设计原则

1. `cast.getStatus` 是 snapshot-only。它用于 UI 初始加载、控制端重连、事件丢失后的校准，不承担热插拔、会话、PIN、窗口、音频、backend、流控的持续事件总线职责。
2. 持续变化必须通过 feature-specific events 表达，例如 `cast.sessionStarted`、`cast.pinCodeRequired`、`cast.windowChanged`。
3. 每个 method response 和 event payload 默认只保证 AXTP schema required 字段。可选字段可以在实现有可靠数据时返回，但客户端不能依赖它们一定存在。
4. 业务失败优先通过 AXTP response `status.ok=false` 和错误码表达，不再用旧的 `{ supported:false, reason, capability }` wrapper 伪装成成功 result。
5. `cast.statusChanged` 不属于 AXTP `spec/v0.13.0` 的正式事件。旧 build 如果仍发送它，只能作为 legacy 兼容信号，新客户端不应订阅或依赖。

## 3. 方法列表

| 方法名 | AXTP method ID | Response schema | Required response fields |
| --- | ---: | --- | --- |
| `cast.getSession` | `0x1601` | `CastSessionState` | `receiverState`, `receiverPhase` |
| `cast.stopSession` | `0x1602` | `CastStopSessionResult` | `accepted`, `receiverPhase` |
| `cast.getAirPlayName` | `0x1603` | `CastAirPlayNameState` | `displayName`, `publishState` |
| `cast.setAirPlayName` | `0x1604` | `CastAirPlayNameState` | `displayName`, `publishState` |
| `cast.getAudio` | `0x1605` | `CastAudioState` | `enabled`, `muted`, `effectivePlayback`, `audioDelayMs` |
| `cast.setAudio` | `0x1606` | `CastAudioState` | `enabled`, `muted`, `effectivePlayback`, `audioDelayMs` |
| `cast.setMuted` | `0x1607` | `CastAudioState` | `enabled`, `muted`, `effectivePlayback`, `audioDelayMs` |
| `cast.getPinCodeConfig` | `0x1608` | `CastPinCodeConfig` | `enabled`, `hasPinCode` |
| `cast.setPinCodeConfig` | `0x1609` | `CastPinCodeConfig` | `enabled`, `hasPinCode` |
| `cast.setPinCode` | `0x160A` | `CastPinCodeConfig` | `enabled`, `hasPinCode` |
| `cast.getWindowState` | `0x160B` | `CastWindowState` | `hasWindow`, `visible`, `mode`, `fullscreen`, `alwaysOnTop` |
| `cast.setWindowState` | `0x160C` | `CastWindowState` | `hasWindow`, `visible`, `mode`, `fullscreen`, `alwaysOnTop` |
| `cast.getBackendStatus` | `0x160D` | `CastBackendStatus` | `backendType`, `state`, `discoverable`, `restartInProgress` |
| `cast.restartBackend` | `0x160E` | `CastRestartBackendResult` | `accepted`, `backendType`, `state`, `activeSessionEnded` |
| `cast.getFlowControlState` | `0x160F` | `CastFlowControlState` | `targetRenderFps`, `dropMode`, `videoQueueFrames`, `lateFrameThresholdMs`, `overlayEnabled` |
| `cast.setRenderFps` | `0x1610` | `CastFlowControlState` | `targetRenderFps`, `dropMode`, `videoQueueFrames`, `lateFrameThresholdMs`, `overlayEnabled` |
| `cast.setFlowPolicy` | `0x1611` | `CastFlowControlState` | `targetRenderFps`, `dropMode`, `videoQueueFrames`, `lateFrameThresholdMs`, `overlayEnabled` |
| `cast.getStatus` | `0x1612` | `CastStatus` | `receiver`, `sampledAt` |
| `cast.setAudioDelay` | `0x1613` | `CastAudioState` | `enabled`, `muted`, `effectivePlayback`, `audioDelayMs` |
| `cast.setVideoStreamParams` | `0x1614` | `CastSetVideoStreamParamsResult` | `accepted`, `state`, `sourceVideo` |

旧版 `cast.subscribeEvents` 不再作为正式 `cast` feature。事件订阅应通过 identify 的 `eventMasks` 或底层 AXTP 订阅机制表达；如果运行时仍保留 `cast.subscribeEvents` 兼容入口，它只能返回 feature-specific event 列表，不得继续声明 `cast.statusChanged`。

## 4. `cast.getStatus`

`cast.getStatus` 返回当前接收端快照，主要用于初始加载、重连和事件丢失后的校准。它不是订阅入口，不触发持续状态事件。

### 4.1 请求参数

`CastGetStatusParams` 没有 required 字段。

```json
{}
```

可选字段：

- `include`：指定需要的 section，例如 `["session", "window", "backend"]`。
- `includeSensitive`：是否请求敏感摘要字段。即使为 `true`，服务端仍需按权限和可见性策略决定是否返回明文。

### 4.2 最小响应

`CastStatus` 只要求 `receiver` 和 `sampledAt`。示例只填写 required 字段：

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 1,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "receiver": {
        "role": "receiver",
        "protocols": ["hid", "airplay"],
        "state": "ready",
        "receiverPhase": "idle"
      },
      "sampledAt": "2026-06-25T06:30:00Z"
    }
  }
}
```

### 4.3 Optional sections

`CastStatus` 可以按需附加以下 section，但它们不是 required 字段：

| Section | Schema | Section 内 required 字段 |
| --- | --- | --- |
| `session` | `CastSessionStatusSummary` | 无 |
| `pinCode` | `CastPinCodeStatusSummary` | `enabled`, `hasPinCode` |
| `audio` | `CastAudioState` | `enabled`, `muted`, `effectivePlayback`, `audioDelayMs` |
| `window` | `CastWindowState` | `hasWindow`, `visible`, `mode`, `fullscreen`, `alwaysOnTop` |
| `backend` | `CastBackendStatus` | `backendType`, `state`, `discoverable`, `restartInProgress` |
| `flowControl` | `CastFlowControlState` | `targetRenderFps`, `dropMode`, `videoQueueFrames`, `lateFrameThresholdMs`, `overlayEnabled` |

客户端不应依赖旧版 `activeSource`、`sources.hid`、`sources.airplay` 这类 ControlPlane 聚合树。当前前台状态应由 `cast.getSession` 与 feature-specific events 判断；需要全量重新校准时再调用 `cast.getStatus`。

HID 多设备状态位于 `deviceInventory`：`selectedKey` 是当前 NearCast
产品选择，`activeLeaseKey` 是实际持有媒体租约的设备；投屏期间如果检测到
更新的可用 NA20，`pendingSelectionKey` 会暂存待切换 Endpoint，直到
`source_disconnected`、`cast.stopSession` 或媒体 terminal/closed 信号后才应用。
这些字段是诊断和状态校准用的可选字段，不改变单租约/单渲染管道约束。

## 5. Session 与 AirPlay 名称

### 5.1 `cast.getSession`

请求参数无 required 字段。响应最小字段：

```json
{
  "receiverState": "ready",
  "receiverPhase": "rendering"
}
```

可选字段包括 `sessionId`、`sessionState`、`protocol`、`airPlayName`、`source`、`media`、`backendState`、`reason`、`authRequired`、`updatedAt`。

### 5.2 `cast.stopSession`

请求参数无 required 字段，`reason` 可选。响应最小字段：

```json
{
  "accepted": true,
  "receiverPhase": "stopping"
}
```

无活动会话时仍返回 `CastStopSessionResult`，例如 `accepted=false`、`receiverPhase="idle"`；不再使用旧的 `{ reason:"no-active-session" }` wrapper 作为唯一事实源。

### 5.3 `cast.getAirPlayName`

请求参数为空。响应最小字段：

```json
{
  "displayName": "nearcast",
  "publishState": "published"
}
```

### 5.4 `cast.setAirPlayName`

`CastSetAirPlayNameParams` required 字段是 `displayName`；`apply` 可选。

```json
{
  "displayName": "nearcast-test"
}
```

响应仍为 `CastAirPlayNameState`，最小字段：

```json
{
  "displayName": "nearcast-test",
  "publishState": "republishing"
}
```

AirPlay 认证中或投屏中如果不允许立即改名，应通过 AXTP response `status.ok=false` 或 `publishState="pending"/"failed"` 等协议字段表达，不再新增 ad hoc wrapper 字段。

AirPlay 应用新名称后，RX 会同步更新 WebCast Local 的 `_nearcast._tcp` 服务实例、TXT `display` 和房间名称。WebCast Cloud 会等发送端离开后，用新名称重建空闲房间并更新投屏码。响应中的 `publishState` 表示 AirPlay 的发布状态。

## 6. Audio

### 6.1 `cast.getAudio`

请求参数无 required 字段。响应最小字段：

```json
{
  "enabled": false,
  "muted": false,
  "effectivePlayback": false,
  "audioDelayMs": 0,
  "supportsAudioDelay": true,
  "defaultAudioDelayMs": 0,
  "maxAudioDelayMs": 1000
}
```

### 6.2 `cast.setAudio`

`CastSetAudioParams` required 字段是 `enabled`。

```json
{
  "enabled": true
}
```

响应最小字段：

```json
{
  "enabled": true,
  "muted": false,
  "effectivePlayback": true,
  "audioDelayMs": 0
}
```

### 6.3 `cast.setMuted`

`CastSetMutedParams` required 字段是 `muted`。

```json
{
  "muted": true
}
```

响应最小字段：

```json
{
  "enabled": true,
  "muted": true,
  "effectivePlayback": false,
  "audioDelayMs": 0
}
```

### 6.4 `cast.setAudioDelay`

`CastSetAudioDelayParams` required 字段是 `audioDelayMs`，范围是 `0..1000`，单位毫秒。`0` 表示不额外延迟音频；默认值是 `0`。如需让接收端音频播放相对视频保留一个可调偏置，可以显式设置为 `250` 或其它现场验证值。

```json
{
  "audioDelayMs": 250
}
```

NearCast 当前在 HID runtime 中支持该方法，调用后会立即更新当前 WASAPI 音频 delay FIFO，并写回 HID runtime options 供后续 HID 会话沿用。AirPlay/UVC 当前返回 AXTP `NOT_SUPPORTED` 或 `UNAVAILABLE`，不会改变 UxPlay/GStreamer 音频路径。

响应仍是 `CastAudioState`：

```json
{
  "enabled": true,
  "muted": false,
  "effectivePlayback": true,
  "audioDelayMs": 250,
  "supportsAudioDelay": true,
  "defaultAudioDelayMs": 0,
  "maxAudioDelayMs": 1000
}
```

如果同时需要启动初始值和运行时调参：启动时用 `--hid-audio-delay-ms <0..1000>`，运行时用 `cast.setAudioDelay`。运行时控制不会回写命令行，只影响当前进程内的 HID runtime 配置。

## 7. PIN Code

### 7.1 `cast.getPinCodeConfig`

Unified 当前实现补充见 [Current AirPlay / WebCast codes](contracts/CURRENT_CAST_CODES.md)：
`protocol=airplay/webcast` 区分码的所有者；`includeSecret=true` 与旧
`includeSensitive=true` 均支持。查询当前可用码，变更使用原 PIN events 通知。

请求参数无 required 字段。响应最小字段：

```json
{
  "enabled": true,
  "hasPinCode": true
}
```

可选字段包括 `pinCode`、`pinDisplay`、`generatedBy`、`visibility`、`expiresAt`、`redactionRequired`、`changedFields`、`updatedAt`、`redacted`。`cast.getPinCodeConfig` 和 `cast.getStatus` 默认不返回明文 PIN；显式 `includeSensitive=true` 时才会返回。事件路径中，`cast.pinCodeRequired` 和 `cast.pinCodeChanged` 可以携带明文 `pinCode`，客户端必须按 `redactionRequired=true` 处理日志和 UI 脱敏。

### 7.2 `cast.setPinCodeConfig`

请求参数无 required 字段。实现可用可选字段调整 `enabled`、`pinDisplay`、`visibility` 等策略。响应最小字段：

```json
{
  "enabled": true,
  "hasPinCode": true
}
```

### 7.3 `cast.setPinCode`

`CastSetPinCodeParams` required 字段是 `pinCode`。

```json
{
  "pinCode": "1234"
}
```

响应最小字段：

```json
{
  "enabled": true,
  "hasPinCode": true
}
```

## 8. Window

### 8.1 `cast.getWindowState`

请求参数为空。响应最小字段：

```json
{
  "hasWindow": true,
  "visible": true,
  "mode": "fullscreen",
  "fullscreen": true,
  "alwaysOnTop": false
}
```

`bounds` 是当前窗口位置的唯一协议字段，但它是 optional；不再暴露 `previousNormalBounds` 或 `restoredBounds`。

### 8.2 `cast.setWindowState`

`CastSetWindowStateParams` 没有 required 字段。实现可以接受 `mode`、`fullscreen`、`alwaysOnTop`、`bounds`、`applyWhenNoWindow` 等 optional 字段。

NearCast 当前支持 HID 渲染窗口和 AirPlay/UxPlay native 渲染窗口的远程拉起：传入 `alwaysOnTop: true` 时，接收端会执行一次 raise-once 动作。全屏投屏窗口会先按所在显示器的 monitor bounds 校正窗口区域，再短暂置顶并恢复为非 topmost；这不是持续保持窗口置顶，因此响应中的 `alwaysOnTop` 仍为 `false`。`alwaysOnTop: false` 当前只作为 no-op 兼容输入处理。

Unified 共享窗口也支持同一调用。窗口启动时隐藏；`alwaysOnTop:true` 可以主动显示
隐藏窗口、还原最小化并前置一次，覆盖手动隐藏/最小化状态，也可在没有媒体时显示
投屏码。保留当前最大化/全屏状态，不重启媒体或改变逐路音频/投屏状态。响应来自实际
窗口事实；`mode` 仍只使用协议允许的 `normal/fullscreen`，无原生标题栏不等于全屏。
Unified 暂不支持同一请求中的 `mode/fullscreen/bounds` 修改，返回 not_supported，
不会忽略这些已知字段后宣称成功。该接入没有增加 wire 方法或 capability。

```json
{
  "alwaysOnTop": true
}
```

响应仍是 `CastWindowState`，最小字段：

```json
{
  "hasWindow": true,
  "visible": true,
  "mode": "fullscreen",
  "fullscreen": true,
  "alwaysOnTop": false
}
```

## 9. Backend

### 9.1 `cast.getBackendStatus`

请求参数无 required 字段。响应最小字段：

```json
{
  "backendType": "uxplay",
  "state": "ready",
  "discoverable": true,
  "restartInProgress": false
}
```

`discoverable` 在当前 NearCast AirPlay 实现里仍主要表示 runtime 是否运行；后续 DNSSD/Bonjour advertising 健康度应进入 backend optional diagnostics 或独立 discovery 状态，而不是塞进 `cast.statusChanged`。

### 9.2 `cast.restartBackend`

请求参数无 required 字段。响应最小字段：

```json
{
  "accepted": true,
  "backendType": "uxplay",
  "state": "restarting",
  "activeSessionEnded": false
}
```

## 10. Flow Control

### 10.1 `cast.getFlowControlState`

请求参数无 required 字段。响应最小字段：

```json
{
  "targetRenderFps": 10,
  "dropMode": "drop-late",
  "videoQueueFrames": 0,
  "videoQueueLimitFrames": 122,
  "maxQueueLatencyMs": 500,
  "maxObservedVideoQueueFrames": 0,
  "lateFrameThresholdMs": 120,
  "overlayEnabled": false
}
```

HID may include queue diagnostics. `videoQueueFrames` is the current queue length, `videoQueueLimitFrames` is the current effective MediaCore frame-count guard, and `maxObservedVideoQueueFrames` is the maximum observed queue length since MediaCore start. With the current default `maxVideoFrames=0`, the guard is auto-derived from `maxQueueLatencyMs` as an internal memory/abnormal-pressure guard; clients should use `maxQueueLatencyMs`, `queueLatencyMs`, `frontQueueAgeMs`, `frontLateMs`, and `queueSpanMs` as the primary latency policy fields. `frontQueueAgeMs` is wall-clock residence of the head AU and is deliberately independent from mapped media-clock lateness and cursor span. Legacy `videoQueueDepth` may still appear for compatibility; new clients should prefer `maxObservedVideoQueueFrames`.

HID realtime flow-control adds optional fields: `mode` (`off` / `conservative` / `realtime`), `maxQueueLatencyMs`, `catchUpRecoveryBufferMs`, `queueLatencyMs`, `frontQueueAgeMs`, `frontLateMs`, `queueSpanMs`, `catchUps`, `lastCatchUpDroppedFrames`, `waitingForVideoKeyframe`, `hidQueuedReports`, `hidDrainMode`, `lastHidDrainPasses`, `hidPlugRemovals`, `hidPlugArrivals`, `hidHotplugRemovals`, and `hidHotplugArrivals`. These fields are diagnostics and runtime policy state, not required fields for generic clients. `catchUpTriggerMs` is accepted only as an input compatibility alias for `maxQueueLatencyMs`; it is not returned as a separate policy field.

When the HID render backend is selectable, the same snapshot may include
`configuredRenderBackend`, `effectiveRenderBackend`, `fallbackReason`,
`fallbackCount`, `fallbackEpoch`, `pipelineState`, `pipelineCaps`,
`pipelineMemoryType`, `pipelineGpuAdapter`, `pipelineGpuAdapterLuid`,
`gpuMemoryBudgetBytes`, `gpuMemoryUsageBytes`, `deviceRemovedReason`,
`gstreamerVersion`, `appsrcBackpressure`, `submitted`, `decoded`, `rendered`,
`backendDropped`, `qos`, `sourceToSubmitMs`, `submitToDecodeMs`, and
`decodeToPresentMs`. A configured `gstreamer-d3d11` with effective
`mf-d3d11` means startup/session-boundary fallback; clients must use the
effective field when presenting current behavior.

HID lifecycle diagnostics also include `mediaLifecycleVideoOpened`,
`mediaLifecycleAudioOpened`, `mediaLifecycleVideoClosed`, and
`mediaLifecycleAudioClosed`. The overlay derives its per-kind reopen count by
subtracting the first Opened event; Closed counts include same-ID generation
replacement fences.

AirPlay `cast.getFlowControlState` is a minimal successful snapshot for debugger/status parity. It does not mean AirPlay exposes the HID MediaCore flow policy or accepts flow setters.

### 10.2 `cast.setRenderFps`

`CastSetRenderFpsParams` required 字段是 `fps`。NearCast 当前支持对 HID 渲染器动态生效，不需要重启进程、HID 会话或渲染窗口；AirPlay 仍由 UxPlay native window 渲染，调用时返回 `NOT_SUPPORTED`。`fps=0` 表示取消上限，当前实现接受范围是 `0..240`。启动时推荐使用 `--hid-fps-cap <0..240>` 设置 HID 初始 `targetRenderFps`；旧脚本也可继续使用兼容别名 `--fps-cap`。进程运行后，本接口会覆盖当前 cap。GStreamer HID 路径由视频 feeder thread 设置 `d3d11videosink::throttle-time`（`0` 或 `GST_SECOND/fps`）；它只限制 sink 的呈现节奏，不使用 `videorate`、`identity` 或 pad-drop，也不会降低 encoded decoder 的输入负载。

```json
{
  "source": "hid",
  "fps": 10
}
```

响应仍是 `CastFlowControlState`，最小字段同 `cast.getFlowControlState`。例如：

```json
{
  "targetRenderFps": 10,
  "dropMode": "drop-late",
  "videoQueueFrames": 0,
  "videoQueueLimitFrames": 122,
  "maxQueueLatencyMs": 500,
  "maxObservedVideoQueueFrames": 0,
  "lateFrameThresholdMs": null,
  "overlayEnabled": false,
  "source": "hid"
}
```

### 10.3 `cast.setFlowPolicy`

`CastSetFlowPolicyParams` 没有 required 字段。HID 当前接受 `mode`、`targetRenderFps`/`fps`、`videoQueueLimitFrames`/`maxVideoFrames`、`maxQueueLatencyMs`、`catchUpRecoveryBufferMs` 等 optional 字段。`catchUpTriggerMs` 仍接受为兼容别名，写入 `maxQueueLatencyMs`；同一次请求同时传 `catchUpTriggerMs` 和 `maxQueueLatencyMs` 时，`maxQueueLatencyMs` 优先。响应中不再把 `catchUpTriggerMs` 作为独立字段返回。响应仍是 `CastFlowControlState`，最小字段同 `cast.getFlowControlState`。`videoQueueDepth` 是旧字段名，后续策略写入不应再优先使用。

HID `mode` 可取：

- `off`：尽量复现旧队列策略，用于 A/B 对比或紧急回退。
- `conservative`：默认值；明显落后时追到较新的 keyframe，避免延迟不可恢复。
- `realtime`：更积极按 `maxQueueLatencyMs` 追实时，优先低延迟。

示例：

```json
{
  "source": "hid",
  "mode": "realtime",
  "targetRenderFps": 0,
  "videoQueueLimitFrames": 16,
  "maxQueueLatencyMs": 500,
  "catchUpRecoveryBufferMs": 20
}
```

AirPlay 与 UVC 当前不使用 HID MediaCore flow policy，调用时返回 AXTP `NOT_SUPPORTED` 或 `UNAVAILABLE`。

### 10.4 `cast.setVideoStreamParams`

此方法配置 NT10/source encoder 的目标帧率，不是本地渲染帧率。HID 请求立即返回 `pending`；活动视频流由 Axent 按 `video.closeStream(reason=encodingReconfigure)`、等待 terminal、再携带新 `frameRate` 调用 `video.openStream` 的顺序异步重建。音频流不重启。无活动视频流时直接 open。

```json
{
  "source": "hid",
  "frameRate": 15
}
```

重置为 source/profile 默认值：

```json
{
  "source": "hid",
  "resetFields": ["frameRate"]
}
```

成功响应示例：

```json
{
  "accepted": true,
  "state": "pending",
  "sessionId": "hid-session-1",
  "reconfigureId": "vr-1",
  "previousStreamId": 4097,
  "sourceVideo": {
    "sessionId": "hid-session-1",
    "source": "wireless_cast",
    "desiredFrameRate": 15,
    "state": "closing",
    "phase": "closing",
    "rollbackApplied": false,
    "changedFields": ["frameRate"]
  }
}
```

最终 `closing`、`opening`、`streaming`、`rolledBack` 或 `failed` 状态通过 `cast.flowControlChanged` 发布，也可在 `cast.getFlowControlState` / `cast.getStatus.flowControl.sourceVideo` 中恢复查询。可选 `sessionId` 必须匹配当前 HID session。空请求、`frameRate=0`、set/reset 冲突和非法 reset 字段返回 `INVALID_ARGUMENT`；本版本不支持 `bitrateKbps`，返回 `MEDIA_BITRATE_UNSUPPORTED (0x0806)`；AirPlay 返回 `NOT_SUPPORTED`。

启动参数 `--hid-video-frame-rate <1..4294967295>` 为首次 open 和每次 AXTP 重连的新 session 设置默认 encoder 帧率。它与 `--hid-fps-cap` / `cast.setRenderFps` 的本地 renderer cap 是两套独立控制。

## 11. 事件模型

正式事件列表如下。事件 payload 只保证 required 字段；optional 上下文可以按实现能力附加，但客户端必须能在 optional 字段缺失时工作。

| 事件名 | AXTP event ID | Event schema | Required payload fields |
| --- | ---: | --- | --- |
| `cast.sessionIncoming` | `0x1601` | `CastSessionIncomingEvent` | `receiverPhase` |
| `cast.sessionStateChanged` | `0x1602` | `CastSessionStateChangedEvent` | `receiverPhase` |
| `cast.sessionStarted` | `0x1603` | `CastSessionStartedEvent` | `sessionId`, `receiverPhase` |
| `cast.sessionStopped` | `0x1604` | `CastSessionStoppedEvent` | `receiverPhase` |
| `cast.sessionFailed` | `0x1605` | `CastSessionFailedEvent` | `receiverPhase` |
| `cast.audioChanged` | `0x1606` | `CastAudioChangedEvent` | `changedFields`, `state` |
| `cast.pinCodeChanged` | `0x1607` | `CastPinCodeChangedEvent` | `changedFields`, `config`；可带 `pinCode` |
| `cast.pinCodeRequired` | `0x1608` | `CastPinCodeRequiredEvent` | `config`, `pinCode` |
| `cast.pinCodeAuthFailed` | `0x1609` | `CastPinCodeAuthFailedEvent` | 无 |
| `cast.windowChanged` | `0x160A` | `CastWindowChangedEvent` | `changedFields`, `state` |
| `cast.backendChanged` | `0x160B` | `CastBackendChangedEvent` | `changedFields`, `state` |
| `cast.flowControlChanged` | `0x160C` | `CastFlowControlChangedEvent` | `changedFields`, `state` |

### 11.1 Event envelope 示例

```json
{
  "sid": "1",
  "op": 6,
  "d": {
    "event": "cast.windowChanged",
    "data": {
      "changedFields": ["mode", "fullscreen"],
      "state": {
        "hasWindow": true,
        "visible": true,
        "mode": "normal",
        "fullscreen": false,
        "alwaysOnTop": false
      }
    }
  }
}
```

`state` 内部也只保证对应 state schema 的 required 字段。事件丢失或客户端发现状态不一致时，按需调用对应 `get*` 方法，或最终调用 `cast.getStatus` 做快照校准。

### 11.2 不再使用 `cast.statusChanged`

`cast.statusChanged` 旧方案把热插拔、会话变化、PIN、窗口、音频、backend、流控统计都塞进一个聚合快照事件，维护成本高，也让 `changedSections` 很难保证准确。新方案中：

- HID/设备热插拔影响 backend/session 时，用 `cast.backendChanged`、`cast.sessionStateChanged` 或 `cast.sessionStopped`。
- AirPlay PIN 弹窗用 `cast.pinCodeRequired`，事件会携带当前可输入的明文 `pinCode`；PIN 值或配置变化用 `cast.pinCodeChanged`，也可以携带新的明文 `pinCode`。
- 投屏开始/停止用 `cast.sessionStarted` / `cast.sessionStopped`。
- 窗口变化用 `cast.windowChanged`。
- 音频变化用 `cast.audioChanged`。
- 流控低频统计或策略变化用 `cast.flowControlChanged`。
- `cast.audioChanged`、`cast.windowChanged`、`cast.backendChanged`、`cast.flowControlChanged` 不是 AirPlay 专属，HID 投屏也会使用；ControlPlane 不应因为 active source 从 AirPlay 切回 HID fallback 或从空闲切到 AirPlay 而批量发送这些事件，只有同一 active source 内的真实 feature 状态变化才发送。
- 客户端需要重新同步世界状态时调用 `cast.getStatus`，而不是等待一个大而全的 status event。

## 12. 兼容与迁移

- 旧版 NearCast 本地 `0x7F20` 到 `0x7F28` method ID 不是 AXTP `spec/v0.13.0` 的 cast domain 合同 ID。新实现应按第 3 节的 `0x1601` 到 `0x1614` 对齐；旧 ID 只能作为兼容桥接。
- 旧版 `cast.requestKeyFrame` 不属于当前正式 cast 控制面。若 HID 调试路径仍需要它，应放在 HID/flow-control 扩展或调试 API 中，不应作为通用 `cast.*` 必填能力。
- 旧版 ControlPlane 文档中的 `activeSource`、`sources.hid`、`sources.airplay`、`supported`、`notApplicable`、`reason`、`capability` 等聚合/兼容字段不属于 AXTP `spec/v0.13.0` required 字段。新实现不应把它们作为正式协议必填输出。
- 旧版 `cast.subscribeEvents` 可以保留为兼容 shim，但返回事件列表必须是 feature-specific events，不能再声明 `cast.statusChanged`。
- 当前运行时如果还没有实现某个正式 method，应返回 AXTP error status，例如 `UNAVAILABLE` 或 `UNSUPPORTED`，而不是返回一个非 schema 的成功 result。
- Optional 字段不是禁止返回；它们只是不应成为跨端实现的最低依赖。下游 SDK 和 UI 应按 required 字段建立基础状态机，再按能力使用 optional 字段。
- `axtp-cpp-runtime` 包版本可以通过 hello 或单独 diagnostics 暴露；不要把 runtime 包版本强塞进 `cast.getStatus` 的 required 路径。

## 13. 测试脚本最小示例

下面的 PowerShell 片段用于人工验证握手、请求和 feature-specific 事件。示例仍使用 `eventMasks="cast.*"`，但不再期待 `cast.statusChanged`。

```powershell
$ct = [Threading.CancellationToken]::None
$ws = [System.Net.WebSockets.ClientWebSocket]::new()
$ws.ConnectAsync([Uri]"ws://127.0.0.1:7020/", $ct).GetAwaiter().GetResult()

function Receive-Text {
  $buffer = New-Object byte[] 65536
  $seg = [ArraySegment[byte]]::new($buffer)
  $ms = [System.IO.MemoryStream]::new()
  do {
    $r = $ws.ReceiveAsync($seg, $ct).GetAwaiter().GetResult()
    if ($r.Count -gt 0) { $ms.Write($buffer, 0, $r.Count) }
  } while (-not $r.EndOfMessage)
  [Text.Encoding]::UTF8.GetString($ms.ToArray())
}

function Send-Text($obj) {
  $json = $obj | ConvertTo-Json -Depth 50 -Compress
  $bytes = [Text.Encoding]::UTF8.GetBytes($json)
  $ws.SendAsync(
    [ArraySegment[byte]]::new($bytes),
    [Net.WebSockets.WebSocketMessageType]::Text,
    $true,
    $ct
  ).GetAwaiter().GetResult()
}

$hello = Receive-Text | ConvertFrom-Json
$hello

Send-Text @{ sid=""; op=2; d=@{ randomSeed=1; eventMasks="cast.*" } }
$identified = Receive-Text | ConvertFrom-Json
$sid = $identified.sid

$script:rid = 0
function Invoke-Cast($method, $params=@{}) {
  $script:rid++
  Send-Text @{ sid=$sid; op=7; d=@{ id=$script:rid; method=$method; params=$params } }
  do {
    $msg = Receive-Text | ConvertFrom-Json
    if ($msg.op -eq 6) {
      "EVENT: " + ($msg | ConvertTo-Json -Depth 50 -Compress)
    }
  } while ($msg.op -ne 8 -or $msg.d.id -ne $script:rid)
  $msg.d
}

Invoke-Cast "cast.getStatus" @{} | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getSession" @{} | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getPinCodeConfig" @{ includeSensitive=$true } | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getWindowState" @{} | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getBackendStatus" @{ source="hid" } | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getBackendStatus" @{ source="airplay" } | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getFlowControlState" @{ source="hid" } | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getFlowControlState" @{ source="airplay" } | ConvertTo-Json -Depth 50
```

## 13.1 当前实现状态（2026-07-16）

- NearCast ControlPlane 已切换到 AXTP `spec/v0.13.0` 的正式 `cast.*` method ID：`0x1601` 到 `0x1614`。
- `cast.getStatus` 返回快照，不再作为事件聚合模型；代码层不再发送 `cast.statusChanged`。
- 状态变化事件已迁移为 feature-specific events：`cast.sessionStateChanged`、`cast.sessionStarted`、`cast.sessionStopped`、`cast.pinCodeRequired`、`cast.pinCodeChanged`、`cast.audioChanged`、`cast.windowChanged`、`cast.backendChanged`、`cast.flowControlChanged`。
- 旧 `cast.subscribeEvents` 仅作为兼容 shim 保留，返回 feature-specific event 列表，不再声明 `cast.statusChanged`。
- `cast.requestKeyFrame` 不再注册为通用 `cast.*` 控制方法；HID 内部仍保留 `video.requestKeyFrame` 路径。
- `cast.setRenderFps` 已接入 HID runtime，包括 embedded Axent HID source，可运行时调整 HID present FPS cap；AirPlay 返回 AXTP `NOT_SUPPORTED`。
- `cast.setFlowPolicy` 已接入 HID runtime，包括 embedded Axent HID source，可运行时调整 HID flow mode、队列帧数上限、队列时延预算和 catch-up 参数；AirPlay/UVC 返回 AXTP `NOT_SUPPORTED` 或 `UNAVAILABLE`。
- `cast.setAudioDelay` 已接入 HID runtime，可运行时调整接收端音频播放偏置；AirPlay/UVC 返回 AXTP `NOT_SUPPORTED` 或 `UNAVAILABLE`。
- `cast.setVideoStreamParams` 已通过 Axent 接入 NT10/source encoder `frameRate` 重配置；活动视频异步 close/terminal/open，AirPlay 返回 `NOT_SUPPORTED`，`bitrateKbps` 返回 `MEDIA_BITRATE_UNSUPPORTED`。
- `cast.setWindowState` 已接入 HID runtime 和 AirPlay/UxPlay native window，当前支持 `alwaysOnTop:true` 触发一次性拉起窗口；全屏窗口会校正到 monitor bounds，但不表示持续置顶。
- `cast.setAudio`、`cast.setMuted`、`cast.setPinCodeConfig`、`cast.setPinCode`、`cast.restartBackend` 当前返回 AXTP `NOT_SUPPORTED`，等待后续迭代接入真实控制能力。

### 13.2 本地 smoke 验证结果（2026-06-25）

启动命令：

```powershell
.\build\Release\nearcast.exe --log --source all --airplay-name nearcast-cp-smoke
```

验证结果：

- `hello.d.axtpVersion` 返回 `0.11.0`。
- `cast.getStatus` 返回 `status.ok=true`，`activeProtocol="none"`。
- 无 HID/AirPlay 投屏流时，`cast.getStatus.result.window` 与 `cast.getWindowState.result` 均返回 `hasWindow=false`、`visible=false`、`fullscreen=false`。
- `cast.getBackendStatus({"source":"hid"})` 返回 `backendType="hid-axtp"`、`state="device-waiting"`、`connected=false`。
- `cast.getBackendStatus({"source":"airplay"})` 返回 `backendType="uxplay"`、`state="ready"`、`discoverable=true`、`displayName="nearcast-cp-smoke"`。
- `cast.getFlowControlState({"source":"hid"})` 返回 required 字段：`targetRenderFps`、`dropMode`、`videoQueueFrames`、`lateFrameThresholdMs`、`overlayEnabled`；HID 还会返回 `mode`、`videoQueueLimitFrames`、`maxObservedVideoQueueFrames`、`queueLatencyMs`、`catchUps` 和 `hidQueuedReports` 等诊断字段。
- `cast.getFlowControlState({"source":"airplay"})` 返回最小成功快照，不代表 AirPlay flow policy 可控。
- `cast.subscribeEvents` 兼容 shim 返回 `cast.sessionStarted` 等 feature-specific events，且不包含 `cast.statusChanged`。

## 14. 当前限制与后续补充项

- ControlPlane 默认监听本机 `127.0.0.1`；可通过 `--control-lan` 或 `--control-bind 0.0.0.0` 开启局域网调试监听。当前未实现鉴权。
- 代码层已迁移到本文件第 11 节的 feature-specific event model，`cast.statusChanged` 仅在文档中作为旧方案说明出现。
- AirPlay DNSSD/Bonjour advertising 健康度仍需接入 backend/discovery diagnostics；`discoverable=true` 不应被解释为完整 DNSSD 健康证明。
- UVC 当前未接入默认 `--source all`，ControlPlane 的主要 active source 仍是 HID/AirPlay。
- 后续如果需要“一次请求多个 get method”，应优先走通用 AXTP batch，而不是恢复 `cast.statusChanged` 或扩大 `cast.getStatus` 的事实源职责。

### 14.1 `cast.setRenderFps` 本地验证（2026-06-27）

启动命令：

```powershell
.\build\Release\nearcast.exe --log --source hid
```

通过 `ws://127.0.0.1:7020/` 完成 hello/identify 后验证：

```powershell
Invoke-Cast "cast.getFlowControlState" @{ source="hid" }
Invoke-Cast "cast.setRenderFps" @{ source="hid"; fps=10 }
Invoke-Cast "cast.getFlowControlState" @{ source="hid" }
Invoke-Cast "cast.setRenderFps" @{ source="hid"; fps=0 }
Invoke-Cast "cast.setRenderFps" @{ source="hid"; fps=30 }
Invoke-Cast "cast.getFlowControlState" @{ source="hid" }
```

实际结果：

- `hello.d.axtpVersion` 返回 `0.11.0`。
- 默认初始 `targetRenderFps=0`，表示取消 present FPS cap；若启动时传入 `--hid-fps-cap 30`（或兼容别名 `--fps-cap 30`），初始快照应为 `30`。
- `cast.setRenderFps({"source":"hid","fps":10})` 返回 `status.code=0`，响应 `targetRenderFps=10`。
- 随后的 `cast.getFlowControlState({"source":"hid"})` 返回 `targetRenderFps=10`。
- `fps=0` 返回 `status.code=0`，响应 `targetRenderFps=0`，表示取消 present FPS cap。
- `fps=30` 返回 `status.code=0`，随后快照返回 `targetRenderFps=30`。

WebCast 后端的可选查询与独立状态事件见 [后端状态控制面](WEBCAST_BACKEND_CONTROL.md)。
此扩展不更改既有 UxPlay backend 接口，也不混入 P0/P1 事件序列。
