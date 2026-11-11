# NA20 / NT10 单会话输入接入说明

日期：2026-11-10。适用于 RX `codex/touchback-rx-joint-debug` 的本地实现。

## 当前交付范围

RX 已接入同一个媒体 AXTP 会话上的 R2 open、标准 STREAM、close 和远端状态
fence；HID target 复用接收端和控制面的开关、状态及真实 Touch 采样。
窗口后台/最小化发送 Cancel 并暂停采样，保留 stream 和开关 intent，前台恢复后
接受新的 Down。来源或认证上下文变化关闭旧 owner，清理未确认时阻止新开流。

NA20+NT10 已获得用户确认的单指点按/拖动/抬手无残留，完整真机回归仍在进行。
2026-11-10 用户明确要求：当前固件尚无来源/
能力上报，先默认 NA20 支持 Touch，由 NA20 负责其内部 NT10 路由。因此产品 NA20
配置启用 `assumeNa20Touchback`；媒体真正呈现后提供 Touch-only、10 contacts、
4096B data 的默认能力，本地 gate 仍关闭，实际 Active 必须等待 R2 open 接受。
这项兼容策略不是已收到能力上报或已通过物理触摸验证的证据。

## 版本与协议事实源

- NearCast 基线：`8708483`，本轮改动保留在验证分支，尚未提交/推送。
- Axent 基线：`c2210c023205f7c8c4d7037e7fe24354f8a1e994`，增加公共输入契约和适配器。
- cpp-runtime：`22a21721f6ccb7d48eb980c1a94ff309325e446f`，本轮未修改。
- AXTP 文档为 Axent 已提交的本地开发快照；manifest 基线为
  `48144141775da6c35e579d2498d88c0b0449ed61`，snapshot SHA256 为
  `feac6fa2a4b9c927708c077746166259ffeb7d5f06dc6972b29f1fc30954c2d0`。
  manifest 是快照来源记录，不表示该基线提交单独包含快照全部内容。

从本文件位置可访问：

- [input.stream（绑定、协商、wire、生命周期）](../../../third_party/axent/third_party/axtp/workspace/protocol/input/input.stream.md)
- [NA20/NT10 流程](../../../third_party/axent/third_party/axtp/workspace/flows/nearcast-touchback-na20-nt10.md)
- [cast.touchback（控制面状态）](../../../third_party/axent/third_party/axtp/workspace/protocol/cast/cast.touchback.md)
- [输入一致性用例](../../../third_party/axent/third_party/axtp/conformance/cases/input)

没有新增 AXTP 方法、字段、ID 或二进制格式，没有运行生成器。
NA20/NT10 私有 RTSP 保持设备端内部实现；本次没有定义新的 RTSP 字段。

## 设备集成必须交给 RX 的可信描述

入口在 `axent::AxentHost::set_input_source(mediaSessionId, descriptor, &reason)`。
这是进程内的设备集成 API，不是线上 AXTP 方法，也不是控制台可设置的配置。
调用者必须已经验证消息来自当前已认证媒体/设备上下文。

`axent::input::SourceDescriptor` 包含：

| 字段 | 来源与要求 |
| --- | --- |
| `physical_generation` | 当前 `host.input_session_generation(mediaSessionId)`，不能沿用断线前值 |
| `capability.authenticated_session` | 同一媒体 lease 的 `mediaSessionId`，不是随意填写的名称 |
| `capability.source_binding_id` | 设备来源描述提供的不透明引用；RX 在 open 中原样回传 |
| `capability.format` | `input-sample-v1` |
| `capability.input_types` | 当前真实端点支持的类型；本版 RX 仅请求 Touch |
| `capability.limits` | 端点的 maxContacts、maxDataBytes 等实际限额 |
| `capability.max_frame_bytes` | 当前承载上限；适配器再与 transport budget 取交集 |
| `capability.route_ready` | 已确认授权、区域和端点路由可用才为 true |

正常设备上报路径不得从序列号、显示名称、HWND 或当前选择猜测 `sourceBindingId`。
本次用户授权的默认兼容路径是明确例外：RX 对当前媒体 target/video branch 和
physical generation 生成临时 `na20-default-{UUID}`，仅用于满足现有 R2 open 的
必填字段，不声称它是 NA20/NT10 提供或验证的来源授权。NA20 若不接受此引用，
保留其真实拒绝结果，不去掉 schema 校验或绕过 open。完整 R2 来源验证仍需后续
设备上报接入；本次不修改 AXTP registry、生成物或私有 RTSP。

来源失效时使用同一 binding 和 physical generation 调用
`set_input_source(... route_ready=false ...)`：先同步 fence 发送，保留 close 身份。
RX 下一次 Poll 清理旧 owner。设备确认释放后才能提交新的 ready 描述；如果返回
`input_source_busy`，先完成旧流 close/release，不反复 open，也不改写旧 context。
设备断线后必须使旧物理上下文失效，不能把旧 close 发送到替代会话。

默认引用在媒体退出、target/video branch 或物理 generation 变化时撤销；旧 owner
释放确认前不能提供新的默认引用。真实设备描述优先，默认策略不会覆盖它。
窗口最小化/后台不撤销媒体来源，不因窗口变化关闭已开启的 stream。

## NA20 / NT10 必须保持的行为

1. CONTROL open/close 和 STREAM 属于同一端到端认证 AXTP session；NA20 不能
   在另一 RPC session 创建第二套输入 owner。
2. NA20 透明转发标准 Frame/STREAM 业务内容；不改 contact、坐标或 Touch 类型。
3. NT10 验证 source binding 和本机区域，在 open 响应返回新 streamId 及实际约束。
4. 区域、权限、路由变化先 fence，再清理，并发送标准 stream.stateChanged。
   close 必须反映 native ownership 释放结果；未释放不得报告成功。
5. 输入序号、完整接触集合、迟到帧、断线释放均按 R2；不能隐式转为 Mouse。

## 验证与取证

软件自动化：`UnifiedHidTouchbackTest` 使用真实 AxentHost lease、适配器和标准
编解码，但 USB/NA20/NT10/native 均为模拟；覆盖缺少来源、双指 Down/Move/Cancel、
归一化坐标、关闭失败重试、新 stream、旧 target、远端 fence、能力更新、来源撤销
与恢复、媒体 pipeline/session 不变。owner 和 UI sampler 另测窗口暂停/自动恢复。

`forwardedFrames` 只说明本地标准帧成功交给适配器；不证明 NA20 转发、NT10 native
注入或应用消费。关闭确认计数来源于 R2 close 响应；物理断线本地退役不计 native ACK。

真机应依次验证单指、双指、抬手无残留、后台恢复、Off/On、断线与换源。分别保存
RX 实际 target/状态、NA20 收发计数、NT10 native 结果和目标应用可见事件；视频持续
且旧 stream 不能继续生效。先验证 Touch；本次未开发 Mouse 采集或 Touch→Mouse。

运行中的 NearCast 不会因本轮构建/测试自动重启。

## 首轮真机定位（2026-11-10）

- 实机 HID：VID=0581、PID=2582、usagePage=0081、usage=0082。
- AXTP CONTROL/RPC app-ready 握手成功；`video.getStreamCapabilities` 成功。
  该响应仅有视频能力，未包含输入来源描述。`device.getInfo` 和
  `video.getStreamSourceState` 实机返回 code=55 / RPC_METHOD_NOT_SUPPORTED。
- 启动开发 EXE 后，`devsess-1` 音视频进入 mediaActive；本地状态显示
  INPUT_SOURCE_BINDING_UNAVAILABLE，与代码未接入来源描述一致。
- `axtpctl capability methods` 是本地 registry 列表，不能作为固件支持能力的证据。
- 原始响应、运行进程/散列、本地状态保存在
  `build-touchback-msvc/na20-debug-20261110/`；此时尚未发送触摸或通过真机反控。
- 新增默认策略回归覆盖：媒体前不准备、媒体后仍关闭、同 session 开流、标准
  Touch STREAM、换源 fence、释放失败阻止替代、释放恢复后新绑定/streamId。
  当前工作区相关 Windows 回归 6/6；默认策略的干净递归构建和同组 6/6 回归也已通过。

## 先前接入实现验证结果（默认策略加入前）

- 当前工作区 Windows 回归 8/8；最后修正后 HID/控制 host 再验 2/2。
- Axent 相关 6/6；最后包含真实 UNAVAILABLE cleanup 响应和来源恢复后 streamId
  不复用的用例。
- 控制面六项 package 测试脚本及 TypeScript/Vite 生产构建通过。
- NearCast/Axent 依赖边界、diff --check 通过。
- 干净递归检出完整 RX 和相关目标构建通过，6/6 回归通过；使用现有锁定 SDK。
  校验快照为 NearCast `0645bc2e50d5136d04c9794f26d993b3f4542253`、
  Axent `ac52df82b0ea04671767007fdd9498650cb4dfc7`。两者仅为本地验证对象，
  不是已推送提交，原分支和暂存区未替换。快照之后仅补充本文及计划中的结果记录。
- 本地最终 EXE：`build-touchback-msvc/Release/nearcast.exe`；SHA256
  `4B111A3F7EFFD4E38C39063BE7AD6386C12A40CE58964994D206723B9836F095`。
- 本地验证目录：`C:/Users/NearHub/AppData/Local/Temp/nc-na20-9s14m9db`，保存
  `snapshot.json`、递归检出、构建和 `build/Testing/Temporary/LastTest.log`。

## 默认 NA20 Touch 策略最终验证

- 当前工作区和干净递归检出各通过同组 Windows 回归 6/6。
- 干净快照为 NearCast `aff8de4375e4c0f9ca706b6bc75623375c16cbe0`，
  Axent 仍为 `ac52df82b0ea04671767007fdd9498650cb4dfc7`，cpp-runtime 未变。
  这些仅为本地构建验证快照，未替换任务分支或推送远端。
- 干净递归检出的源码与 gitlink 状态均干净；完整 `nearcast` 和六个回归目标编译通过。
- 新 EXE：`C:/Users/NearHub/AppData/Local/Temp/nc-na20-9s14m9db/default-policy-build/Release/nearcast.exe`。
  SHA256：`B3AAD549E6C457D4202928D7D1EFC978FB35F93C372146CCA093CC0BFC7E2B82`。
- 证据包括验证目录中的 `default-policy-snapshot.json`、`default-policy-configure.log`、
  `default-policy-build.log`、`default-policy-tests.log`，以及工作树中的
  `build-touchback-msvc/na20-debug-20261110/default-policy-build.json`。
- 构建结束时旧进程 PID 21804 仍在投屏，未自动切换。尚未对真实 NA20 发送本次
  默认策略的 `input.openStream`；不能将模拟回归记为 NA20/NT10 物理触摸通过。
- 随后用户批准切换，新版从工作树 `build-touchback-msvc/na20-default-touch/nearcast.exe`
  启动，PID 6276，散列与上述干净构建相同。旧进程仅按精确 PID/路径结束，未操作
  其它 NearCast 工具。HID/AirPlay/WebCast 三种方式启用，AirPlay 随机密码开启。
  NA20 媒体自动恢复至 mediaActive/presented；Touchback 原因已变为
  `RECEIVER_OPT_IN_REQUIRED`，等待接收端本地开启。状态证据为
  `status-default-policy-start.json`，启动记录为 `launch-default-policy.json`。
- 用户在接收端本地点击开启后，真实 NA20 接受标准 R2 open：`streamId=4`、
  `format=input-sample-v1`、`acceptedInputTypes=[touch]`，RX `receiverOptIn=true`、
  `controllerRequested=true`、`effectiveEnabled=true`、`lifecycleState=active`。
  同一视频 `devsess-1` 持续 mediaActive/presented，target generation 未变。
  证据为 `status-default-policy-open.json`。这只确认真实开流，应用触摸效果仍待验证。

## 真机单指效果确认

- 2026-11-10，用户使用真实手指在 RX 投屏内容区点按、拖动并抬手，确认
  NT10 所连接电脑“点按和拖动都正常，无残留”。这项记录属于用户观察到的应用
  效果，不是模拟测试结果。
- 后续状态保存在 `status-default-policy-single-touch-pass.json`：仍是同一个
  `devsess-1` / generation 1、target binding generation 1 / lifecycle generation 2，
  `streamId=4`、`input-sample-v1`、Touch；视频持续 mediaActive/presented。
- 采样时 RX 已处于后台，原因 `INPUT_WINDOW_INACTIVE`、`effectiveEnabled=false`，
  但 `receiverOptIn=true`、`controllerRequested=true`、`lifecycleState=active`，
  与保留开关和通道、后台暂停采样的设计一致。
- 当前仅确认单指应用效果；尚未取得 NA20 转发计数、NT10 native 计数或原始应用
  事件记录，双指和窗口恢复等项目也不能由本项代替。
- 随后本机观察到 PID 6276 已不存在，7020 无监听；用户明确确认“我手动关闭了”。
  本次退出归因为用户手动关闭，不计为崩溃或窗口恢复失败；双指和窗口恢复仍待测。
  观察及用户确认保存在 `process-exit-observation.json`，接收端保持关闭。

本地 Axent 历史包含一个旧父对象缺失，复制时 Git 自动 maintenance 报告了该问题；
所需精确提交和所有递归 gitlink 均成功检出，源码状态干净且编译/测试通过。
本轮未执行历史修复、分支重写或远端推送。提交接入改动前应单独检查该仓库历史。

## 后续 RX 原生 Mouse 支持（2026-11-11）

此前“仅 Touch / 未开发 Mouse”描述属于当时里程碑。现已补齐真实 Mouse 采集、
多类型协商与发送；NA20 缺少真实能力描述时的兼容默认仍仅 Touch，不伪造远端
Mouse。当前实现、测试与 EXE 证据见 `../plans/2026-11-11-rx-mouse-input.md`。
Touch→Mouse 尚未实施，设计建议见 `../specs/2026-11-11-rx-touch-to-mouse-design.md`。
