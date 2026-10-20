# AirPlay 多会话接入 Unified：落地实施方案

状态：讨论决策归档与专项 P30 实施规划；不是已完成的 AirPlay 实现或 P31 执行包。

2026-10-19 容量修订（用户授权）：底层容量在当前软件上限内支持任意整数
1～16；产品档位为 1/2/4/9/16，两者分离。新增数值支持不代表相应真机性能
已获资格验证。布局模式的现行规则见
[布局分类](../architecture/PRESENTATION_LAYOUT_MODES.md)；原始阶段/验证记录保留历史范围。

2026-10-16 顺序修订（用户明确授权）：不再把独立的同名双设备物理协议
探针作为接入 Unified 的前置条件。直接推进 AP-U01/AP-U02 的纵向接入，
双设备并发、音频及退出隔离在 Unified 集成阶段验证；这不表示这些用例已经通过。
首个接入入口为 `AirPlayUnifiedReceiver`：复用真实共享呈现图的显式验证程序，
不是仅收元数据的 `AirPlayProtocolProbe`。NearCast 正式 Host/ControlPlane 的
Shared 分支、混合协议隐私/逐路停止和满载物理连接回收仍需后续接线，不能把
该验证入口称作正式产品入口已经接完。原阶段表保留作为范围分解，不再以其中
AP-U00 独立实机门槛阻止本次接入。
日期：2026-10-15。
实施仓库：`Mostorm-Labs/NearCast`，含固定版本的 `third_party/uxplay` 子模块。
代码收口基线：`114ba9d44dfb1239b171309a8879e6ea816915cf`，验证与限制见
[修复基线记录](../verification/UNIFIED_PRESENTATION_REPAIR_BASELINE_20261015.md)。
UxPlay 调研基线：`ae5683dba432c53861e70f87994a1f5befe5043c`。

## 1. 本次决定与原计划的关系

沿用用户已确认的路线：**复用协议核心、拆开单例状态、服务化嵌入、回调接入呈现**。
服务化默认指进程内、可显式启动/停止的协议库，不是启动多个 UxPlay 窗口或进程。

原 [HID-first 实施计划](MULTI_SESSION_PRESENTATION_IMPLEMENTATION_PLAN.md#16-airplay--webrtc-follow-on-boundary)
第 16 节明确要求 AirPlay 另立实施范围。本方案是这个后续专项，不把它伪装成
NC-MSP-00～06 已经完成的内容，也不改写这些包冻结时的历史 Authority。

设计承接以下原有接缝，而非另造第二套产品呈现系统：

- [架构](../architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md)：共同容量、呈现时钟与会话隔离；协议恢复先于时间映射。
- [模块设计](../architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md)：`AirPlayReceiverProvider`、`ProtocolMediaAdapter`、独立逻辑会话。
- [数据流](../architecture/MULTI_SESSION_PRESENTATION_RUNTIME_DATA_FLOW.md)：恢复媒体 → mapper → target → 会话支路 → 共享产品输出。
- [平台契约](../architecture/MULTI_SESSION_PRESENTATION_PLATFORM_CONTRACT.md)：Legacy/Shared 输出互斥；不抓取协议窗口或用通用共享纹理桥冒充接入。
- [产品分层](../architecture/LAYER_BOUNDARIES.md)：NearCast 管产品策略与呈现；不把 AirPlay 产品策略塞进 Axent Core，也不越过 Axent 访问 cpp-runtime。

本次用户决策补充了 AirPlay 的明确完成条件和当前布局范围。尚未核实的 API、
codec/时间单位及多客户端握手行为列为前置验证项，不以本文件将其宣称为冻结事实。
本文件是本地可审阅计划；没有创建远端审查记录，也不发出 Gate 或能力晋级结论。

## 2. 已确认的产品规则

| 项目 | 本阶段规则 |
| --- | --- |
| 双路区域 | 固定左右 50/50；不再按横竖方向分成 70/30 |
| 单路/下屏 | 唯一剩余画面使用整画布等比居中；下屏释放呈现位置；重新上屏取最前空位，不按设备历史占位 |
| 区域内适配 | 保持完整画面、等比居中、不拉伸；真实尺寸/PAR/有效区域元数据有则保留；不凭画面猜黑边并裁剪 |
| 多路 AirPlay | 同一个 NearCast 接收名称至少两路 AirPlay 同时呈现；单路仅为中间里程碑 |
| 混合协议 | 至少验证一路 HID + 一路 AirPlay 同屏；不能仅用它替代两路 AirPlay 并发验证 |
| 音频 | 保留现有 `SingleFocus` 策略和共享输出；逐路音量/静音/输出路由 UI 后置到各协议接入之后 |
| 容量 | 产品档位统一为 N ∈ {1, 2, 4, 9, 16}；底层接受 1～16 任意整数，所有协议共用呈现上限；代码不能硬编码 AirPlay 仅支持两路 |
| 产品默认 | 此次接入不自动提升 Unified 默认、容量资格或发布版本 |

当前 NT10/NA20 路径实测的手机/iPad 内容可能已装在 16:9 帧中，小画面问题暂缓。
原生 AirPlay 需实测它提供的帧、源尺寸和显示尺寸，不能据此推导 AirPlay 必然也是 16:9。
切换照片或播放横向视频可以触发媒体格式变化，但固定双路区域不随之重新分配。
2026-10-19 起 `capacity=2` 同时是产品档位与本轮双路回归配置；不再只是工程专用值。

## 3. 容量：同一配置，不是把 TCP 连接数设成 N

产品只保留一个容量配置源；AirPlay 服务的逻辑媒体会话上限从该源获得，不另建
一个与 NearCast 不一致的用户可调上限。共享规则为：

```text
已呈现 HID + 已呈现 AirPlay + 未来其他协议 <= N
```

必须分清四件事：呈现槽位、已接纳逻辑媒体会话、候选/握手状态、协议底层 socket。
一个发送端可使用多个控制、音频、视频和时钟连接，不能把 HTTP/RTSP 连接池大小
直接设为 N；当前 UxPlay 的 `MAX_CONNECTIONS=12` 也不是 12 路投屏能力证明。

沿用现有有界 ingress、MediaReady 后接纳及 disconnect-oldest/FIFO 替换语义，
不暗中改成协议优先抢占。候选握手必须有独立有界资源与超时；不能无限占住媒体槽位。
总 ingress 硬上限 16 时，满载替换需先回收被替换会话再接纳新会话，不能依赖第 17 路。
具体候选预算和原子替换顺序在首个执行包冻结并测试，不能只改数字。

4/9/16 从第一版参数化设计，但软件配置上限、平台可用资源和实测资格分别记录。
两路成功不等于 4/9/16 已验证，也不把每协议 N 路相加成 2N 个共享画面。
首个双路实验可使用现有工程容量 2，不新增对外预设；容量 1 单独验证满载替换，
不能在容量 1 的单槽策略下要求两路同时呈现。

## 4. 现状核对：已有的东西与真正缺口

以下是本地基线源码观察，不是对所有上游版本或 AirPlay 规范的泛化结论。

| 位置 | 当前事实 | 对接入的影响 |
| --- | --- | --- |
| `src/airplay/uxplay_runtime.cpp` | 工作线程调用 `uxplay_embedded_main`；参数含 `-nohold`，注册日志/事件回调 | 已在进程内，但不是可复入、多会话媒体服务接口 |
| `src/airplay/AirPlayReceiverHost.*` | 单一 `sessionId_` 与 runtime；向 SourceCoordinator 请求 AirPlay 激活 | Host 状态、控制与产品仲裁仍需按会话接入 |
| `third_party/uxplay/uxplay.cpp` | `raop`、时钟偏移/同步状态及 renderer 调用使用全局状态 | 直接复用 main 的回调会串流或重置邻路 |
| `third_party/uxplay/lib/raop.*` | 已有音视频/格式/flush 回调；连接对象包含 RTP/NTP、pairing 等状态，但 callback `cls` 共享 | 可复用协议实现，但连接隔离不等于端到端媒体会话隔离 |
| `lib/raop_handlers.h` | nohold 路径会断开旧客户端；部分配对逻辑有单客户端假设 | 不能只去掉 `-nohold` 就声称同名并发完成 |
| `lib/raop_rtp_mirror.c` | 可报告 source/display 宽高 | 新接口应保留；仍须实测真实值及与帧格式的关系 |
| UxPlay audio renderer | 处理 LPCM、ALAC、AAC-LC/ELD 等 caps/codec data | 不能直接把所有音频标成现有 HID 的 AAC ADTS |
| `HidConcurrentPresentationRuntime` | 持有协调器、mapper、共享音视频产品管线，同时绑定 HID 输入模型 | 抽出协议中立宿主供 HID/AirPlay 共用；不再复制一个 AirPlay 产品管线对 |
| `CastSourceCoordinator` | 现有路径含协议互斥、隐私和停止策略 | Shared profile 需走会话准入；不能绕过隐私锁或删除 Legacy 策略 |

## 5. 模块归属与目标数据流

```text
同一个 NearCast 接收名称 / 发现身份
  -> UxPlay embedded service
       -> SenderContext A（鉴权会话、RTP/NTP、恢复、格式、代次）
       -> SenderContext B（独立的同类状态）
  -> 带 session + generation 的媒体/生命周期回调
  -> NearCast AirPlayReceiverProvider + ProtocolMediaAdapter
  -> 协议中立 PresentationRuntime / ReceiverRegistry / 准入
  -> SessionTimeMapper -> 绝对呈现 target
       -> SessionVideoBin -> 共享 VideoPresentationPipeline
       -> SessionAudioBin -> 共享 AudioPresentationPipeline
```

UxPlay 子模块保留发现、RTSP/RAOP、配对/加密、解包、乱序/时钟恢复及其协议测试。
NearCast 保留容量、隐私、上下屏、布局、音频焦点、共享解码/呈现、产品诊断。
HID 仍通过 Axent contracts/providers；此次不改变 AXTP wire 或 HID 重试语义。

服务级可共享：接收名称、持久接收身份、发现服务和只读配置。
发送端级必须隔离：认证会话密钥、RTP/NTP、codec/config、队列、时间恢复、
generation、flush/stop/reconnect 与错误状态。共享身份不等于共享发送端密钥或时间轴。

### 5.1 嵌入服务与回调边界

将命令行入口留作兼容外壳；Shared profile 使用显式 service 生命周期，不依赖
`uxplay_embedded_main` 的全局 renderer/窗口轮询。最终 API 名称待首包核实，概念上包含：

- service start/stop、指定 session stop、容量/认证配置快照；
- session created/authorized/closed、track configured、media unit、flush/discontinuity、错误事件；
- 稳定的逻辑 `SessionHandle` 与 generation，媒体 track/config generation；
- codec、stream-format、codec data、keyframe、duration、恢复后的时间及其 clock domain；
- 编码帧尺寸、PAR、显示/有效区域等已知元数据及各自 valid 标志；
- 明确的 buffer retain/release 或有界所有权转移约定。

不能用 TCP socket、临时 IP 或全局“当前客户端”作为媒体会话身份。
回调线程只做验证、有界复制/转移和入队；不等待共享图变更，不在持有协议/provider 锁时
进入 GStreamer 控制等待。拒绝/背压/过期回调必须可观测，不做无界缓存。
停止/重连完成后拒绝旧 generation；释放前须排空或失效化回调，防止悬空用户数据。

### 5.2 时间戳与 codec

保留 UxPlay 的协议同步恢复，再映射到共同绝对呈现时钟；音视频各自使用所属产品
pipeline 的 base-time 转换为运行时 PTS。不能套用 HID source-cursor PLL，也不能
把旧 renderer 已映射过的输出 PTS 再映射一次或重复加 lead。

暂停无包、重新 PLAY、flush、新 track/config 与重新认证都需明确恢复语义。
一次发送端恢复不得重置共享 mixer、其他会话 mapper 或整个产品时钟。
diagnostics 中同时保留源时间、恢复时间、mapped target、支路 PTS 和代次，标清单位；
64 位时间值必须精确保留。计数前进、GAP 或 sink rendered 不等于实际有声。

视频优先复用协议解密后的编码 AU，验证 H264/H265 格式与 codec config 后进入共享解码。
音频先核对已协商格式和 `codec_data`，再选择每会话支路解码为 mixer 的共同 PCM 格式。
若某格式确需协议侧输出 PCM，可按既有 encoded/decoded adapter 接缝接入，但其时间、
格式与所有权必须先验证，不能无说明地保留旧协议最终 audio sink 或复制第二套 mixer。
具体支持矩阵、解码库可用性和重采样边界是 AP-U00 的输出，不在本计划冒充已经验证。

### 5.3 兼容与回退

旧独立渲染模式保留为显式兼容路径。同一 session generation 必须只选择一个输出 owner：
Legacy 或 Shared，不能同时出声/弹窗，也不能失败后悄悄抓取原窗口来拼合。
同名多会话若遇协议实现障碍，先报告具体证据；多个虚拟接收名称只可另行确认，不能
替代本阶段的同名并发目标。

## 6. 分阶段工作及依赖

以下是计划切片，不是已冻结的执行包或已经实现的类名。

| 切片 | 主要工作与候选文件范围 | 退出证据 |
| --- | --- | --- |
| AP-U00 协议服务可行性与契约 | `third_party/uxplay/uxplay.cpp`、`lib` 及其调用的 pairing/crypto/发现与 renderer 状态审计；`src/airplay/uxplay_runtime.*`；`cmake/NearcastUxPlay.cmake`。先列全单例，再冻结最小文件范围、session context、服务/媒体回调与容量映射 | 一个名称下两台设备独立完成鉴权及媒体回调；A stop/flush 不清 B；时间/格式/所有权记录完整；形成精确后续接口与测试范围 |
| AP-U01 共用呈现宿主 | `src/media/gstreamer/presentation/HidConcurrentPresentationRuntime*` 与相关接口、`src/sources`；提取协议中立 runtime，保留 HID adapter | 原有 HID/布局/音频 segment/重连回归不退化；一个共享音视频管线对，错误与代次隔离 |
| AP-U02 单路纵向闭环 | 新 AirPlay provider/adapter、Host 与 SourceCoordinator 的 Shared 分支；codec 支路/诊断、构建测试 | 一路 AirPlay 的音视频、实际比例、暂停恢复、下屏重上屏进入 Unified；无协议原生窗口或重复声音；Legacy 显式路径仍可用 |
| AP-U03 多路与混合闭环 | session admission、容量/隐私/焦点、故障回收与可重复测试 | 同名双 AirPlay、HID+AirPlay、上下屏/重连/容量替换均覆盖；用户画音确认与逐阶段证据对齐 |
| AP-U04 容量资格与交付 | 按 N=1/4/9/16 的配置/资源边界与对应实机矩阵；依赖构建/递归 checkout 文档 | 每一档单独记录已验证或未验证；不以两路结果宣告高容量通过，不自动发布/提升默认 |

顺序：AP-U00 完成关键协议契约 → AP-U01 → AP-U02 → AP-U03。
容量参数化和有界预算从 AP-U00 起就做，AP-U04 不是届时才补多会话设计。
同名双会话可行性不能拖到单路成品后才发现；AP-U00 可用媒体探针验证，不要求先完成 GUI。

每个切片编码前单独冻结 P31 所需输入：准确提交/子模块指针、文件范围、API/单位/所有权、
故障域、确定性回归与硬件步骤、终止条件及证据位置。契约仍待验证的切片不标记为
Ready/Completed。若改变原有语义或平台能力，先按其拥有的设计/验证层补齐，不能靠代码猜定。

## 7. 必须覆盖的验证矩阵

| 场景 | 应证实的行为 | 主要证据 |
| --- | --- | --- |
| 同名 A/B 同时连接 | 两个独立逻辑会话、音视频持续进入，共享画布；B 不把 A 踢掉 | 协议级集成测试 + 两台实体发送端 + session/track/generation 日志 |
| 单路竖屏/横屏/照片/视频变化 | 单路整画布 contain；双路仍 50/50，各区内正确比例，无猜测裁剪 | caps/显示元数据 + 像素几何测试 + 实机观察；动态 PAR-only 的已知限制不得省略 |
| A 下屏，B 保留；全部下屏，B 重上 | B 自动成为单路居中；新上屏取首空槽；旧 generation 回调无效 | coordinator/支路生命周期回归 + 实机上下屏 |
| A 暂停约 10 秒/长暂停后恢复 | 恢复本会话时间基准，不将 PCM 映射到 mixer 过去位置；B 不被重置 | 确定性 segment/mapper 测试 + 源/恢复/target/PCM/mixed/sink 证据 + 听感 |
| A 网络断开/异常 teardown/重新认证 | 按会话回收资源和冻结画面；B 继续；重连无僵尸窗口或旧帧 | 可控断连注入测试 + 实机，禁止在未授权的日常播放中注入 |
| HID + AirPlay | 同一容量与布局；单一音频焦点；任一路退出不误停另一协议 | 混合 provider 集成 + 两协议实机回归 |
| 满容量/并发握手/替换 | 呈现总量不超 N；有界候选/内存；确定性 FIFO 与硬 ingress 边界 | N=1/4/9/16 参数化测试，含满 16 替换及同时关闭/接入竞态 |
| 隐私/认证失败/stop 全局锁 | 未授权媒体不能进入 Shared；退出旧模式与新模式都服从产品停止策略 | 原认证/隐私回归 + 多会话身份混淆反例 |
| 连续播放与音频畸变 | 记录首次异常层次，不只以无崩溃、计数或 guard 命中当听感通过 | 有界真机窗口 + 用户时间对齐；未观察或字段缺失记 unavailable |

自动测试应直接校验时间映射、样本/槽位结果和错误隔离，不能只断言回调被调用。
实机结果区分技术进度、实际画音观察和未测试档位；不沿用旧轮听感代替新轮确认。
不为过测放宽播放阈值；测试时长/资源阈值沿用绑定的验证设计，需新增的先明确再执行。

每个代码切片提交前运行受影响 Windows target/CTest、依赖边界检查、`git diff --check`
和独立 recursive checkout 验证。涉及 UxPlay 修改时先形成子模块提交，再固定父仓库指针；
不能只提交父仓库引用却遗漏子模块源码。发布/远端同步另按相应流程，不由本计划自动执行。

## 8. 风险、当前未解决项与明确后置项

- **主要技术风险**：单名服务的配对/控制假设与 sender identity、时钟全局状态、协议回调寿命、
  音频格式/codec data、满载替换竞态、当前 SourceCoordinator 的协议互斥。AP-U00 必须逐一给证据。
- **音频已知限制**：此前隔离 `gstaudio` forward-interval guard 防止错误反向样本提交，
  但用户仍报告过短时加速/畸变；原始时钟扰动原因与完整音质闭环未完成。不能宣称本次 AirPlay
  接入自动修好，也不能把裸 SDK 构建误当已含该隔离补丁。
- **尺寸已知限制**：现有动态非方形 PAR-only 像素回归有未解问题，详见
  [尺寸适配记录](UNIFIED_PRESENTATION_SIZE_ADAPTATION.md)。AirPlay 格式变化验证需继续覆盖，
  不把初始尺寸 contain 用例通过当作所有动态变化通过。
- **明确后置**：逐路音量/静音/输出设备 UI，黑边识别/内容裁剪，重新引入 70/30 自适应，
  WebRTC 等其他协议迁移，以及未经实测的高容量晋级。
- **不在本次计划提交中实施**：协议改造、默认 profile 切换、测试程序重启、远端推送、
  依赖 DLL 发布、Gate/Q1/Q2 判定。

## 9. 下一步的可执行起点

首先为 AP-U00 固定执行包：从现有 per-connection 状态建立逻辑 sender/session handle，
清单化全局 pairing/clock/renderer 依赖，形成 session-aware 生命周期和媒体探针；
在一个接收名称上拿到两台发送端独立回调及 stop/flush 隔离证据。
这一小步通过后才将契约交给共用 runtime 提取与单路 Unified 闭环。
若同名并发受底层约束，保留失败证据并向用户说明，不以多个名字或单路成功替代目标。
