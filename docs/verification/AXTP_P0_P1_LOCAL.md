# AXTP 多路控制 P0 / P1 本地实现

2026-10-20。范围为本地功能开发和隔离联调；没有推送、发布 tag 或 Release。
当前接收实例及已经停止的自动观察均未操作。保留 d80986d 基线之上的 DPI、
最大化 admission 修复和既有音频依赖；该版本不再是原固定 SHA 原样。

## 输入与版本

AXTP 主目录只读：`C:/Users/NearHub/Documents/ChatGPT/AXTP`。
首次检查为 `codex/unified-cast-control`、HEAD a2a5503、工作区有 P0/P1 修改；
冻结前另一会话已创建完整 checkpoint
`e1c4bfcdb0daa12c208a4ecef2126376ce48fe1e`，冻结时为干净状态。
没有把 a2a5503 当作包含 P0/P1 的提交，也没有声称 spec/v0.18.0 已发布。

独立输入：
`C:/Users/NearHub/.codex/local-dev/nearcast-cast-control-20261020/spec-snapshot`。
入口 `.axtp-local-snapshot.json` 记录来源、分支、HEAD、dirty 状态及 496 个文件的
路径、字节数和 SHA256。完整指纹：
`683a051759b7b82b2c0c80323dd719c99cee0ed02a6d42ee447d54a24751686a`。
算法为按路径排序后逐行 `path + TAB + sha256 + LF` 再 SHA256。
生成、版本核验、编码向量及 conformance 均消费这一份输入。

三个下游分支均为 `codex/local-cast-control-p0-p1`。

- 原有 NearCast 修改的保留 checkpoint：`d2ba4a5`。
- cpp-runtime 生成器/机制 checkpoint：`47269689a4aaaab80345f83b991c3e5b4437b2c5`；
  生成来源 checkpoint：`feb297d4e237468a05460c0c1486d361aa79d5ce`。
- Axent 本地适配 checkpoint：`e38118138c9f54605be8f10cd92561133d702089`；
  最终子模块 pin `abf98b48814fce20baa1fda89576fbf88e486b8e` 另含原生端点测试异常诊断。
- NearCast 功能 checkpoint 由本目录的最终本机证据清单记录。

开发绑定使用 `AXTP_SPEC.local.json`、`AXTP_SPEC_PATH` 及
`AXTP_SPEC_SOURCE_MODE=local-development`，生成版本为
`0.18.0-dev.683a051759b7`。runtime 自身 VERSION 与协议版本独立。
原正式 `AXTP_SPEC.lock.yaml` 保留；正式 release-check 对开发输入预期拒绝。
开发快照通过不等于正式 release lock 通过。

## 合同差异处理

wire 以冻结的 specs/45、46 和机器事实为准。原 r0 及早期提案只保留背景。

- 5 个新方法、6 个新事件、4 个 capability、33 个新 schema 均由 runtime
  自身 generator 生成。全量输入还包含此前已经采纳的其他增量事实；没有添加
  相应产品功能或手改 ID。
- P1 操作进展只经 RPC 回执/查询，不发 controlOperationChanged，也不消耗 P0 序列。
- settings-only getStatus 仍有原 receiver、sampledAt 及 controlSync；不会假装包含全 P0。
- StartupSettings 通用合同可包含六个可选字段；NearCast activeStartup 只记录三个
  restart-only 字段。queued 不另造 executing；终态不再改写。
- 当前控制传输为 WebSocket JSON-RPC。十进制 uint64 保持字符串，未知可选 JSON
  字段按合同兼容。TLV8 标量/嵌套对象编码验证覆盖定义的布局；未定义的 enum/array
  布局明确拒绝，不发明编码。

## 所有者与行为

`UnifiedCastHost` 是正式 App 和 AirPlayUnifiedReceiver 的共享组合及唯一 retention
消费者。HID、AirPlay、WebCast 借用同一个真实 runtime；不各建最终输出。
App 和工程入口的 WebView 按钮都提交 `UnifiedControlService`。AXTP 也进入同一服务。
网络 handler 只校验、读缓存、入有界队列或查询，不直接关闭设备或等待存储。

runtime 一次锁内捕获 sessions/slots/policy/lifecycle；产品层再形成一个宿主提交。
精确 SessionKey、slot/binding/lifecycle fencing 在 mutation owner 重检。
停止后的清理按精确协议 owner 分发；不清退别的路、不重建共享图。
部分执行报告 failed + appliedRevision，不伪装回滚。

操作具有全局、每客户端、保留结果、请求/快照/事件容量上限。
终态完成后至少保留一个 replayWindow，慢保存不会一完成就失去查询窗口。
同 key 同已解析意图返回原记录，先去重再比较 settingsRevision；冲突 key 拒绝。
超时、过期 NOT_FOUND 和跨 epoch 均是未知结果，不自动重放。

功能事件以完整 section 替换，提交组分片共享 revision/batch/partCount。
Axent 整组入队，溢出显式断开控制连接要求重同步，不停止媒体。
`UnifiedControlMirror` 先缓冲事件、安装双屏障快照、丢弃快照已覆盖事件，再逐组应用；
缺片、跳号、epoch 改变或缓冲超限要求重取快照，绝不暴露半组。
settingsContext/settingsEventSequence 独立；appliedControlRevision 关联实际 P0 政策版本。

## 六项配置与真实存储

| 字段 | NearCast 首版应用方式 |
| --- | --- |
| layoutMode | live，复用现有 layout owner |
| audioControlMode | live，复用现有音频 policy owner |
| audioMixMode | live，复用现有音频 policy owner |
| capacity | restart-only |
| enabledProtocols | restart-only，集合比较，允许空集 |
| profileHint | restart-only，legacy / unified |

patch 恰好一个字段，persist 必填。configured、applied、activeStartup、persistedValues、
pendingRestart、unsavedFields、unappliedFields、storageState、storeRevision、lockedFields、
applicationIssues 分开记录。pendingRestart 只比较 configured 和 activeStartup；
实际容量限制用 issue 表达，不永久误标重启。

persist=true 先在存储 worker 保存单字段，再提交 desired/durable 事实并尝试 live apply。
保存失败不改 configured/applied；保存成功但应用失败返回结构化部分结果。
配置提交在放开服务锁调用 owner 前推进 settings 版本，允许并发快照显示真实的
“已配置、尚未应用”；实际应用后再提交政策观察及相应屏障。
同值且已确认应用不调用 setter；先前应用失败允许新 commandId、最新版本显式重试。
不通过反向切换音频模式补偿。

FileStore 使用本地字段白名单/schema、64 KiB 上限、单写者锁文件、互斥保护、
旧文件身份重检、刷新 pending 文件和原子替换。存储版本不回绕。
外部修改刷新 durable 观察但拒绝覆盖；未知高版本、损坏、不可读、只读、写入/替换
失败保留原文件。合作写者遵守同一个 lease；原子替换不被称作非合作编辑器的跨进程 CAS。
遗留 `.pending` 不会静默删除，需显式检查后处置。没有文件 watch 自动改 live policy。
退出 seal 新请求并 join 存储 worker；晚完成只保留实际磁盘结果，不进新 epoch。
不在退出隐式保存，不存秘密或临时逐路开声列表。

## 正式 App 与兼容

原默认为 legacy。显式 `--presentation-profile unified` 或已显式保存的 profileHint
选择共享组合。优先级为 build defaults → 有效字段级存储 → 显式启动参数；启动参数
不会永久锁住字段。选择实现本身的 active profile 记录为 unified。
无文件时 persistedValues.profileHint 是实际 build default legacy；显式选择 Unified
不会冒充已经保存，未显式保存该 profile 时会显示相应 unsavedFields。

示例（仅说明，不由本任务向当前接收实例执行）：

```powershell
nearcast.exe --presentation-profile unified --presentation-capacity 2 `
  --presentation-layout auto-fit-content --presentation-audio-control automatic `
  --presentation-audio-mix exclusive --presentation-protocols hid,airplay,webcast `
  --airplay-password
```

控制只绑定 loopback。用 `--presentation-settings-file` 选择独立配置文件。
Unified 不静默接受不适用的 legacy capture/HID/backend 参数；旧单源参数继续用于 legacy。
原旧 cast.* IDs/合法单源实现保持，旧 profile 的 characterization 仍验证。
Unified 对可准确表示的 getSession/getAudio/window/status 做真实投影；多路歧义的旧全局
mutation 显式 NOT_SUPPORTED，不猜“当前一路”。WebCast 不标成 AirPlay/UxPlay。
正式安装 endpoint 独立于 HID；未 provision 时 device.getInfo 返回不可用，不把 epoch
伪装为稳定安装身份。只读正常启动不自动 provision。
本机 native AirPlay 另建受当前用户 ACL 保护的稳定身份；没有复制现有 receiver.pem。
新段落不构成改动旧默认 profile 或自动重启的授权。

## 产品验证映射

| 合同用例/义务 | 实际产品/依赖验证 |
| --- | --- |
| C01 capability/version | service + 真 AXTP endpoint；非法参数、未知版本、六字段能力 |
| C02 atomic snapshot | runtime 单锁 capture、引用一致性拒绝、combined snapshot |
| C03 reconnect | Mirror 缓冲/屏障/gap/epoch；真控制连接重连查询原操作且媒体图 epoch 不变 |
| C04 feature groups | 实际服务事件 schema、半组不可见、整组替换、端点批量背压 |
| C05 fencing | 排队后重绑定拒绝、runtime 精确 target；既有 native presentation/retention 测试 |
| C06 dedup/results | 冲突 key、未知可选字段、全局/每客户端/保留上限、过期未知、终态不变 |
| C07 audio | explicit enable、不停视频、同值不重置、真实音频 policy owner |
| C08 stop | 真 Axent HID fixture、loopback AirPlay、native WebRTC 精确停止与其他路继续 |
| C09 encoding | runtime 冻结 JSON/TLV 标量向量、>2^53/max uint64、未知可选字段、坏值拒绝 |
| C10 legacy | 原 ControlPlane broker/WebSocket characterization；Unified 歧义明确拒绝 |
| C11 privacy | 只投影白名单状态；注入私有 marker 不回显、settings 无目标/秘密 |
| C12 / PS-01 | 六项 capability、单字段类型/枚举/分区、显式 persist、缺失持久化能力 |
| PS-02 | 去重先于版本冲突、protocol set 顺序规范化 |
| PS-03 | 三种 live setter、同值 no-op、先前未应用的显式重试 |
| PS-04 / PS-05 | 三种 restart-only、activeStartup 分离、容量受限 issue、取消 pending restart |
| PS-06 / PS-07 | 保存失败保留、真实只读/占用替换失败、保存成功 live 失败的部分结果、字段级保存 |
| PS-08 / PS-09 | 外部高版本/修改拒绝、跨实例写者 lease、慢 worker 时 P0 继续、退出晚回调 fencing |
| PS-10 / PS-11 | 独立设置序列、双屏障、appliedControlRevision、配置提交期间并发快照、P1 不发 P0 操作事件 |
| PS-12 | 锁、枚举/容量选择、唯一协议集合及显式最小协议数 |

主体为 `UnifiedControlServiceTest`、`UnifiedControlHostIntegrationTest`，并复用完整
runtime/Axent/NearCast Windows 回归。隔离集成使用替换信令及合成媒体；没有桌面、
麦克风、真实发送端或公有 WebCast 房间。实际 DLL 模块路径及 SHA256 在测试内核验：
`2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B`。

正式 App 六字段验证脚本为 `scripts/Test-UnifiedAppControl.ps1`：独立端口、配置、数据和
WebView 目录，禁用所有发送端协议，只关闭它自己新建且出生时间/路径匹配的隐藏测试进程。
它没有关闭、改变或替换用户接收实例。

## 证据与复现

全部原始输出在
`C:/Users/NearHub/.codex/local-dev/nearcast-cast-control-20261020/evidence`。
最终清单另记录执行命令、退出结果、commit、构建产物和干净递归检出的指纹。
首轮/失败日志不覆盖：NearCast 首轮 74/75 的工程启动 marker 失配及修正复跑；
Axent 旧测试的基线复现、fixture 隔离及复跑；历史长稳两项间歇失败均保留。
独立干净构建曾出现一次 `axtp_control_endpoint_test` 异常退出 `0xc0000409`；
后续诊断与复跑结果单列在最终本地报告，未取得根因前不宣称该间歇问题已关闭。
单次新测试通过不抹去历史，也不宣布真实设备问题全部关闭。

先设置冻结输入环境，然后在 VS x64 dev shell 使用独立构建目录：

```powershell
$env:AXTP_SPEC_PATH='C:/Users/NearHub/.codex/local-dev/nearcast-cast-control-20261020/spec-snapshot'
$env:AXTP_SPEC_SOURCE_MODE='local-development'
cmake -S . -B C:/path/to/fresh-build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DNEARCAST_ENABLE_HID_GSTREAMER=ON -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON `
  -DGSTREAMER_1_0_ROOT_MSVC_X86_64=C:/Users/NearHub/.codex/longrun/20261020-d80986d/sdk `
  -DNEARCAST_AIRPLAY_PREBUILT_ROOT=C:/Users/NearHub/Documents/ChatGPT/NearCast/build-airplay27-deps
cmake --build C:/path/to/fresh-build --parallel 3
# 从已核验公共库路径仅复制补丁 DLL 到该独立 exe 目录，并核对 SHA256；不要复制身份目录。
$env:NEARCAST_TEST_PATCHED_AUDIO_SHA256='2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B'
ctest --test-dir C:/path/to/fresh-build --output-on-failure
./scripts/Test-AxtpDependencyBoundary.ps1
git diff --check
```

从本机对象复现：clone 此工作树的功能 checkpoint，按 `.gitmodules` 路径把每个子模块
URL 配成对应的本机源码目录，再逐层 `git -c protocol.file.allow=always submodule update
--init`，不要从远程 main 猜这些未推送 commit。机器执行的递归助手为本地开发根目录的
`clone-local-recursive.py`，拒绝覆盖已存在的目标目录，逐层记录 gitlink 并验证干净状态。
新 clone 的 runtime generator 用 frozen pnpm lock 安装依赖和 build，再运行生成漂移、
开发版本及 source-verified conformance 检查；runtime 和 Axent 分别独立构建/CTest。

## 实际验收与正式发布边界

待人工/真实设备验收：正式 App 的 HID/Apple AirPlay/浏览器 WebCast 组合，上下屏、
逐路音频听感、画面范围、码栏淡出及 8 小时有效播放。新功能没有借用旧长稳时长。
既有音频加速/畸变、WebCast 断线/STUN 及租约间歇问题继续保留，不由本次构建/计数证明关闭。
进程存活、输入/提交计数、synthetic output 和成功编译都不是真实画音全程验收。

正式发布前须采纳真实发布的协议 checkpoint/tag、替换开发 binding/下游 gitlink，
重新运行正式 release-lock、全量回归和部署/真机验收，并为补丁音频库保留来源与回归证据。
本轮没有推送、打 tag、发布 Release、自动重启现有接收端或恢复自动观察。
