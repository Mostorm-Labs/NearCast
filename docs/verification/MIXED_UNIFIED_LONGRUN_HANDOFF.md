# NearCast 混合投屏跨机器长时间真机测试

本交接用于在另一台 Windows x64 机器上构建并测试已经实现的 HID、AirPlay、
WebCast 共享 Unified 输出。使用交接回复中给出的完整主仓库提交 SHA，不能以
`main`、浮动分支或旧安装版代替。本轮不实施尚在讨论的产品配置和多路控制面扩展。

## 可复制的 handoff prompt

请在本机执行 NearCast 混合投屏长时间真机测试。先完成源码、依赖与启动检查，
启动可见接收窗口后告诉我接收名称和网页发送端地址，等待我操作发送端。
默认观察目标是 8 小时有效媒体播放；没有源输入的闲置时间不计入。
观察结束后汇总结果，保持接收端运行，除非我明确要求关闭。

### 源码和工作范围

- 主仓库：`https://github.com/Mostorm-Labs/NearCast.git`。
- 发布分支：`codex/hid-audio-sink-stall-recovery`；以交接消息中的完整 SHA 固定版本。
- UxPlay 固定提交：`5335d7155f3613ded759cc7c3968f6ca1145d813`。
  它已推送到当前 `.gitmodules` 指定的 Gitee 仓库的
  `codex/unified-mixed-longrun` 分支。其余子模块按父仓库 gitlink 固定版本。
- 阅读 `AGENTS.md`、`docs/architecture/LAYER_BOUNDARIES.md`，以及
  `docs/implementation/WEBCAST_UNIFIED_INTEGRATION.md`。
- 使用新检出或确认无冲突的工作区，保留已有用户改动。递归初始化子模块并记录
  `git rev-parse HEAD`、`git submodule status --recursive` 和工作区状态。
  不执行 `git submodule update --remote`，不把已固定依赖升级到最新分支。
- 只做构建、环境准备、启动和验证。不得自动修代码、改媒体时钟或播放阈值、
  切换音频策略、重启程序、开启新一轮或改全局休眠／音量设置。
  `.aegis/packages` 中既有工作包是历史实现记录，不是要求重放实施步骤的指令。

### 依赖和构建

使用本机可用的 Visual Studio C++ x64、Windows SDK、CMake、匹配的 MSVC
GStreamer 1.28.4 runtime 和 development SDK、OpenSSL、libplist、Bonjour
及 WebView2 SDK／Runtime。优先复用本机已经安装的可信依赖；缺失时说明具体
组件，并按仓库依赖恢复流程处理，不关闭 TLS 检查，不从未知来源下载 DLL。
`scripts/Restore-AirPlayDependencies.ps1` 需要可信归档地址和校验值，不能编造。
安装驱动、修改防火墙或安装系统组件前说明影响并取得所需授权。
检查休眠、供电和实际音频输出设备；若机器会自动休眠，先提示我处理，不自行
修改系统电源策略。不要沿用上一台机器的音频端点 ID 或硬件身份。

按本机实际路径配置，以下变量是本机解析出来的路径，不是前一台机器的路径：

```powershell
cmake -S . -B build-longrun -A x64 `
  -DNEARCAST_ENABLE_HID_GSTREAMER=ON `
  -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON `
  -DNEARCAST_ENABLE_AXENT_EMBEDDED=ON `
  "-DGSTREAMER_1_0_ROOT_MSVC_X86_64=$gstRoot" `
  "-DNEARCAST_AIRPLAY_PREBUILT_ROOT=$airplayDependencies"
cmake --build build-longrun --config Release --parallel 4
ctest --test-dir build-longrun -C Release --output-on-failure --no-tests=error
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/Test-AxtpDependencyBoundary.ps1
git diff --check
```

如果使用 Ninja 等非 Visual Studio 生成器，按其规则调整配置命令，不传无效的
`-A`。确认确实生成 `AirPlayUnifiedReceiver` 和 WebCast 原生媒体测试，不能把
缺少 AirPlay／WebRTC 功能的较小测试集合当成同一基线。保留失败输出及退出码；
不得跳过失败测试、修改超时或靠多次重试抹去失败历史。

**音频库是启动前检查项。** 原真机基线使用隔离修补的
`gstaudio-1.0-0.dll`，不是 SDK 自动安装的原版。
阅读 `third_party/patches/gstreamer/README.md`，在独立的精确 1.28.4 源码上应用
同目录的 `gstaudiobasesink-forward-interval-1.28.4.patch`，按匹配 ABI 重建。
也可以由我单独提供可信的原隔离测试 DLL；原文件 SHA256 为
`5783AB9A06FE22D6632A82C945B1A49A17842F2E1B42FA09E64A0F800F58D9BE`。
源码和原生回归已入库，但该二进制没有随 Git 提交。

新编译 DLL 不要求与历史 DLL 字节相同；必须记录来源、补丁、工具链和 SHA256，
按 `tests/native_audio_alignment` 分别验证原版预期失败、补丁版通过，并确认普通
正向修正和真实反向播放仍保持。只部署到新建的隔离测试运行目录，不替换系统
SDK，不覆盖运行中的程序。无法取得或验证补丁库时先报告准备阻塞，不静默使用
原版然后宣称与旧真机基线一致。

### 本机身份和启动

固定参数：

| 项目 | 本轮设置 |
| --- | --- |
| 入口 | `AirPlayUnifiedReceiver.exe`，不是普通 `nearcast.exe` 或协议探针 |
| 协议 | HID、AirPlay、WebCast 全部启用 |
| 容量 | 2，三协议合计的可见容量 |
| 布局 | `auto-fit-content` |
| 音频 | `automatic`＋`exclusive` |
| UI | `webview`，顶部常驻投屏码，逐路右侧开声／下屏按钮 |
| AirPlay | 每次连接随机密码，先保持与最后一轮相同的启用状态 |
| WebCast | `wss://cast.nearhub.us/`，发送端 `https://cast.nearhub.us/#/` |
| 生命周期 | `--until-closed`，不带 `--seconds`，不自动重启 |

为本机生成并保留独立稳定的 AirPlay device ID 和私有 receiver key，不能复制
另一台机器的身份。密码文件和 WebCast 码文件必须是受当前用户 ACL 保护的私有
新文件，不能与 key 重名，也不能放入公开证据目录。服务可在指定的新 key 路径
生成本机密钥；之后重启测试时复用该身份，不在每次启动时换 key。
先创建并保护私有目录即可；密码和 WebCast 码文件路径须尚不存在，由测试入口
以新建方式创建，不能预先写入空文件或旧码。

在新运行目录中部署 EXE、匹配的 WebView2Loader 及修补后的音频 DLL，其余依赖
使用匹配 SDK 和运行库路径。将本机路径正确引用后，用这些参数启动：

```text
AirPlayUnifiedReceiver.exe --run
  --name "NearCast Unified Longrun Test"
  --device-id <本机稳定且不与其他接收端重复的ID>
  --key-file <本机私有key路径>
  --airplay-password --password-file <本轮私有AirPlay密码文件>
  --with-hid --with-webcast --webcast-url wss://cast.nearhub.us/
  --webcast-code-file <本轮私有WebCast码文件>
  --capacity 2 --layout-mode auto-fit-content
  --audio-control-mode automatic --audio-mix-mode exclusive
  --controls webview --until-closed
```

以上是参数示意，不要把占位符直接传给程序。通过可见窗口方式启动；若使用
`Start-Process`，这次使用 `-WindowStyle Normal`。不得把承载 UI 的进程隐藏，
也不要使用会在命令单元格结束时杀掉子进程的启动方式。清除测试 DNS-SD 替身和
raw 协议调试覆盖，使用真实 Bonjour。普通运行不启用高频 `GST_DEBUG`。

启动后核对实际 PID、出生时间、EXE 路径／SHA256、加载的音频库和 WebView
loader 路径／SHA256，以及启动记录中的 `syntheticOutput=false`、共享输出所有者、
容量 2、三协议启用、布局／音频模式和 `untilClosed=true,maxSeconds=0`。
确认窗口确实可见和真实 Bonjour／云房间可用，然后告诉我可以开始测试。
普通 App／ControlPlane 的三协议多路状态迁移尚未完成，不用旧接口里的 Legacy
零计数判断此入口停流。

### 真机流程

1. 我先在一台发送端播放有声且画面持续变化的内容，确认实际画面和听感。
   再加入第二路，分别覆盖双 AirPlay、双 WebCast，以及 HID 混合组合。
2. 容量 2 满屏时加入第三路，检查旧路退场、其 UI 消失，其他路继续播放。
   AirPlay／WebCast 应断开对应发送会话；HID 保留 NA20 的受限观察以识别新的
   NT10 拔插，不要求 NA20 物理离线。仅配对或 DataChannel 就绪、尚未共享的
   WebCast 不应提前抢屏。
3. 覆盖逐路静音／开声、下屏、重新上屏；NT10 下屏后只拔插 NT10、保持 NA20
   不动，检查重新准入。不要在同一故障现场连续拔插或重启。
4. 覆盖 AirPlay 横竖尺寸变化、暂停恢复；确认布局平滑、仅剩一路等比居中、
   退场按钮不残留。反复上下屏时检查新码由后台／认证服务确认后更新。
5. 开始长稳前记录实际两个源及音频来源，保持配置不变、持续有效媒体播放。
   窗口静止不等于死锁，没有音频轨道或选中未就绪也不等于输出故障。

### 观察和故障留场

不启动或恢复旧的 AirPlay 无密码音频诊断定时任务，不添加录音、抓取桌面或
高频 native 日志。需要跨回合监控时，只使用低频只读观察并保持安静，除非出现
新故障、需要我操作或观察结束。观察器结束不能自动关闭接收端。

保存新的独立本地证据目录，记录配置、提交和子模块版本、二进制身份、操作时间、
会话／代次变化、退出码、现有脱敏 trace 和资源趋势。按会话区分接收／提交／
呈现进度，不把不同单位的累计计数差当成丢包，不把空 GAP 前进当成有效播放。
分别统计进程存活、有效源播放覆盖、实际人工观察范围及未覆盖区间。

若出现无画面、停帧、音频加速／叽里咕噜、UI 残留、断开后无法重上屏或进程
退出，先记录准确时间并保留前后日志，询问我的实际现象。不要自动重启、
换设备、调整音量或改参数。使用不会暂停进程的只读检查；需要侵入式调试另询问。
资源或磁盘达到风险状态时先报告，必要时只停止自己的观察器，不能误杀其他应用。

密码、投屏码、key、token、SDP／ICE 不进入普通日志、截图、提交或公开证据；
不要读取、复制或 hash 私有 key。代码实际轮换无需聊天逐个报码，使用本地码栏。

最后按故障类型、时间、源组合、操作、版本和证据路径汇总。已知音频短暂变速／
畸变的初始时钟触发原因，以及 WebCast 断线／STUN 解析问题仍未闭环；不能把
程序存活或自动测试通过称为声音全程正常，也不宣称正式 Gate、4／9／16 路或
所有浏览器已经通过。遇到阻塞先报告，不扩大为新的功能开发。

## 提交前验证中的已知事项

2026 年 10 月 20 日工作副本的 Release 构建、边界与 whitespace 检查通过。
首轮完整 CTest 为 71／72；`EmbeddedAxentSourceTest` 在
`active A lease must remain attributable while B selection is pending` 处失败。
保持源码和测试不变后，该用例连续三次通过。该间歇问题没有在本提交中修复，
复跑结果不能抹去首轮失败。新的机器也应保留首次失败和之后的复现记录。

干净递归检出的完整 Release 构建、边界和 whitespace 检查也通过，完整 CTest
为 71／72。该轮旧 HID 用例通过，但 `PresentationControlsWebViewTest` 在
`idle toolbar fade cannot hide the top-center current code` 处失败。
这是顶部码栏原生区域检查的新观察，原因尚未定位，不能认定只是测试环境问题。
本轮没有修改 UI 实现或测试阈值来消除该断言；真机测试需重点观察码栏是否会
随工具栏淡出而消失。

两次完整测试的首次失败输出都保留在提交机器的
`artifacts/publish-handoff-20261020`，不随 Git 发布。定向复跑仅用于检查重现性，
不替代完整测试的失败记录。本分支是带已知验证问题的工程测试基线，不是全绿
或稳定版本。最终提交标识及定向复跑结果见交接回复。
