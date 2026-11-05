# TI-2 / TI-3：RX 采集、标准会话与 TX 执行接入

日期：2026-11-06（Asia/Shanghai）。本记录对应 TI-2 / TI-3 的代码交付，
不替代 TI-4 的真实触屏到目标应用验收。协议仍为 TI-1 已冻结的 R2；没有增加
私有字段、重新分配 wire ID 或重新发布协议版本。
逐项结果、保留的原始失败及真机步骤见
[本地验证与交接](../verification/TYPED_INPUT_TI23_LOCAL_20261106.md)。

## 固定输入与交付位置

| 仓库 / 事实 | 当前输入 |
|---|---|
| RX | `codex/touchback-rx-joint-debug`，代码 `48147d6cba2425feea3e92d7fb927a8f94b338cd`；Axent 以 gitlink 固定 |
| TX | `codex/touchback-input-diagnostics`，`142550fcd2db95d3216706b1084f5541e9f4cd35` |
| TX macOS 合入 | `5eea952` 已整合进 `2d939a0`，再完成 TI-3；没有整体舍弃任一平台分支 |
| AXTP 正式源 | `48144141775da6c35e579d2498d88c0b0449ed61` |
| C++ Runtime | `22a21721f6ccb7d48eb980c1a94ff309325e446f` |
| Axent provider | `c2210c023205f7c8c4d7037e7fe24354f8a1e994`，`codex/typed-input-ti2` |
| 协议版本 | `0.18.0-dev.feac6fa2a4b9`，`published=false` |
| 指纹 | `feac6fa2a4b9c927708c077746166259ffeb7d5f06dc6972b29f1fc30954c2d0` |
| 正式向量 SHA256 | `f4ec706d34353b2532f84f3cd9a228145671d7c9345258293a9bff0b6d637645` |

完整正式流程、字段与异常语义继续以
[协议修订](TYPED_INPUT_PROTOCOL_REVISION.md)、
[R2 设计](../architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md) 和锁定的 AXTP
生成合同为准。产品描述消息的共同 fixture 为
[`tests/fixtures/typed-input-webcast.json`](../../tests/fixtures/typed-input-webcast.json)。

## 代码所有权与实际数据流

```mermaid
flowchart LR
  OS[Windows Touch 完整采样] --> Capture[PresentationControlsHost / Input]
  Capture --> Product[UnifiedCastHost：本地同意、目标、统一开关]
  Product --> Peer[WebCastInputPeer / Router：每个 DC 的流上下文]
  Peer --> Axent[Axent FramedClient / input codec]
  Axent --> DC[有序可靠 control DataChannel]
  DC --> TX[TX 标准会话 / InputEngine]
  TX --> Map[InputState / GeometryMapper]
  Map --> Adapter[NativeInputAdapter]
  Adapter --> Native[Rust owner / Windows 或 macOS provider]
```

NearCast 只链接 Axent 公共合同与 provider。新 `axent::control::FramedClient`
将 Runtime 的 ControlSession、帧/RPC 编解码器藏在实现内部；公开接口使用字节、
字符串和 DTO，不暴露 Runtime 类型。订阅掩码通过已锁定生成 registry 的事件
domain/bitOffset 推导，NearCast 不复制数字事件 ID。

RX 的 `WebCastInputPeer` 是一个已认证 DC 的串行 owner，持有标准客户端与
输入 Router。`WebCastUnifiedHost` 将它绑定到准确的 PeerKey / generation。
嵌套 local host 的 peer 名称带独立前缀，回复不能误路由到同名远端 peer。
`UnifiedCastHost` 保留产品授权、呈现 target、用户同意和采集启停权。

TX 的公共执行路径为 `input-control-adapter` → `InputEngine` → `InputState`
→ `GeometryMapper` → `NativeInputAdapter` → Rust native commands。
网络层不直接调用旧平台注入命令；平台 provider 不解释网络帧。
Rust 再验证 lease、owner、几何和输入参数，并保留跨 DC 的全局 native owner
账本。迟到的异步操作、超时或重建 engine 均不能绕过未完成的释放。

## 建连、授权和开流顺序

1. 沿用 WebCast 配对、信令与媒体绑定；输入使用当前 PeerConnection 的可靠、
   有序、无丢弃预算的 `control` DataChannel。通道对象有独立 generation。
2. RX 是标准 AXTP client，发送 CONTROL OPEN；TX ACCEPT 并发送 Hello。
   RX Identify，TX Identified 后才进入 APP_READY。事件订阅仅需
   `stream.stateChanged`。没有 `input.getCapabilities` 方法。
3. 产品 text 描述当前 RX 呈现 target 与 TX 当前 source / capability。
   描述可能先到，不能因此绕过 APP_READY。只有本地同意、TX 本地授权、
   可用 source、有效几何/native 能力和当前 target 同时成立，才允许请求 open。
4. RX 发 `input.openStream`，类型仅 `["touch"]`、格式 `input-sample-v1`，
   带准确 runtime/target/sourceBindingId、数据预算与触点上限。
   commandId 与标准 RPC request ID 分离。
5. TX 准备原生 owner 后返回非零 streamId 和实际接受的类型/限额。
   RX 核对 command、target、类型、format、上限和未用过的 ID 后才进入 Active。
   旧结果或超限结果不能激活；同一输入会话内 streamId 不复用。
6. RX 在当前 target 上开启采集，以开启时刻作为新 Down 的时间边界。
   `enabled=true` 的请求成功只表示意图被接收，UI 仍按真实 lifecycle/effective
   区分 Preparing 与 On。

所有 RPC 都经 Standard Frame 的 JSON 编码（编码字节 + `{sid,op,d}`）。
输入数据是完整 Standard Frame12 + STREAM16 + typed data + CRC16。
原有私有 `axtp-control` text RPC、裸 STREAM、BIND/RESET、epoch/token 和
Touch/Mouse mode 解释路径均退出生产入口。

## 产品描述消息的边界

这些是现有可信 WebCast text lane 上的产品上下文，不是新增 AXTP 二进制头。
正式输入帧只引用已建立的 streamId；每次采样不重复传身份与几何。

| 消息 | 字段与验证 |
|---|---|
| `nearcast-input-target` | `version=1`、精确 contractFingerprint、runtimeInstanceId、完整 target。target 的 session / binding / lifecycle generation 使用十进制字符串，不能经 JS 浮点截断 |
| `nearcast-input-source` | `version=1`、同一指纹、roomId、senderUserId、receiverUserId、sourceBindingId、geometryRevision、available、disabledReason、正式 InputStreamCapability |
| available=true | sourceBindingId / geometryRevision 是非空字符串，disabledReason=null；仍须后续 open |
| available=false | 上述两项为 null，disabledReason 为明确原因；软件能力仍提供，不把无设备/未授权等同于软件没有该类型 |

RX 将 room/user 字段与真实已认证信令关联核对，不信任消息自行声明的身份。
InputStreamCapability 由 Axent 的正式 object schema 校验，之后只取 Touch
交集和不超过本地/数据预算的上限。活动上下文不能随新广告扩容；source 变化、
几何 revision 变化、能力收窄或 readiness 丢失会隔离旧上下文。

## Touch 采样与坐标

Windows 采集使用 `GetPointerFrameTouchInfoHistory`，按历史采样时间从旧到新
处理整帧，随后跳过该帧其余 WM_POINTER 回调。PT_TOUCH 才进入远端采集；
Pen 和普通 Mouse 不伪装为 Touch。系统提升的兼容鼠标消息也不会再发送一次。

一个目标的一次采样编码为 `type=Touch` + **7×N** 条记录。每条包含 BE
contactId:u16、phase:u8、x:u16、y:u16。同一采样包含所有活动触点：未移动
触点仍为 Move，本次结束的触点为 Up/Cancel，下次采样才删除。一个 OS 帧
若触及不同投屏 target，只按 target 分组；不会把每根手指拆成独立时间帧。

原生 pointerId 可大于 65535，RX 映射为无冲突的逻辑 u16；接触仍固定在 Down
命中的 target 和 content rectangle，跨出边界只钳位坐标，不转移到旁路。
letterbox、顶部本地控件和非 WebCast 区域不会创建远端接触。
TX 按 native 几何把 0..65535 映射到物理像素/桌面点；不使用 CSS screen
尺寸猜测显示器。STREAM cursor 是单调微秒，seq 从 1 开始，按完整采样递增。

RX 对历史重复帧、开启前的 Down、orphan Move/Up、无效坐标、重复 pointer
及超出限额的采样设边界。队列最多保留 64 个正常采样并预留终止取消；压力
不能丢掉 Up 后继续声称 Active。焦点丢失或本地显示投影变化先取消当前接触；
同一有效上下文内重新触摸必须从新 Down 开始。隐藏、关闭及授权/target 撤销
由产品 owner 停采并走远端关闭，TX 按自己的 owner 账本负责最终系统释放。

采样 cursor 与开启边界统一使用 `POINTER_INFO.PerformanceCount` / QPC，
分段整数换算为微秒，避免粗粒度 GetTickCount64 与输入时间戳混用导致合法
Up 被误判过期。本实现允许 1ms 的本机时间戳转换偏差，开启边界同时后移
整个容差窗口，旧 Down 不能利用该容差越过启用边界。缺失、超过容差的未来
时间、超过 60s 的历史及溢出值都会停采。frameId 在近期窗口内单独去重，
不把另一 pointer 回调的时间差当新采样；单个 pointer 丢失 capture 只取消
它拥有的触点，焦点/全局退出仍取消全部。
API 的帧身份、QPC 时间与时间戳转换语义见
[POINTER_INFO](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-pointer_info)，
整帧历史顺序见
[GetPointerFrameTouchInfoHistory](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getpointerframetouchinfohistory)。

## 关闭、失败与恢复

| 场景 | 当前行为 |
|---|---|
| 用户关闭、Esc、本地权限撤销 | 先停采；已打开流发 `input.closeStream`，等待明确 native 释放确认 |
| open 仍在途时撤销 | 隔离输入 DC；迟到 open 不能开启采集；TX 通道退役负责取消 owner |
| 已知 streamId 的关闭失败 | 保留 CleanupBlocked 与 ID；允许显式重试关闭；不把超时当成功 |
| prepare 失败且 native 释放未确认 | 读取标准 status.details.cleanupPending=true；没有取得 ID 时不伪造 close ID；RX 显示 Release on sender |
| TX 本地恢复 | TX 点击“重试释放输入”，确认后再“重建反控连接”；全局 native owner guard 保留，清理未完成时不能重建绕过 |
| malformed frame、CRC、SID、队列/超时故障 | 退役本次输入 DC 与上下文；既有 PeerConnection/RTP 保持运行 |
| 重建输入连接 | 同一媒体 peer 上新建/接受 control DC，重新标准握手、描述、显式启用与 open；新 session 才能建立新输入所有权 |

输入生命周期没有逐包应用 ACK。RX 监听状态事件，并在 Active 时用
`stream.getState` 校验状态。普通输入不等待 RPC。
已退役 DC 的 callback/排队消息带旧 generation，不能作用到新通道。
发送侧检查有界 buffered amount 和 send_data_full 结果；溢出隔离输入，
不清空媒体/信令工作。

FramedClient 的握手/RPC/分片组装有 5 秒边界，心跳采用协商周期，连续未确认
则失败；frame≤4096、组装≤64KiB、JSON 深度≤32、待处理请求/消息均有界。
这些是 provider 资源约束，不改变 R2 wire。

## 平台交付矩阵

| 项目 | 这轮实际开放 | 限制 |
|---|---|---|
| RX Windows | 真实 Touch 采集 + 每 target 统一开关 | 不采集 Mouse / Pen；普通鼠标继续本地操作 |
| TX Windows | typed Touch → Windows Touch，最多 10 contacts | 旧 Mouse native 后端保留，但没有宣称 typed Mouse 可用 |
| TX macOS | 同一 engine + basic native Mouse | native Touch 明确不支持；Mouse 三键、无 chord/modifier/wheel；此 Windows 主机未编译 macOS |
| 输出策略 | `native` | force-touch / force-mouse 留在 TI-6，旧 mouse/touch-scroll 作为后续转换素材 |
| TX 几何 | 单个活动主屏、rotation=0、全屏采集、原生像素尺寸 | 多屏、窗口采集、缩放采集、来源无法证明时反控不可用，视频继续 |

当前主机有两块 1920×1080 显示器。TX 的 opt-in OS 注入测试在单屏前置检查
处退出，尚未注入。这不能记为真机 Touch 通过。RX owned-window 的合成 Touch
采集测试与 TX 真实系统注入验收是不同证据。

## 验证与复现

本轮验证命令与日志放在忽略的 `build-inputs/ti2-*` / `ti3-*`。
已完成 RX 全构建及 101 项 CTest 的首轮/失败项修复复跑、Axent 29 项测试、
debugger 单元/构建/Edge DOM、TX 122 项 Node 测试及下述跨语言互通。
新的递归 checkout 结果另在最终验证记录确认。关键检查包括：

- RX Windows 全构建、完整 CTest；标准会话、能力/源身份、路由、codec、
  Touch 多指采样、统一开关、WebView2、本地取消与媒体回归。
- 真正 GStreamer/WebRTC fixture：握手→open→多指→close；破坏输入 DC 后
  视频继续；在同一 PeerConnection 重建 DC、重新握手/open、再次发送。
- 独立 C++ Axent probe ↔ 已提交 TX JS：5 个采样（含 32B frame 预算下的
  双指分片）、无 ACK、native release 失败、显式 close 重试、streamId 1→2。
  native provider 为确定性 fixture，未进行真实系统注入。
- RX debugger 单元、生产构建和真实 Edge DOM；TX 122 项 Node 测试复跑。
- Axent 测试、两层依赖边界、diff check；提交后的全新递归 checkout / build。

全量回归同时清除了 ControlPlane 的旧 setTouchbackMode 注册遗漏，避免已删除
方法导致真实 endpoint 启动失败。测试夹具修正了重复 tracer 的 source 计数、
待处理激活点击的时序及旧的 13 项设置断言（当前正式产品字段为 18 项）。
综合 Host 必须使用依赖锁要求的音频 DLL；下载包和 DLL 均按锁定 SHA256 校验，
只复制到隔离测试二进制目录，没有替换共享 SDK 或用户正在运行的软件。

独立 wire 联调可在 TX 根目录执行：

```powershell
$env:AXENT_FRAMED_PROBE = '<RX>/build-inputs/axent-typed-input/Release/framed_client_probe.exe'
node tests/typed-input-axent.integration.mjs
```

受影响 RX 测试：`WebCastTouchbackCodecTest`、`WebCastTouchbackRouterTest`、
`WebCastInputPeerTest`、`WebCastSignalingTest`、`WebCastTouchbackCapabilityTest`、
`PresentationTouchSamplingTest`、`PresentationControlsTest`、`TouchbackControlTest`、
`PresentationControlsWebViewTest`、`PresentationTouchbackModeTest`、
`WebCastNativeMediaTest`。ModeTest 为保留的测试名称，内容已换成统一 gate 和
完整采样验证，不代表协议保留 mode。

## TI-4 真机执行步骤

1. 使用本记录固定的 RX/TX，RX 以 `--protocols webcast` 启动；TX 先采用单主屏、原生分辨率的全显示器采集。
   记录 Windows 版本、显示器/DPI、触屏、采集目标、双方提交及协议指纹。
2. 建立投屏，TX 开启本地“允许反控”。RX 打开呈现设置中该 slot 的统一
   Enable control；确认双方显示真实 Active / Touch，而非仅 Preparing。
3. 在 TX 目标应用同时记录 pointerType 与 Down/Move/Up：单指 tap、拖拽、
   双指同时 Down、一指先 Up、另一指继续 Move/Up；确认是 Touch 事件。
4. 按住时关闭 RX gate、Esc、断开输入 DC、重新连接、关闭分享和改变采集目标，
   分别检查系统无残留接触；输入故障时视频继续，旧 target 不获得新输入。
5. 遇到 Release pending，按上面的已知/未知 ID 分支恢复；不要靠重新加载
   清除 pending 标志。保存 TX native 结果和目标应用收到的终止事件。
6. macOS 先验证 RX Touch-only 的明确拒绝与媒体继续；之后在 macOS 主机完成
   构建/签名与 provider 验证。真实 Mouse 采集和显式转换另按 TI-5/TI-6 验收。

只有目标应用收到真实 Touch、所有关闭路径无残留并完成对应媒体/目标隔离
记录后，TI-4 才能标记完成。
