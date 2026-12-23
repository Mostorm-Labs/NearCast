# RX Touchback 控制面与界面合同

## 演示模式下的自动反控

「自动反控」默认开启，随接收端设置保存。反控总开关仍默认关闭。打开总开关后，
可从网格或演示模式的左上角布局菜单以及反控设置页修改此项。两个开关均开启时，
接收端锁定演示模式，开启自动进入，关闭自动切换主分享及双击退回网格。
`presentationSettings.applied` 和 `lockedFields` 反映这些限制，原布局与自动化偏好不被改写。
关闭任一开关会解除限制。未锁定时，单路手动选回网格不再阻止第二路自动进入演示。
多路时手动选回网格会暂停自动进入，降至单路后恢复。

| 主分享变化 | 何时发起请求 |
| --- | --- |
| 本轮首路上屏 | 首个正式上屏的绑定成为主分享后发起一次请求。后续投屏进入侧栏 |
| 双击侧栏预览 | 即使主路正在反控，也可以直接双击预览换主。新主分享通过能力和授权检查后开启反控 |
| 后续上屏、断开回退、恢复已有画面、网格双击、展开按钮、翻页、切换布局或聚焦、控制面选主、修改开关 | 不产生请求 |

演示模式的非主路不显示反控按钮，也不接受开启请求。主路降到侧栏时撤回待处理授权，
停用本机输入并关闭旧流。再次成为主分享仍须重新请求。反控中的拖拽跨入侧栏时仍归原路。

等待当前绑定的首帧和输入通道，先后顺序不限。合成器须选中该可见视频分支的
有效输入，视频输出端的渲染计数须增长，且上一帧时间戳与该次合成匹配。
已渲染的可见预览升主时沿用该结果。新绑定或视频分支重建后重新确认。
WebCast 等待已配对的输入通道和全屏原生来源，发送端禁用输入时仍需通过
8 秒授权。HID 检查当前 NA20 绑定、平台和输入模式支持。

等待首帧或能力期间，手动换主可取代旧候选。已请求授权、正在开流和已生效的
反控沿用现有布局保护，新上屏不会抢占。演示模式满员时，按上屏顺序替换最早
未受保护的一路。若所有位置都受保护（包括单路容量），断开新来的候选路，不在
反控结束后补上屏。网格模式的容量策略保持不变。换主、退出演示或关闭开关会撤销待处理
的自动请求。手动关闭、拒绝、超时或失败后不会因状态刷新再次请求。重新打开
开关不会追溯先前的选择。已经建立的反控仍由逐路开关和总开关管理。

## 输入模式和手势

手势操控中，单指轻点发送左键点击，滑动发送滚轮。单指按住 1 秒即发送左键按下，
静止或移动时保持按住，可选择内容或拖拽，抬手或取消时释放。双指轻点发送右键点击，双指同向滑动以两指中心的位移发送滚轮，与单指滚动共用方向和速度设置。
触控反馈在等待期间显示进度弧，左键按住和双指右键用白色鼠标图标上的黑色按键表示。
滚动箭头跟随单指触点或双指中心，移出窗口时留在窗口边缘。任一手指抬起或收到取消时，滚动结束，箭头立即消失。
`cast.getControlCapabilities` 的 `touchback.selectionHoldMs` 给出选择等待时间。
接收端读回 `gestureSettings.rightClick` 为 `two-finger-tap`。旧客户端请求中的
`rightClick` 和 `rightHoldMs` 仍接受原有合法值，滚动和反馈偏好照常应用。

2026-11-18 输入默认值：按当前发送端已上报的平台选择。Windows、macOS、NA20
默认「手势操控」(`touch-to-mouse`)，Android 默认「原生控制」(`native`)。
同一路显式选择优先，包括显式选择与当时默认值相同的模式；单独修改手势参数
不会锁定模式。未手动选择时，来源更新采用新的平台默认值，已打开的输入流
沿现有 sourceChanged 释放/重开流程切换，不能在同一旧上下文中混发。
默认值不授予反控权限，也不以缺少 Mouse 能力为由偷偷改发 Touch。
NA20 未上报能力时仍使用有界 Mouse 兼容策略，详见
[分平台默认值与 NA20 协商](../implementation/RX_GESTURE_DEFAULT_NA20.md)。

2026-11-13 补充：反控总开关、客户端主动申请、8 秒发送端授权及逐路提示见
[RX_TOUCHBACK_MASTER.md](RX_TOUCHBACK_MASTER.md)。下文的旧双门禁描述应结合该产品扩展阅读；
冻结 R2 输入格式不变，已配对客户端只能开启自己的当前目标，且不能越过 RX 总开关。

2026-11-16：输入策略与总开关已进入 AXTP 开发合同，方法 0x1620–0x1623，
总开关事件 0x1616；写操作增加 controlVersion:1 / runtimeInstanceId 校验。
Control Plane 按能力列表使用标准 cast.* 名称，旧 nearcast.* 私有路由已移除。
手势 scrollSpeed 缺省为 1×，范围 0.5–4，不影响实体鼠标滚轮。

2026-11-06 原始 R2 记录。适用于 NearCast RX 的 `codex/touchback-rx-joint-debug`。
本文描述 R2 合同在 RX 产品中的控制行为；AXTP 字段与数值事实源仍为
[AXTP input 规范](../../third_party/axent/third_party/axtp/specs/48-input-stream.md)、
[R2 设计](../architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md)。本次不新增 wire 字段、
方法 ID、事件 ID 或二进制层，不恢复旧 mode/epoch/token 草案。

## 1. 三条链路与职责

| 链路 | 发起方 → 处理方 | 内容与边界 |
|---|---|---|
| 产品 ControlPlane | Launcher / 调试器 → RX | 查询软件能力和逐路状态，显式启用/停止已授权的目标 |
| 本地 UI bridge | RX WebView2 → RX owner lane | 本机用户授权/撤销，带 requestId 与完整目标；不新增远程授予权限的方法 |
| 输入控制与数据 | RX → 该画面的 TX | 标准 CONTROL RPC 建流/关流，STREAM typed samples；TX 校验、映射、本机注入 |

ControlPlane 默认 `ws://127.0.0.1:7020/`，先按 AXTP identify 会话，再查询
`cast.getControlCapabilities`、`cast.getStatus`。LAN 监听需要显式启动参数。
WebCast 里的标准输入 CONTROL 通道和上述产品端口是不同链路；普通 Touch
采样不在 7020 上发送。参见 [TI-2/TI-3 实施记录](../implementation/TI2_TI3_TYPED_INPUT_IMPLEMENTATION.md)。

NearCast 负责本地授权、逐路开关、错误提示、UI；Axent 负责公开协议服务、
适配与 provider；Runtime 负责标准 framing/RPC/codec。界面不直接操作 Runtime。

## 2. 能力先于状态

`cast.getControlCapabilities` 中的 `touchback` 表示 RX 软件实现，当前为：

```json
{
  "inputTypes": ["touch", "mouse"],
  "formats": ["input-sample-v1"],
  "protocols": ["webcast", "hid"],
  "supportsControlPlane": true
}
```

这里只摘录 touchback 对象的相关字段，不能替代完整 capability 响应。
客户端还须检查顶层 methods/events：

- 当前支持 `cast.getTouchbackState`、`cast.setTouchbackEnabled`、
  `cast.touchbackChanged` 与 getStatus 的 touchback 状态段。
- 不宣告 `cast.setTouchbackResolutionPreference`：RX 当前没有执行该偏好的
  source-quality 后端。显式调用返回 NOT_SUPPORTED / TOUCHBACK_OPTION_UNSUPPORTED。
  `resolutionPreference=inherit`、`resolutionState=inherit`；界面只显示跟随共享源。
  正式协议定义仍可供以后真正实现能力的后端使用。
- 不宣告或接受旧 `cast.setTouchbackMode`。输入类型由采样自身表达；
  `cast.getInputMode` / `cast.setInputMode` 选择 RX 产品输入策略。
  默认 `touch-to-mouse` 仅请求 Mouse，显式 `native` 请求实际共同支持的类型。
  两种策略互斥，切换须先释放旧输入上下文；不改变 R2 wire 格式。

`format` / `streamId` 是**实际建成的输入上下文**，不是开关的先决占位字段。
未开流时没有这两个字段是合法的，不应因此把已实现 R2 的软件判成未迁移。

## 3. 完整目标与状态

每个操作必须带完整 `CastTouchbackTargetRef`，如：

```json
{
  "sessionId": "webcast-peer-A",
  "sessionGeneration": "4",
  "slotId": "0",
  "bindingGeneration": "12",
  "lifecycleGeneration": "7"
}
```

所有 generation/revision 保留十进制字符串，不转为 JavaScript Number。
目标不能只用 slotId；原 slot 被复用也不能授权或停止新源。仅当前占用的
WebCast 目标具有反控卡片，AirPlay 不获得输入能力。

| 状态字段 | 产品含义 |
|---|---|
| receiverOptIn | RX 用户对当前完整目标的本机授权；远程 enable 不能将它变为 true |
| controllerRequested | 控制方当前期望启用输入；不等同于实际开始注入 |
| effectiveEnabled | 本地许可、请求、真实 Active 上下文和本地采集全部就绪 |
| lifecycleState | inactive / opening / active / closing / faulted / cleanup_blocked |
| acceptedInputTypes | 当前实际激活类型；未 active 时为空，RX 当前 active 为 [touch] |
| format / streamId | 已确认的格式与非零 u32 流标识；停止待释放时可保留，inactive/opening 不虚构 |
| canvasRevision / geometryRevision | 当前产品画布/目标绑定版本，供观察和状态 fencing，不进入精简 Touch payload |
| revision | 当前完整目标的控制状态版本；实际变化或成功写操作推进 |
| diagnosticReason | 有界诊断码；故障/释放失败原因优先于 DISABLED 等 gate 提示 |
| resolutionPreference / resolutionState | 独立画质偏好与执行状态；当前 RX 均为 inherit |

Active 必须同时具备合法 format、非零 streamId、非空且无重复的已知输入类型、
两道 gate。窗口暂不可操作时允许保留合法 active 上下文与协商类型，
`effectiveEnabled=false`、`diagnosticReason=INPUT_WINDOW_INACTIVE`，界面显示
Paused；这不是故障，也不显示 On。其余上下文不完整时按 faulted /
INVALID_TYPED_INPUT_CONTEXT 投影，界面不显示 On。缺失、过期或同步中的状态
也不允许点击启用。

## 4. 启用、取消与关闭流程

### 4.1 本地启动

1. 用户展开接收端齿轮 → Remote control，选择目标卡片的 Enable control。
2. WebView 只发送 `touchback-opt-in` 私有 UI intent，带 requestId、完整目标和
   `enabled=true`。owner lane 复查目标仍然存在，再设置本地授权和控制请求。
3. owner 不接受 closing / cleanup_blocked 上的新 enable；拒绝时恢复之前的授权，
   返回 `accepted=false`。ACK 表示产品是否接收请求，**不表示 TX 注入已经 Active**。
4. 输入会话尚未就绪时显示 Preparing/等待原因；就绪后 RX 通过标准
   `input.openStream` 申请 Touch + input-sample-v1。TX 的真实成功响应确认
   streamId 和能力后，RX 才启用本机 Touch 采集。
5. 本地采集也成功，且两个 gate 仍有效，状态才成为 On；否则停止采集并释放。
   打开失败保留发送端原因，清除请求，界面呈现可操作的恢复提示。

### 4.2 远程启动

已授权目标的产品 RPC body 如下（外层仍为 AXTP `{sid,op,d}`，不是 JSON-RPC）：

```json
{
  "method": "cast.setTouchbackEnabled",
  "params": {
    "target": {
      "sessionId": "webcast-peer-A", "sessionGeneration": "4", "slotId": "0",
      "bindingGeneration": "12", "lifecycleGeneration": "7"
    },
    "enabled": true,
    "commandId": "new-unique-command-id"
  }
}
```

这里展示 method/params 业务体；完整请求还需遵守 AXTP RPC request id/session。
成功响应是当前 CastTouchbackState，可能仍然 opening，不是 ControlOperation。
产品授权关闭时返回 NOT_SUPPORTED / RECEIVER_OPT_IN_REQUIRED，不弹出自动授权。

相同 commandId + 相同参数在五分钟有界缓存内不重复执行；相同 ID 改参数返回
INVALID_ARGUMENT / COMMAND_ID_CONFLICT。缓存最多 1024 项，满时 BUSY / REPLAY_LIMIT。
缓存 enable 仍先检查当前 typed 就绪、closing 和 cleanup_blocked。客户端
断线、超时或 epoch 变化后查询状态，不自动重发写操作。

### 4.3 取消与停止

- opening 的按钮是 Cancel request。发送 `enabled=false`，立即停止本地采集并
  fence 正在准备的旧上下文；迟到的 open 成功不能再次开启采集，必须进入关闭。
- active 的 Stop control 同样显式发送 false，先停止采集，再发标准
  `input.closeStream`。closing 显示 Stopping，等待 TX 释放与确认。
- RX 本地停止同时撤销该目标的本地授权；远程停止只改变控制请求。
- false 不要求本地授权仍为 true。授权已撤销、连接降级或清理失败时，也必须
  允许已认证控制方请求释放，避免把停止操作锁死。
- 关闭成功后 inactive，无 streamId / format、无实际输入类型。

## 5. 失败、重试与目标退役

窗口最小化、隐藏或离开前台只暂停采集，保留本地许可、控制请求和健康通道。
已有触点通过同一 R2 上下文发送一次完整 Cancel，不能因本地采集已暂停而
丢弃该终止采样。恢复可操作窗口后自动接受新 Down，不重新 open；旧按下历史
和孤立 Move/Up 不能恢复已取消触点。普通窗口大小变化不撤销授权。明确 Off、
Esc、目标退役、输入连接故障仍执行停止/释放，恢复窗口不能覆盖这些决定。

同一配对连接和完整 target 内，TX 停止分享后重新选择屏幕属于可恢复的采集
暂停。`CAPTURE_UNAVAILABLE` 保留本地许可和控制请求，但立即 fence 旧采样并
释放旧输入上下文；没有有效来源期间不得开流。来源、几何和能力重新验证且
旧流确认释放后，自动建立新流，必须从新 Down 开始。暂停期间仍可 Stop control。
此策略不跨输入连接、配对会话或已退役 target 继承许可；明确 Off、Esc、TX
撤销输入权限以及连接丢失仍取消恢复。

| 当前情况 | RX 行为与 UI 操作 |
|---|---|
| closing | 不允许开启新流，保留关闭进度；如果还有本地授权，允许撤销 |
| cleanup_blocked，有 streamId | 禁止 enable；先停止/撤销已有 gate，然后 Retry release 发送 false 重试关闭 |
| cleanup_blocked，无 streamId | 禁止盲目 open/close；显示 Release on sender，指导发送端释放后重建连接；本地授权仍可撤销 |
| 无输入 transport | 等待可用连接；已尝试且断开的请求以 INPUT_CONNECTION_LOST 结束，不自动重新注入 |
| TX 拒绝 Touch/权限/几何 | 保留 NATIVE_TOUCH_UNSUPPORTED、NATIVE_PERMISSION_UNAVAILABLE、NATIVE_GEOMETRY_UNAVAILABLE 等原因，明确恢复步骤 |
| 采样发送被拒绝 | 停止采集和请求、请求关闭，保留 INPUT_SAMPLE_REJECTED；重新启用需要用户显式操作 |
| 同一连接/target 内停止分享并重选屏幕 | 清理旧流，保留开启意图；新来源验证就绪后自动开新流，UI 显示 Paused / Not active 直到确认有效 |
| 完整目标退役/绑定更换 | 撤销授权、请求和有效状态，清理产品缓存；发布 TARGET_RETIRED 终止事件，旧 target 不返回缓存 Active |

Windows TX 的采集目标和坐标支持范围由实际能力和诊断如实呈现；UI 不替它
执行静默坐标降级。清理成功本身不构成开启许可，只有仍有效的开启意图与
本地许可同时保留、最新来源有效时才可自动恢复。

## 6. 查询与状态事件

`cast.getTouchbackState` 的 params 只有 target；`cast.getStatus.touchback` 汇总
当前逐路状态。未知或已退役的直接查询返回 INVALID_STATE / STALE_TARGET。
内部快照投影遇到已消失的目标时也必须返回无效/终止状态，不能复活历史 Active。

`cast.touchbackChanged` 的事件业务数据为：

```json
{
  "state": {
    "target": {
      "sessionId": "webcast-peer-A", "sessionGeneration": "4", "slotId": "0",
      "bindingGeneration": "12", "lifecycleGeneration": "7"
    },
    "receiverOptIn": true, "controllerRequested": true, "effectiveEnabled": true,
    "acceptedInputTypes": ["touch"], "lifecycleState": "active",
    "format": "input-sample-v1", "streamId": 7,
    "canvasRevision": "7", "geometryRevision": "12", "revision": "3",
    "diagnosticReason": "ACTIVE", "resolutionPreference": "inherit", "resolutionState": "inherit"
  },
  "changedFields": ["acceptedInputTypes", "diagnosticReason", "effectiveEnabled", "format", "lifecycleState", "revision", "streamId"],
  "accepted": true
}
```

changedFields 是前后实际状态字段差异，包含新增/删除的上下文以及原因；不写死
一份字段列表。上述列表仅示例，取决于真实前态。首个观察建立基线；相同状态
轮询不重复发布事件。退役事件版本递增、清空 gate/types、移除 context。
accepted 表示产品状态被接受，不替代 effectiveEnabled。

控制台对 Touchback 事件采取重新读取能力与完整快照的路径，遵循现有同步屏障；
刷新中冻结写入，保留逐路卡片，快照完成后按完整目标核对。不要把 Touchback
revision 当成 presentation/settings 的版本，也不要用另一条流的序号推测输入成功。

## 7. UI bridge 与呈现规则

- 本地 UI 与控制台构建时共用 `touchback-view.mjs` / `.css`，统一 phase、原因、
  按钮和卡片。CMake 把同一源码嵌入本地 WebView2，无在线下载依赖。
- 本地设置分 Layout / Remote control，原生 clip 与页面使用相同的 menuHeight，
  高 DPI / 小窗口时裁到客户区并允许内部滚动；齿轮有独立点击区域。
- 每张卡显示 Receiver permission / Control request / Input，不把 Requested
  当 On。主要内容为动作与恢复步骤，控制台技术 target/revision/context 放在详情。
- 按完整 target 保留卡片 DOM 和展开状态；目标更换时销毁旧卡片与待确认项。
- 本地 requestId 对应的等待最多 5 秒。超时显示未确认，不显示成功、不自动重发；
  用户检查现状后可显式再试。迟到的旧 ACK 不释放新 requestId 的等待。
- 开关/画质请求均为显式值，pending 期间防重入；错误反馈不会改变真实输入状态。
- Esc 与原生窗口/焦点/设备取消仍由采集生命周期处理，本轮不改采样时钟、
  frameId 去重、同帧多指或 Touch/Mouse 二进制编排。

## 8. 验收与限制

逐路启停、准备取消、清理成功/失败、授权撤销、目标更换、断线、超时、迟到 ACK、
能力缺失、虚假 Active、画质不支持均须有可重复证据。受影响 Windows target、
Edge、真实 WebView2、依赖边界、diff 和干净递归检出见
[本轮实施与验证](../implementation/RX_TOUCHBACK_UI_CONTROL_COMPLETION.md)。
UI/fixture 证明控制行为；触屏设备 → RX → TX → 目标应用的效果仍按 TI-4 真机验证。
