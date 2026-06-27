# nearcast 后续路线图

最后更新：2026-06-24

本文档用于记录 `nearcast` 后续的主要研发规划。当前重点收敛为六条主线：

1. 继续把 HID/AXTP 作为产品主路径做长稳、热插拔、崩溃回归和隐私抢占验证。
2. AirPlay/UxPlay 已进入同进程最小可用阶段，下一步重点是 mDNS/DNSSD 发现可靠性、真机长稳、认证/音频/抢占回归。
3. HID product UI 已先落地 UxPlay 风格原生 overlay；后续再把同一套状态模型、PIN 小窗和控制语义接到 AirPlay。
4. 统一 WebSocket `ControlPlane` 已有 `cast.*` 初版，只读状态面和少量确定命令先跑起来；后续补事件可靠性、控制命令和 FlowController。
5. UI 和最小产品逻辑稳定后，再做 NearCast hosted AirPlay video HWND，以及将 UVC 旧 `SourceReaderD3D11Player` 渲染路径收敛到 `MediaRenderHost`。
6. 最后收束发布、诊断、clean-machine Bonjour/mDNSResponder 安装验证，以及远期 encoded packet 级接管研究。

## 一、整体方向

`nearcast` 当前已经不是单纯的 UVC/UAC 接收 PoC，而是在往一个更完整的 Windows 原生投屏接收端演进。项目里目前主要有两条接收路径：

- UVC/UAC 路径：USB 视频走 UVC H.264，音频走 UAC PCM，当前仍通过旧 `SourceReaderD3D11Player` / `MainWindow` 路径做 Media Foundation、DXVA、D3D11、WASAPI 播放。
- HID/AXTP 路径：通过 HID 做传输，通过 AXTP 做会话、RPC 和 STREAM 分发，再把 H.264/AAC 等媒体数据送入 `MediaCore`，由 `MediaCore` 负责队列、时钟、丢帧、解码和渲染。

下一阶段的目标不只是“能看到画面”，而是要做到：

- 能稳定接收。
- 能定位卡顿、掉帧、崩溃原因。
- 在 AirPlay 和 UI 稳定后，能通过外部控制动态调节接收端行为。
- UI 控件看起来像正式产品，而不是调试工具。
- 后续能把 `UxPlay` 的 AirPlay 接收能力迁入 `nearcast`，并且不破坏 `UxPlay` 原本已经可用的体验。

## 二、研发原则

后续所有工作尽量遵循这些原则：

- UVC/HID 主路径保持 Windows 原生低开销架构，不引入 Electron、Qt、FFmpeg、ImGui 等大型依赖。
- UVC 渲染逻辑要逐步合并到 NearCast 当前 `MediaRenderHost` / Win32 D3D11 render 体系；UVC capture/source reader 可以保留为 source adapter，但窗口、D3D11 presenter、aspect-fit、stats、overlay 和生命周期不要再各自维护一套。
- AirPlay 模式可以接受 UxPlay 带来的 GPLv3、GStreamer、OpenSSL、libplist、Bonjour SDK 等依赖，但必须在文档、构建和发布包中明确标注。
- 视频热路径上避免频繁分配内存、同步写日志、同步 flush 文件、复杂 UI 绘制。
- 流控状态先在内部日志和 stats 中显式可见，不依赖一些隐藏的 timing side effect；对外 WebSocket 流控放到阶段 4C。
- 未来统一 WebSocket control plane 应放在 NearCast 层作为 source-agnostic API，不把 HID、AirPlay、UVC 的底层指标强行伪装成同一种实现；每个 source 通过 adapter 暴露可观测状态和可执行控制点。
- HID/AXTP 接收链路要和 UI、音频尽量解耦，某个模块出问题不应该直接拖垮整个接收。
- 所有性能问题都要能通过日志、统计指标和 A/B 测试复现，而不是只凭肉眼感受。
- 到阶段 4 再实现 WebSocket 控制命令；届时命令要足够通用，后续能同时控制 HID/AXTP、UVC/UAC 和 AirPlay 接收模式。
- UxPlay 迁入要分阶段进行，先保证 AirPlay native window 行为一致，再逐步接入 nearcast 的日志、最小窗口优先级、UI、control plane、流控和 hosted window 显示；更远期若要统一渲染内核，应研究 encoded packet 级接管。
- UxPlay 最新 Windows UI/渲染基线以 `feature/native-window-overlay` 为准：Win32 主窗口、GStreamer `d3d11videosink` 通过 `GstVideoOverlay` 绑定到 video child HWND；UxPlay 现有 WebView2 控制层和 PIN 小窗只作为 NearCast 复刻 UI 时的视觉/交互参考。NearCast 第一版 UI 使用原生 Win32/Direct2D/GDI 实现，不引入 WebView2 overlay 作为默认产品路径。

### 当前实现进度盘点（2026-06-24）

以当前仓库代码为准，实际进度判断如下：

- 默认构建开关已调整为 `NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO`。依赖存在时，同一个 `build\Release\nearcast.exe` 可以同时包含 HID + AirPlay；依赖缺失时自动降级为 HID/UVC-only。`OFF` 只作为显式 HID/UVC-only 构建保留。
- HID/AXTP 已有较完整的接收链路：`HidAxtpRuntimeHost` 负责 HID transport、AXTP session、receiver-pull stream；`MediaCore` 负责 H.264 access-unit 装配、队列上限、late drop、关键帧恢复和 stats；`MediaRenderHost` 负责 Windows 原生 D3D11/WASAPI 渲染。
- HID product lifecycle 已实现：无流不显示窗口、收到流后默认最大化/类全屏显示、product 不显示 FPS、不双击切全屏、每条新流默认静音、stop 后关流/flush/mute/关窗，NA20 热插拔会清 HID/AXTP 会话并等待下一次真实 source event。仍需要 HID 真机长稳和热插拔回归。
- UVC/UAC 路径保留为诊断和 smoke，不再是当前发布阻断主线；但它的旧 `App -> MainWindow -> SourceReaderD3D11Player` 渲染实现尚未合并到 `MediaRenderHost`，后续需要作为 render 底座统一项处理。
- AirPlay 2A/2B 已完成代码层集成：`third_party/uxplay` 基于 `feature/native-window-overlay` 派生分支，NearCast 侧有 `UxPlayRuntime` wrapper，UxPlay 暴露 embedded entry/stop hooks，`native_window.cpp` 已纳入构建，shared texture 路线保持禁用。
- AirPlay runtime 已按产品参数启动：`-n <name>`、`-pw`、`-nh`、`-fs`、`-nohold`、默认 `-amute`；UxPlay 内部 WebSocket 默认不启用，只有显式 `--airplay-ws-port` 才打开。每个新 AirPlay session 默认静音，AirPlay 只有在 `cast.sessionStarted` 后才触发 HID 隐私抢占。
- AirPlay native window 已能跑通基本启动和本机 smoke，日志覆盖 DNSSD/RAOP/GStreamer/native HWND。当前新增待办是 mDNS/DNSSD 发现可靠性：测试中仍出现 iOS/macOS 偶发搜索不到服务，需要做持续注册状态观测、自愈重发布和 clean-machine Bonjour/mDNSResponder 验证。
- UI 方面，HID product overlay 已替换为 UxPlay 风格的原生 Win32/GDI+ pill toolbar；`src/ui/OverlayControls.*` 仍属于旧 UVC/legacy 路径。统一 `CastUiState` / `CastUiCommand` / AirPlay PIN 小窗还未完成。
- 最小 source selection / privacy arbitration 已落地：`--source all` 和不传 `--source` 会启动 HID + AUTO/ON 编译进来的 AirPlay，UVC 默认不启动；product 模式使用“新源抢占旧源”，debug 模式不踢下线。该能力仍需 HID/AirPlay 交替真机长稳。
- 统一 WebSocket `ControlPlane` 已有基础实现：`src/control/ControlPlane.*` 监听 `127.0.0.1:7020`，只暴露 `cast.*`，初步支持 `cast.getStatus`、`cast.getPinCodeConfig`、`cast.setAirPlayName`、`cast.subscribeEvents`、`cast.getFlowControlState`、`cast.requestKeyFrame`、`cast.stopSession`，`cast.setRenderFps` 和 `cast.setFlowPolicy` 目前只注册并返回 unsupported。4A 需要补齐事件可靠性和状态准确性验证；4B/4C 尚未完成。
- 单实例保护、AirPlay 依赖打包脚本、release ZIP runtime 目录探测已经落地；Bonjour/mDNSResponder 的安装/修复和干净机器发现验证仍是发布阻断风险。

### 阶段顺序修正

从当前状态看，后续阶段顺序应调整为：

1. 阶段 1：HID/AXTP 默认路径已进入产品化回归期，重点是长稳、热插拔、stop/close/sender disconnect 和崩溃复现。
2. 阶段 2：AirPlay/UxPlay native window 已能启动和投屏，下一步优先补 mDNS/DNSSD 发现可靠性和真机长稳，而不是先做 hosted HWND。
3. 阶段 3：HID product lifecycle、source selection、隐私仲裁和 HID 新 overlay 已完成代码层落地；后续先补 AirPlay 原生 UI/PIN 小窗，再做旧 UI 清理。
4. 阶段 4：统一 WebSocket `ControlPlane` 4A 已提前落地基础版，协议名固定为 `cast.*`；后续按状态面硬化、确定性命令、FlowController 三步继续。
5. 阶段 3 后置：UI 控制与 UxPlay 模型替换稳定后，再验证 NearCast hosted video HWND，并合并 UVC 旧渲染逻辑到 `MediaRenderHost`。这两项是后续统一窗口/render 底座工作，不阻塞当前最小产品版本。
6. 阶段 5：统一打包、发布、诊断矩阵、clean-machine Bonjour/mDNSResponder 验证和更自动化的压力策略。
7. 阶段 6：只有前面稳定后，才研究 encoded packet 级接管；不走 shared texture/decoded-frame D3D11 桥接。

旧的“手动 WebSocket 流控”草案已从阶段 1、阶段 2、阶段 3 移除。它只在阶段 4C 作为 `ControlPlane` / `FlowController` 的最后子迭代出现，不再作为 AirPlay 集成、UI 替换或 mDNS 修复的前置任务。

### 唯一执行顺序

后续按下面这张清单推进。每一步都应该能单独提交、单独验证；没有通过当前步，不进入下一步。

0. 持续基线：默认 `AUTO` 构建在有依赖时产出 HID+AirPlay 合一版本，缺依赖时能降级；HID tests、ControlPlane tests 和 release smoke 继续通过。
1. 已完成代码层，继续回归：HID product lifecycle、默认静音、lazy window、无 FPS、NA20 热插拔、stop/close/sender disconnect 清理。
2. 已完成代码层，继续回归：AirPlay 2A/2B native window、4 位数字 password、默认静音、UxPlay embedded runtime、`-nh/-fs/-nohold`、内部 WS 默认关闭。
3. 当前 P0 TODO：AirPlay mDNS/DNSSD 发现可靠性。补持续注册状态观测、自愈重发布、network/Bonjour 变化监听、clean-machine Bonjour/mDNSResponder 验证。
4. 当前 P0 回归：HID/AirPlay product 隐私仲裁。AirPlay PIN required 不抢占 HID，只有 `cast.sessionStarted` 后抢占；AirPlay 停止后 HID 不应残留后台投屏。
5. 已完成代码层，继续回归：HID UxPlay 风格 product overlay；后续只做边缘/清晰度微调和性能 A/B。
6. 进行中：ControlPlane 4A 基础版硬化。固定 `cast.*` 协议，补状态准确性、事件订阅可靠性、AirPlay DNSSD/PIN/session 状态暴露。
7. 未开始：AirPlay UI 3E。把 NearCast 原生 UI/PIN 小窗接到 AirPlay native window 模式，不引入 WebView2 overlay。
8. 未开始：ControlPlane 4B。补确定性命令，例如 `cast.setMuted`、`cast.setWindowState`、PIN policy/rotate 等，语义不确定的命令继续返回 unsupported。
9. 未开始：ControlPlane 4C。补 `FlowController`，让 `cast.setRenderFps` 和 `cast.setFlowPolicy` 从 unsupported 进入可控策略。
10. 未开始：Hosted 3G。把 GStreamer `d3d11videosink` 绑定到 NearCast 管理的 hosted video HWND，保留 UxPlay native window fallback。
11. 未开始：Render 3H。把 UVC 的旧 `SourceReaderD3D11Player` 渲染逻辑合并到 `MediaRenderHost`，保留旧路径作为临时 fallback。
12. 持续发布：AirPlay 依赖包、release ZIP、诊断脚本、Bonjour/mDNSResponder 安装/修复和干净机器发现验证。
13. 远期 6：只有前面稳定后，才研究 encoded packet 级接管；不走 shared texture/decoded-frame D3D11 桥接。

## 三、Windows 实测路径：HID Media Streaming、AirPlay、UVC Smoke

当前代码已经形成四种 source selection 入口：

- `--source all` 或不传 `--source`：启动 HID + AUTO/ON 编译进来的 AirPlay；AirPlay 依赖缺失且处于 AUTO 时会自动跳过；UVC 暂不进入 all。
- HID/AXTP media streaming：`--source hid` 或实验室快捷参数 `--hid-debug`。
- AirPlay：`--source airplay`；`NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO` 默认探测仓库内 `third_party/prebuilt/airplay` 和本机依赖，依赖齐全时链接并启动 embedded UxPlay runtime；`ON` 强制要求 AirPlay，`OFF` 保留 HID/UVC-only 构建。
- UVC/UAC：只有显式 `--source uvc` 才进入旧 UVC 路径。

实测优先级固定为：

1. HID/AXTP media streaming：当前最重要的实际使用路径，作为 P0 必测。
2. AirPlay：下一条要打通的新能力，作为 P1 必测。
3. UVC/UAC：当前没有实际使用场景，只保留 P2 冒烟测试，确认没有明显破坏默认程序启动和窗口渲染即可。

下一步 Windows 实测要把三条路径分开验证，不要混在一次测试里判断。每次测试都要保存：

- nearcast exe 同目录下的 `nearcast-*.log`。
- 如果使用诊断脚本，保存 PowerShell 输出和生成的 dump 目录。
- 命令行完整参数。
- 当前 git commit、submodule commit、构建配置、是否开启 AirPlay。
- Windows 版本、CPU/GPU、显示器分辨率和缩放比例。
- 设备信息：UVC/UAC 设备名、HID VID/PID/usage page、iPhone/macOS 型号和系统版本。

### 3.1 Windows 基础环境

本地 Windows 环境按 VS2026/MSVC x64 作为主要验证环境。

基础工具：

- Visual Studio 2026，安装 C++ 桌面开发工作负载和 Windows SDK。
- CMake，先用 `cmake --help` 确认本机是否已经支持 VS2026 generator。
- Git，确保 submodule 能更新。
- 可选 Ninja：如果 CMake 暂时没有 VS2026 generator，就从 VS2026 Developer Command Prompt 使用 Ninja。

依赖准备：

- UVC/HID 默认构建不需要 GStreamer、OpenSSL、libplist、Bonjour。
- AirPlay 构建需要 GStreamer 官方 MSVC x86_64 SDK。
- AirPlay 构建需要 OpenSSL 和 libplist，优先通过 vcpkg/CMake package。
- AirPlay 构建需要 Bonjour SDK，通过 `DNSSD_ROOT_DIR` 或默认 `C:\Program Files\Bonjour SDK` 查找。

建议记录这些环境变量：

```bat
echo %GSTREAMER_1_0_ROOT_MSVC_X86_64%
echo %DNSSD_ROOT_DIR%
echo %VCPKG_ROOT%
where cmake
where git
where cl
cmake --version
cmake --help
```

### 3.2 构建验证矩阵

第一组：默认构建，验证 HID 主路径不受 AirPlay 依赖影响；UVC 只做默认入口冒烟。

```bat
git submodule update --init --recursive
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

如果 VS2026 generator 不能被当前 CMake 自动识别，改用 VS2026 Developer Command Prompt + Ninja：

```bat
cmake -S . -B build -G Ninja
cmake --build build --config Release --parallel
ctest --test-dir build --output-on-failure
```

默认构建通过标准：

- `nearcast.exe` 能生成。
- `HidAxtpProtocolTest` 和 `HidAxtpWebSocketControlTest` 通过。
- 构建过程不要求 GStreamer、OpenSSL、libplist、Bonjour。
- `nearcast.exe --hid-debug` 是默认构建的核心验证入口。
- `nearcast.exe --source airplay` 应明确日志提示当前 build 未启用 AirPlay runtime，而不是崩溃。

第二组：AirPlay AUTO/ON 构建，验证依赖、UxPlay targets 和 runtime 边界。

```bat
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
```

如果使用 vcpkg：

```bat
cmake -S . -B build -A x64 ^
  -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON ^
  -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake
cmake --build build --config Release --parallel
```

AirPlay 构建通过标准：

- 缺依赖时，CMake 明确列出缺 GStreamer、OpenSSL、libplist、Bonjour 中哪一项。
- 依赖齐全时，`nearcast_uxplay_*` 子库和 `nearcast.exe` 链接成功。
- `nearcast.exe --source airplay --airplay-name nearcast --airplay-debug` 能进入 UxPlay runtime，而不是 `ERROR_NOT_SUPPORTED`。

### 3.3 统一启动与日志收集

所有实测优先用诊断脚本启动，这样能收集启动前崩溃、DLL 缺失、dump 和日志尾部：

```powershell
powershell -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 -ExePath .\build\Release\nearcast.exe --video-backend self-test
```

Release zip 场景：

```powershell
powershell -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1
```

每个 case 至少保存：

- 启动命令。
- `nearcast-*.log` 完整文件。
- 如果崩溃，保存 `.dmp`。
- Windows 事件查看器中的应用错误记录。
- 任务管理器或性能监视器里 CPU/GPU/内存变化。

崩溃分类：

- 没有生成 nearcast 日志：优先查 DLL 缺失、VC runtime、GStreamer/Bonjour/OpenSSL/libplist 运行库。
- 有日志但无窗口：查 source mode、window 创建、renderer init。
- 有窗口但无画面：查首帧输入、解码、present、GStreamer pipeline。
- 播放一段时间后退出：查最后 checkpoint、dump、内存/handle/thread 增长。

### 3.4 HID/AXTP Media Streaming 实测路径

HID/AXTP media streaming 是当前最重要的实测路径。所有修复和发布判断都优先围绕 HID streaming 进行。

HID 首先确认设备发现和选择，不直接进入长稳。

设备枚举：

```bat
build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 list-hid
build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 handshake
```

nearcast 快捷启动：

```bat
build\Release\nearcast.exe --hid-debug
```

等价显式启动：

```bat
build\Release\nearcast.exe --source hid --vid 0x0581 --pid 0x2581 --usage-page 0x81
```

基础通过标准：

- 日志列出 HID 候选设备。
- 最终匹配 VID/PID/usage page 对应接口。
- 状态机至少走到 `transport-open`、`session-open`、`video-open`、`audio-open`、`rendering`。
- 能看到视频画面，能听到音频。
- `MediaCore` 每秒 stats 正常输出。

HID 功能测试：

```bat
build\Release\nearcast.exe --hid-debug --hid-muted
build\Release\nearcast.exe --hid-debug --hid-no-audio
build\Release\nearcast.exe --hid-debug --no-overlay
build\Release\nearcast.exe --hid-debug --hid-auto-keyframe-on-drop
```

验证点：

- `--hid-muted` 启动时静音，但音频 chunk 仍被消费。
- `--hid-no-audio` 不打开音频流，视频不受影响。
- `--no-overlay` 能用于 A/B 判断 UI overlay 是否影响 present。
- 不带 `--hid-auto-keyframe-on-drop` 时，drop 只记录不自动请求关键帧。
- 带 `--hid-auto-keyframe-on-drop` 时，连续 drop burst 后最多每 1000ms 请求一次关键帧。

HID 稳定性测试：

- 1080p25 连续运行 30 分钟。
- 期间做 10 次静音/取消静音。
- 期间做 10 次最大化/恢复。
- 期间拖动窗口和改变窗口比例。
- 结束投屏按钮、ESC/window close、sender 断开分别测试一次。
- 同一进程内重复 start/stop 如果当前 UI/流程支持，就至少做 10 次；如果暂不支持同进程重连，则记录为限制。

HID 通过标准：

- 30 分钟无崩溃。
- 内存、handle、线程数量不持续增长。
- HID reports/bytes、AXTP video/audio chunks、MediaCore received/delivered/drop 都持续有合理数据。
- video queue depth 不无限增长。
- A/V delta 不持续发散。
- Stop/Shutdown 日志能看到本地 stream close、MediaCore stop、transport close。

### 3.5 AirPlay 实测路径

AirPlay 是第二优先级。当前应统一使用 `build\Release\nearcast.exe` 判断 HID/AirPlay 合一版本是否完成；`build-airplay` 只保留为旧测试目录兼容。

依赖检查：

```bat
echo %GSTREAMER_1_0_ROOT_MSVC_X86_64%
echo %DNSSD_ROOT_DIR%
cmake -S . -B build -A x64
```

启动：

```bat
build\Release\nearcast.exe --source airplay --airplay-name nearcast --airplay-debug
```

发现验证：

- iPhone 控制中心能看到 `nearcast`。
- macOS 屏幕镜像列表能看到 `nearcast`。
- 日志能看到 DNSSD 初始化、RAOP port、AirPlay service 注册。
- 如果看不到设备，优先检查 Bonjour 服务、Windows 防火墙、同网段、UDP 5353、TCP RAOP 端口。

连接和播放验证：

```bat
build\Release\nearcast.exe --source airplay --airplay-name nearcast
build\Release\nearcast.exe --source airplay --airplay-name nearcast --airplay-pin 1234
build\Release\nearcast.exe --source airplay --airplay-name nearcast --airplay-password 1234
build\Release\nearcast.exe --source airplay --airplay-name nearcast --airplay-no-audio
build\Release\nearcast.exe --source airplay --airplay-name nearcast --airplay-video-sink d3d11videosink --airplay-debug
```

验证点：

- 默认裸 `-pw` 模式可以显示 UxPlay 随机 4 位密码 toast，并连接出画面。
- `--airplay-password 1234` 显式固定 password 模式可以认证连接，但不会显示随机密码 toast。
- `--airplay-pin 1234` 作为 NearCast 兼容别名也能映射到 UxPlay `-pw`。
- 默认音频可播放。
- `--airplay-no-audio` 后视频正常，音频不播放。
- 日志能看到 client connect/disconnect、首个 video stream、首个 audio stream。
- sender 主动断开后进程不崩溃，端口释放。

AirPlay 稳定性测试：

- 1080p25 或 1080p30 镜像运行 30 分钟。
- 期间切换手机横竖屏。
- 期间断开再连接 5 次。
- 期间测试视频 App、桌面镜像、照片/浏览器滚动等不同内容。
- 记录首帧时间、CPU/GPU/内存、卡顿体感、音频连续性。

AirPlay 通过标准：

- 能被 iPhone/macOS 发现。
- 能连接并显示 1080p 镜像。
- 音频默认可用，`--airplay-no-audio` 生效。
- 默认随机密码 toast 认证路径通过；`--airplay-password 1234` 和 `--airplay-pin 1234` 作为固定密码路径也能映射到 UxPlay `-pw 1234`。
- 断开、关闭进程、再次启动不会残留端口。
- nearcast 日志足够判断失败阶段：依赖加载、GStreamer init、DNSSD 注册、RAOP 启动、client 连接、首帧、音频。

### 3.6 UVC/UAC 冒烟测试路径

UVC/UAC 当前没有实际使用场景，不再作为发布阻断主线。它主要用于确认默认入口、自检窗口和基本设备枚举没有被明显破坏；在后置 Render 3H 之后，还要确认 UVC 已经走新的 `MediaRenderHost` 路径，而不是旧独立 D3D11 presenter。

基础自检：

```bat
build\Release\nearcast.exe --video-backend self-test
build\Release\nearcast.exe --video-backend self-test --no-overlay
```

通过标准：

- 自检彩条出现。
- overlay 开启和 `--no-overlay` 都能正常显示。
- 窗口拖动、最大化、恢复、ESC 行为正常。

可选 UVC 设备 smoke：

```bat
build\Release\nearcast.exe --uvc-match "Wireless transceiver NA20 " --video-fps 25
```

UVC smoke 通过标准：

- 日志能枚举 UVC 设备。
- 能显示画面或明确记录设备/格式/驱动失败原因。
- Render 3H 后，日志能明确显示当前使用 `MediaRenderHost` UVC render path；旧 `SourceReaderD3D11Player` 只能作为显式 fallback。
- UVC 失败不阻断 HID streaming 发布，除非它暴露出共享启动、日志、D3D、窗口生命周期的通用崩溃。

### 3.7 三路径对比和发布判定

每次准备发布前都要跑一轮最小矩阵：

- HID 1080p25 30 分钟。
- HID stop/close/sender disconnect。
- AirPlay 构建 configure。
- AirPlay discovery。
- AirPlay 1080p 10 分钟。
- AirPlay disconnect/reconnect。
- UVC self-test。
- 可选 UVC 设备 smoke。

发布判定：

- 默认包必须保证 HID streaming 不因 AirPlay 依赖缺失而失败。
- AirPlay 包或 AirPlay 构建说明必须明确依赖。
- 如果 AirPlay 依赖打包未完成，不发布“开箱即用 AirPlay”版本，只发布源码/开发构建说明。
- 如果 HID streaming 出现性能倒退，阻断发布。
- 如果 AirPlay discovery/playback 不通过，阻断 AirPlay 发布，但不阻断 HID-only 发布。
- UVC smoke 失败默认不阻断发布；只有暴露共享基础设施崩溃时才阻断。

实测问题回传格式建议：

```text
source: uvc | hid | airplay
command:
commit:
build: default | airplay
windows:
device:
symptom:
expected:
log:
dump:
repro rate:
```

## 四、阶段 1：调试完成当前 HID/AXTP 版本

### 目标

把当前 HID/AXTP 版本调试到可以稳定工作的状态，至少满足：

- 可以正确打开目标 HID 设备。
- 可以完成 AXTP 会话初始化。
- 可以打开视频流和音频流。
- 可以持续接收 H.264 视频数据和音频数据。
- 可以正常渲染画面和播放声音。
- 可以在队列过大、解码变慢、渲染变慢时进行基本流控。
- 可以通过日志判断问题发生在 HID 传输、AXTP 分包、解码、渲染、音频还是 UI。

### 当前已有基础

当前项目已经具备这些基础能力：

- `--source hid` 启动 HID 接收模式。
- 支持通过 HID path 或 VID/PID 选择设备。
- 支持配置 HID report id、输入 report size、输出 report size、读取超时、读取 buffer 等参数。
- 已有 AXTP runtime host。
- 已有 AXTP 标准 RPC 方法注册。
- 已有可选 WebSocket JSON-RPC 控制入口。
- 已有 `MediaCore` 负责媒体输入、队列、时钟映射、丢帧和渲染。
- 已有 H.264 feed mode：
  - `stream-chunk`
  - `annexb-access-unit`
- 已有音频禁用、静音等基础选项。
- 已有部分渲染帧率、丢帧、A/V cursor delta 等统计信息。

### 1.1 HID 传输可靠性

需要重点确认 HID 设备打开和读写流程：

- 确认 `--hid-path` 能稳定打开指定设备。
- 确认 `--hid-vid`、`--hid-pid`、`--hid-serial` 的设备筛选逻辑可靠。
- 确认 `--hid-report-id` 和实际设备 report id 一致。
- 确认输入 report size、输出 report size 和设备描述符一致。
- 确认读线程在超时、设备拔出、读失败时可以安全退出。
- 确认写指令失败时能够返回明确错误，而不是静默失败。

需要补充或完善的日志：

- HID 打开参数。
- 最终匹配到的设备路径。
- 设备 friendly name、vendor id、product id、serial。
- 输入/输出 report size。
- read timeout 配置。
- 实际读到的 report 数量和字节数。
- 读失败、写失败、设备断开、权限不足等错误原因。

常见失败要能在日志里直接看出来：

- 找不到设备。
- 设备被其他程序占用。
- 权限不足。
- report size 配错。
- report id 配错。
- AXTP session 没有响应。
- AXTP stream 已经打开但没有收到媒体 chunk。

### 1.2 AXTP 会话和 stream 生命周期

需要把启动和关闭流程梳理清楚。

启动流程建议明确记录为：

1. 打开 HID transport。
2. 初始化 AXTP session。
3. 注册或确认 RPC 方法。
4. 发送 `video.openStream`。
5. 发送 `audio.openStream`。
6. 创建或启动 `MediaCore`。
7. 接收视频和音频 STREAM payload。
8. 解码、渲染、播放。

关闭流程需要覆盖这些场景：

- 点击结束投屏按钮。
- 按 ESC 关闭或恢复窗口。
- 关闭窗口。
- 发射端主动关闭 stream。
- HID 设备断开。
- 程序退出。
- 崩溃前日志 flush。

需要确保生命周期是幂等的：

- 重复调用 start 不应该重复创建不可控资源。
- 重复调用 stop 不应该 double free。
- 音频失败不应该阻止视频关闭。
- 视频失败不应该让 HID 读线程无法退出。
- 关闭一次投屏后，不应该必须重启进程才能再次投屏。

建议记录的状态机：

- `disconnected`
- `transport-opening`
- `transport-open`
- `session-opening`
- `session-open`
- `video-opening`
- `video-open`
- `audio-opening`
- `audio-open`
- `rendering`
- `stopping`
- `stopped`
- `failed`

### 1.3 基础流控

当前阶段的流控目标先保持保守：不追求特别复杂的自适应算法，优先避免延迟无限增长。

基本原则：

- 视频队列必须有上限。
- 音频队列必须有上限。
- 渲染来不及时，应该丢掉过期视频帧，而不是无限排队。
- 静音时也要继续消费音频数据，不能因为静音导致上游堵住。
- 降低渲染帧率时，也要继续消费 HID/AXTP 输入。
- 队列过大或连续丢帧后，可以请求关键帧恢复。

建议初始参数：

- 视频队列目标：2 到 4 帧。
- late frame 阈值：80ms 到 150ms，后续根据实测调整。
- 关键帧请求防抖：500ms 到 1000ms。
- stats 日志频率：1 秒一次。
- 不允许在视频线程里同步 `FlushFileBuffers`。

需要记录的流控指标：

- HID 每秒输入字节数。
- HID 每秒 report 数。
- AXTP 每秒 stream chunk 数。
- H.264 每秒 access unit 数。
- 音频每秒 chunk 数。
- 输入 fps。
- 解码 fps。
- 渲染 fps。
- 丢帧 fps。
- late frame 数量。
- 视频队列深度。
- 音频队列深度。
- 解码错误数。
- 关键帧请求次数。
- A/V cursor delta。
- 距离上一帧视频的时间。
- 距离上一段音频的时间。

这些指标需要尽量同时出现在：

- 本地日志。
- 可选的画面诊断 overlay。
- 阶段 4 之后的 WebSocket status 响应。阶段 1 只要求本地日志和可选诊断 overlay。

### 1.4 HID 版本验收标准

HID/AXTP 阶段完成的最低标准：

- 1080p25 可以稳定运行 30 分钟。
- 内存不会持续增长。
- handle/thread 数量不会持续增长。
- 点击结束投屏可以干净退出。
- 静音、取消静音不会导致接收阻塞。
- 全屏、恢复、拖动窗口不会导致崩溃。
- 发射端断开后，接收端不会卡死。
- 同样输入下，多次 start/stop 不会崩溃。
- 日志能明确判断当前瓶颈是输入、解码、渲染、音频还是流控。

## 五、阶段 2：先集成 AirPlay，并跑通 UxPlay native window

这一阶段先做 AirPlay 播放链路，不做 UI 替换，不做统一 WebSocket，不做 shared texture。目标是先确认 NearCast 能稳定启动 UxPlay、能被设备发现、能连接、能渲染。

2B 之后不再继续把 NearCast hosted video HWND 和 UVC render 合并作为 UI 前置条件。当前 AirPlay native window 已能形成可运行产品雏形，下一步先进入阶段 3，补 HID product lifecycle、source selection、隐私独占和最小 UI 控制。Hosted HWND 与 UVC render 合并后移到阶段 3 完成 UI 控制与 UxPlay 模型替换之后。

### 2.1 当前缺口

当前仓库已经有：

- `--source airplay` CLI。
- `AirPlayReceiverHost` 生命周期骨架。
- `third_party/uxplay` submodule。
- `NEARCAST_ENABLE_AIRPLAY_UXPLAY` opt-in 开关。

2A 已完成：

- 依赖齐全环境下的 opt-in AirPlay MSVC 构建通过。
- `nearcast.exe --source airplay` 能进入 embedded UxPlay runtime，并输出 native Windows video window 启动日志。

2B 已建立诊断和验证路径，并完成本机 runtime smoke：

- `Run-nearcast-Diagnostics.ps1 -AirPlay` 能为 AirPlay smoke 预置 GStreamer、DNSSD 和 vcpkg runtime `PATH`，并打印关键 DLL 探测结果。
- NearCast/UxPlay 日志能覆盖 runtime 模式、DNSSD 初始化、DNSSD RAOP/AirPlay 注册成功、RAOP 端口、native HWND 和 `GstVideoOverlay` sink 绑定。
- 本机 `powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 -AirPlay ... -ObserveSeconds 12 -StopAfterObservation` 已通过；进程在观察窗口内保持运行，脚本清理后没有新增 crash dump。

但当前还没完成，需要进入后续阶段处理：

- iPhone/macOS discovery、RAOP 连接和镜像播放长稳验证。
- AirPlay mDNS/DNSSD 发现可靠性：当前日志能证明初始注册常常成功，但测试中仍会偶发 iOS/macOS 搜不到服务，需要新增持续状态观测和自愈重发布。
- 最小 source 仲裁与隐私独占已实现代码层，仍需 HID/AirPlay 真机交替回归；更细的 show/focus/topmost 规则放到后续 UI/window 迭代。
- NearCast hosted video HWND 路径，已后移到阶段 3 后置迭代。
- UVC 渲染合并到 `MediaRenderHost`，已后移到阶段 3 后置迭代。

### 2.2 迭代 2A：修正 opt-in 构建

任务：

- 更新 `cmake/NearcastUxPlay.cmake`，以 `feature/native-window-overlay` 当前源码为准。
- 补齐或重建 `uxplay_runtime.*` 适配边界，不能继续假设旧 wrapper 存在。
- 将 UxPlay `renderers/native_window.cpp` 加入 NearCast opt-in renderer target。
- 默认构建使用 `NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO`，依赖齐全时启用 AirPlay，依赖缺失时不要求 GStreamer/OpenSSL/libplist/Bonjour 并自动降级。
- AirPlay opt-in 构建缺依赖时要清楚报错。

验收：

- 默认构建和现有 HID tests 继续通过。
- `cmake -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON` 缺依赖时能明确列出缺什么。
- 依赖齐全时，AirPlay opt-in build 能链接 `nearcast.exe`。

### 2.3 迭代 2B：跑通 UxPlay native window

任务：

- 第一版保留 UxPlay 自己的 native window 行为。
- 不接 NearCast 主窗口。
- 不替换 UI。
- 不新增统一 WebSocket。
- 只验证 DNSSD/Bonjour、RAOP、4 位数字 password auth、音频开关、stop/shutdown、断开重连。
- 记录 UxPlay 自带 WebView2 overlay 的视觉和交互，但只作为后续原生 UI 复刻参考。

验收：

- 诊断和 smoke 路径已建立，本机 12 秒 runtime smoke 已通过；真机发现、连接和播放结果需要按 3.5 实测矩阵补录。
- iPhone/macOS 能发现 NearCast AirPlay receiver。
- 能连接并显示 1080p 镜像。
- `d3d11videosink` + `GstVideoOverlay` + UxPlay native `video_hwnd` 稳定显示。
- 断开、停止投屏、退出进程后不残留端口或异常线程。
- 日志能定位失败发生在依赖加载、DNSSD、RAOP、GStreamer、native HWND 还是 video sink。

### 2.3.1 TODO：AirPlay mDNS/DNSSD 发现可靠性

问题判断：

- 近期日志里能看到 `dnssd.dll` 加载、RAOP service 和 AirPlay service 注册成功，因此当前问题不应只按“启动注册失败”处理。
- iOS/macOS 偶发搜不到 AirPlay 服务，更像是 Bonjour/mDNSResponder 服务状态、网络接口变化、DNS-SD callback 未持续 pump、service conflict、注册后掉线或发布状态不可观测导致的可靠性问题。
- 这个 TODO 优先级高于 hosted HWND 和 AirPlay UI，因为服务发现不稳定会直接阻断真实用户连接。

任务：

- 在 AirPlay/DNSSD 侧新增可观测状态：DNSSD DLL 路径、Bonjour/mDNSResponder 可用性、RAOP/AirPlay service name、port、注册状态、last error、last callback time、conflict/republish count。
- 检查并改造 UxPlay DNSSD 注册 callback 处理：不能只在注册后短暂 pump 一次，需要有持续 callback pump 或等效 watch，确保 conflict/error/reconfirm 能被日志和状态面捕获。
- 新增 `AirPlayDiscoveryWatchdog` 或同等轻量机制：定期检查 advertising 状态，不对每个周期重启 runtime，只在明确 DNSSD error、Bonjour service restart、网络接口变化或长时间 callback 异常时 debounce republish。
- 监听 Windows 网络变化和 Bonjour/mDNSResponder service 状态变化；网络接口变更、从公网/专用网络切换、睡眠恢复后，允许受控重发布 RAOP/AirPlay service。
- 将 DNSSD advertising 状态接入 `AirPlayReceiverHost::StatusSnapshot()` 和 `cast.getStatus`，并通过 `cast.statusChanged` 在注册成功、冲突、重发布、失败时发事件。
- 扩展 `Run-nearcast-Diagnostics.ps1 -AirPlay`：打印 Bonjour/mDNSResponder service 状态、`dnssd.dll` 来源、UDP 5353/mDNS 基础环境提示、当前发布名和 RAOP/AirPlay 端口；缺失只报警，不在脚本层直接失败。
- 发布侧补 clean-machine 验证：release ZIP 能带 `dnssd.dll`，但 Bonjour/mDNSResponder service 安装/修复仍需要 installer 或文档明确；发现失败时先能从日志判断是 service 缺失、注册冲突、接口不可见还是 runtime 未发布。

验收：

- AirPlay receiver 启动后，`cast.getStatus` 能明确返回 advertising state，而不是只能从启动日志猜。
- iPhone/macOS 连续刷新搜索列表 30 分钟，服务不应随机消失；如果消失，日志必须给出 DNSSD/Bonjour/network 层的可追踪原因。
- 断网/切网/睡眠恢复/Bonjour service restart 后，NearCast 能 debounce 重发布服务，进程不崩溃，AirPlay runtime 不被无谓重启。
- RAOP/AirPlay name conflict 能被日志和状态面标记，并能通过重发布或改名策略恢复。
- 干净 Windows 机器上能区分“依赖 DLL 在 ZIP 中”与“Bonjour/mDNSResponder service 未安装或不可用”这两类问题。

### 2.4 原 2C/2D 后移说明

原计划中的 “接入 NearCast hosted video HWND” 和 “合并 UVC 渲染到 `MediaRenderHost`” 不再作为阶段 2 的后续阻塞项。原因是 AirPlay native window 已经能跑通，产品已经具备最小雏形；继续先做 hosted HWND/UVC render 合并会推迟最小版本使用。

这两项保留为阶段 3 完成 UI 控制与 UxPlay 模型替换后的后置迭代：

- Hosted 3G：接入 NearCast hosted AirPlay video HWND。
- Render 3H：合并 UVC 旧渲染逻辑到 `MediaRenderHost`。

## 六、阶段 3：完成 UI 控制与 UxPlay 模型替换

### 目标

当前 UI 先要保住最基础的三类控制能力：

- 结束投屏。
- 音频开关。
- 全屏/恢复。

但最终目标不是继续演进 NearCast 旧三按钮 overlay，而是用 UxPlay 当前稳定 UI 的产品模型替换 NearCast product overlay。这里的替换只吸收 UxPlay 的窗口生命周期、控制语义、视觉密度和状态展示，不引入旧 Electron demo 技术栈。

它们要做到：

- 样式统一。
- 大小接近之前参考图里的比例。
- 清晰、不糊。
- 在无边框窗口、普通窗口、最大化、类全屏状态下都可用。
- 不再为了 UI 预留右侧黑边。
- 控件浮在视频画面上，但不明显遮挡主体内容。

### 3.0 最小 source 仲裁与隐私独占

AirPlay native window 已经可以运行，阶段 3 的第一步不是立刻改 hosted HWND，而是让 HID 和 AirPlay 能作为同一个产品进程协作：命令行选择 receiver，product 模式只允许一个 source 正在显示/拉流，新 source 抢占旧 source，旧 source 必须被强制停止，不能在后台继续投屏。

#### 3.0A HID product lifecycle

状态：已实现，仍需 HID 真机回归。

任务：

- HID product 模式使用 lazy video window：无流时不显示 render window。
- HID product 模式不显示 FPS overlay，不启动 FPS timer。
- HID product 模式禁用双击全屏/恢复；debug 模式保留双击切换。
- HID product 点击 stop 后执行 `StopActiveStreams("renderer-end")`、flush、mute、关闭窗口，并关闭 renderer auto-start。
- stop 后进入“等待下一次真实 source-state 事件”门闩；旧 chunk、初始探测或普通重试不得自动重开窗口。
- 下一次 HID `available/receiving/streaming` source-state 事件到来后，先解除门闩并请求 source 激活，再重新 receiver-pull。
- debug 模式保持窗口常驻、FPS、open streams 调试按钮和多流调试行为。

验收：

- Product 无流时没有 render window。
- Product 有流时显示 UxPlay 风格 mute/stop toolbar，但没有 FPS overlay。
- Product 双击不切换全屏；debug 双击仍可切换。
- Product 点击 stop 后窗口关闭、流关闭、不会自动重开；设备再次发出 source-state 后才重新 open stream。

#### 3.0B source selection / supervisor

状态：已实现，仍需实际启动组合验证。

任务：

- `--source hid|airplay|uvc` 保持显式单 receiver 启动。
- 新增 `--source all`；不传 `--source` 时等价于 `all`。
- `all` 当前只包含 HID + 已编译 AirPlay，不包含 UVC。
- 默认非 AirPlay 构建下，`all` 记录 AirPlay 未编译并自动降级为 HID。
- 显式 `--source airplay` 在非 AirPlay 构建下仍返回 unsupported。
- 显式 `--source uvc` 保持旧 UVC/UAC 路径，UVC 暂不参与默认 `all` 和隐私仲裁。
- `App::Run()` 支持 supervisor 模式，同时运行 HID/AirPlay blocking loop；任一 receiver 退出时停止其余 receiver 并退出进程。

验收：

- 默认构建不传 `--source` 时日志显示 `source='all'`、启动 HID、跳过未编译 AirPlay、UVC 未启动。
- AirPlay opt-in 构建不传 `--source` 时日志显示 HID + AirPlay receiver 启动，UVC 未启动。
- `--source hid`、`--source airplay`、`--source all` 启动范围符合预期。

#### 3.0C product source arbitration

状态：已实现最小版本，仍需 HID/AirPlay 真机抢占验证。

任务：

- 新增轻量 `CastSourceCoordinator`，维护 `activeSource = none|hid|airplay` 和 `privacyMode = product|debug`。
- Product 模式采用“新源抢占旧源”：新 source 请求激活时，coordinator 调用旧 source `ForceStopForPrivacy(reason)`。
- Debug 模式不启用踢下线；HID debug 保留多 stream/open streams 调试语义。
- HID 在有效 source-state 到来前请求激活；AirPlay 通过 UxPlay embedded `cast.sessionStarted` event 请求激活。
- HID 被抢占时，在 HID run loop 内关闭 active streams、flush、mute、关窗并进入 product stop 门闩。
- AirPlay 被抢占时调用 `UxPlayRuntime::StopCurrentSession()`，不销毁、不重启 UxPlay runtime，DNSSD/发现能力保持在线。
- AirPlay 强制下线复用 UxPlay `raop_control_stop(raop)`，也就是和 `nohold` 同类的连接移除路径：`on_video_stop`、`video_reset`、`httpd_remove_known_connections`。
- 若旧 source 强制停止失败，coordinator 为隐私优先停止新旧两侧，并把 `activeSource` 置为 `none`，日志标记 arbitration failure。

验收：

- Product 下 HID 正在投屏时 AirPlay 开始：HID streams 被关闭，HID 窗口关闭，AirPlay 成为 active。
- Product 下 AirPlay 正在投屏时 HID source-state 到来：NearCast 调用 UxPlay stop-current-session hook，AirPlay 当前 session 断开但仍可发现，HID 成为 active。
- Debug 下同样顺序不踢下线，允许同时观察多个调试窗口/流。
- 所有抢占、停止、失败回退都有明确日志。

后置说明：

- NearCast hosted AirPlay video HWND 仍放在阶段 3 后置迭代，不阻塞当前 source 仲裁。
- UVC render 合并仍放在阶段 3 后置迭代；只有显式 `--source uvc` 进入旧路径。

### 3.1 交互行为

结束投屏按钮：

- 点击后停止音频和视频。
- 关闭 HID/AXTP 或 UVC/UAC 接收链路。
- 关闭窗口或回到待机状态，具体行为需要产品上定清楚。
- 如果 stop 过程中失败，日志要记录失败步骤。

音频按钮：

- 点击后在静音和取消静音之间切换。
- 静音时继续消费音频数据。
- 静音状态要立即反映到图标。
- 不应该因为静音重启 WASAPI 或媒体链路。

全屏按钮：

- 普通状态点击后进入无框最大化或全屏显示。
- 全屏状态点击后恢复之前窗口大小。
- 图标要在“进入全屏”和“恢复窗口”之间切换。
- ESC 在全屏状态下优先恢复窗口，不在全屏状态下关闭窗口。

### 3.2 视觉要求

按钮整体风格建议：

- 使用圆形或接近圆形的半透明底。
- 三个按钮尺寸一致。
- 图标线宽一致。
- 图标视觉重心一致。
- hover、pressed、disabled 状态明确。
- 静音和危险操作可以有不同强调色，但不要过度花哨。

需要覆盖的状态：

- normal。
- hover。
- pressed。
- disabled。
- muted。
- unmuted。
- fullscreen。
- windowed。
- stopping。

高 DPI 要求：

- 100%、125%、150%、200% 下都要清楚。
- 不要把小 bitmap 直接放大导致发糊。
- 如果使用 PNG，最好准备多倍率资源。
- 如果使用 SVG/path/GDI+ 绘制，需要保证坐标和线宽按 DPI 缩放。

### 3.3 布局要求

不需要右侧黑边区域放 UI。

视频画面应该根据窗口宽高比居中展示：

- 窗口比视频更宽时，左右可能有黑边。
- 窗口比视频更高时，上下可能有黑边。
- 画面保持原始比例，不拉伸变形。
- UI 控件浮在画面右侧或右上/右中区域。
- 控件位置跟随窗口大小调整。
- 控件不能超出窗口。
- 控件不能挡住 FPS overlay 的核心信息。

### 3.4 工程实现要求

UI 不应该影响视频渲染性能：

- 不在每一帧视频里重画按钮。
- 只在状态变化时重画：
  - 鼠标进入。
  - 鼠标离开。
  - 鼠标按下。
  - 鼠标释放。
  - 静音状态变化。
  - 全屏状态变化。
  - 窗口 resize。
- overlay 可以通过 `--no-overlay` 完全关闭。
- GDI 对象要 RAII 管理，避免泄漏 brush、pen、font、region。
- 命中测试只覆盖按钮区域，不要让透明 overlay 吃掉窗口拖动和视频区域事件。

### 3.5 UI 验收标准

- UxPlay 风格的基础控制视觉统一。
- 普通窗口下可点击。
- 最大化下可点击。
- 类全屏/无框下可点击。
- 100%、125%、150%、200% DPI 下不糊。
- 静音图标切换正确。
- 全屏图标切换正确。
- 结束投屏可以干净退出。
- 开启 overlay 和 `--no-overlay` 的性能差异可测。
- overlay 不导致长时间播放掉帧明显增加。

### 3.6 采用 UxPlay 稳定 UI 模型替换 NearCast overlay

当前 NearCast 的 UI 目标调整为：以 UxPlay `feature/native-window-overlay` 分支的 Windows 方案作为产品基线，替换现有 NearCast overlay，而不是继续独立设计一套按钮。这里说的替换是产品和交互层面的替换，不是引入 UxPlay 旧 Electron demo 技术栈。

明确不采用：

- 不把 Electron、Chromium、BrowserWindow、Canvas UI 引入 NearCast 主程序。
- 不使用旧 Electron demo 的 `sharedTexture` renderer 作为 NearCast 投屏窗口。
- 不把 Node.js、`ws` npm 依赖、electron-builder 打包链作为 NearCast 默认 UI 依赖。
- 不把 WebView2 作为 NearCast 默认 UI overlay，也不把 WebView2 runtime 变成默认运行依赖；AirPlay 视频由 GStreamer sink 负责，HID/UVC 视频由 NearCast D3D11 renderer 负责。
- 不把 UI 控制逻辑绑死到 AirPlay；HID、UVC 和 AirPlay 最终应共用同一套控制模型。

需要采用：

- UxPlay `feature/native-window-overlay` 的窗口生命周期模型。
- UxPlay `feature/native-window-overlay` 的 Win32 主窗口、video child HWND、overlay HWND 和 PIN popup 分层思路。
- UxPlay 当前稳定 UI 的控件排列、视觉密度、按钮状态、状态提示和 PIN 展示策略。
- UxPlay 当前 WebView2 overlay 的 HTML/CSS 视觉、按钮状态和 `postMessage` 控制语义只作为规格参考；NearCast 用原生 Win32/Direct2D/GDI 复刻，不直接复用 WebView2 壳。
- UxPlay 当前稳定 UI 的投屏状态语义：ready、waiting、casting、stopping、error。
- UxPlay 当前稳定 UI 的控制语义：mute、stop casting、fullscreen/windowed、show/hide PIN、status changed。
- UxPlay 当前稳定 UI 的后台常驻思路：投屏开始显示窗口，投屏结束隐藏或回到待机，接收服务继续可发现。

#### 3.6.1 UI 基线审计

先建立 UxPlay 稳定 UI 基线，不直接开工重画。

需要收集：

- 投屏中窗口截图。
- 未投屏待机截图。
- 控制条正常、hover、pressed、disabled 状态截图。
- 静音和非静音状态截图。
- 全屏和窗口模式截图。
- 停止投屏过程截图或状态描述。
- PIN 显示方式和触发/隐藏时机。
- 错误、断开、重连时的状态提示。
- 100%、125%、150%、200% DPI 下的视觉尺寸。
- 长时间投屏时 UI 对 CPU/GPU/present 的影响。

基线输出：

- 记录控件尺寸、间距、边距、颜色、透明度、圆角或形状。
- 记录图标来源和可复用资产。
- 记录每个按钮的命令和状态映射。
- 记录窗口 show/hide/fullscreen/always-on-top 行为。
- 记录哪些 UI 行为必须跟随 source，哪些行为是通用 receiver 行为。

#### 3.6.2 抽象 NearCast UI 状态模型

在替换具体绘制前，先把 UI 状态从 HID/UVC/AirPlay 具体实现里抽出来。目标是让 UI 只关心“投屏接收器状态”，不直接关心底层是 HID、AirPlay 还是 UVC。

建议状态结构：

```text
CastUiState
  source: hid | airplay | uvc | none
  receiverState: idle | ready | waiting | casting | stopping | error
  windowVisible: bool
  fullscreen: bool
  muted: bool
  audioAvailable: bool
  stopAvailable: bool
  pinVisible: bool
  pinCode: optional string
  clientName: optional string
  videoWidth/videoHeight
  renderFps
  lastError
```

建议命令：

- `CastUiCommand::ToggleMuted`
- `CastUiCommand::StopCasting`
- `CastUiCommand::ToggleFullscreen`
- `CastUiCommand::ShowPin`
- `CastUiCommand::HidePin`
- `CastUiCommand::ShowDebug`
- `CastUiCommand::HideWindow`

这一层完成后，HID/UVC 的 `MediaRenderHost` 和 AirPlay 的 `AirPlayReceiverHost` 都只负责更新状态和处理命令，不再各自拥有一套 UI 语义。UVC 没有 PIN/receiver advertising 的字段返回 `notApplicable`，不做空猜测。

#### 3.6.3 实现 UxPlay 风格控件

NearCast 新增一套原生控件实现，视觉和交互对齐 UxPlay 稳定 UI。第一版明确使用 Win32 child window + Direct2D/GDI/GDI+ 复刻，不使用 WebView2 overlay 壳，避免引入额外 compositor、输入转发、透明窗口和 runtime 依赖带来的性能不确定性。

建议新增模块：

- `src/ui/CastOverlayControls.*`：右侧控制条。
- `src/ui/CastStatusBadge.*`：轻量状态提示。
- `src/ui/CastPinWindow.*`：独立 PIN 小窗。
- `src/ui/CastWindowController.*`：统一 show/hide/fullscreen/restore/always-on-top 行为。

实现原则：

- 视频显示继续使用 NearCast D3D11 renderer，或 AirPlay 阶段使用 GStreamer `d3d11videosink` + `GstVideoOverlay` 绑定到 NearCast/host video HWND。
- UI 层使用 Win32 child window、Direct2D、GDI+ 或现有 GDI 路径；不引入 Electron，也不引入 WebView2 overlay HWND。
- UxPlay WebView2 overlay 只用于审计视觉和交互，不参与 NearCast 第一版 UI 实现。
- 控件区域使用精确 hit-test，透明区域不吞掉窗口拖动和视频区域事件。
- 只在 UI 状态变化、hover/pressed、resize、DPI 变化时重绘，不按视频帧重绘。
- 保留 `--no-overlay` 作为性能 A/B 开关。
- 保留 debug overlay 的入口，但默认产品模式只显示 UxPlay 风格的原生最小控制。
- 旧 `OverlayControls` 和 `media/render/win32/ui/overlay_controls.inc` 暂时并存，直到新控件先通过 HID 和 AirPlay 验收；UVC 在 Render 3H 后再接入同一控件模型。

#### 3.6.4 先替换 HID 窗口 UI

先在 HID 路径替换 UI，因为 HID 已经接入 NearCast 原生窗口和 `MediaRenderHost`，验证成本最低。UVC 不再作为 UI 替换前置条件；在后置 Render 3H 合并到 `MediaRenderHost` 前，UVC 继续只保留 self-test 和旧路径 smoke。

任务：

- 在 `MediaRenderHost` 中接入新的 `CastUiState`。
- 用新 `CastOverlayControls` 替换 HID product overlay 的 mute/stop/fullscreen 控件。
- debug 模式继续保留 open streams 等诊断按钮，但视觉风格跟随新控件。
- 确保 stop casting 仍保持当前语义：停止当前流，AXTP session 可继续保持。
- 确保静音仍然只影响输出，不阻塞音频消费。

HID UI 验收：

- 1080p25 连续运行 30 分钟，开启新 UI 无明显性能倒退。
- `--no-overlay` 和新 UI 的性能差异可量化。
- 静音、停止、全屏/恢复在窗口、最大化、DPI 缩放下均可用。
- 旧按钮可通过编译开关或临时参数回退，直到新 UI 稳定。

#### 3.6.5 再接入 AirPlay UI

AirPlay 先不要为了 UI 替换破坏播放稳定性。当前顺序是先基于已经跑通的 UxPlay/GStreamer native window 接入相同 UI 状态和命令；NearCast hosted video HWND 后移到阶段 3 后置迭代。shared texture 路径因性能问题不进入 NearCast 集成路线。

任务：

- AirPlay `CastUiState.source = airplay`。
- `ToggleMuted` 映射到 UxPlay mirror audio 或 NearCast 本地静音策略。
- `StopCasting` 映射到 UxPlay `stop` control。
- `ToggleFullscreen` 使用 NearCast 窗口控制。
- PIN required/accepted/hidden 事件驱动 `CastPinWindow`。
- AirPlay 投屏开始时显示投屏窗口；投屏结束时隐藏窗口或回到待机。

AirPlay UI 验收：

- AirPlay、HID 和 UVC 的控制条视觉一致。
- AirPlay 静音、停止投屏、全屏/恢复行为可用。
- PIN 小窗显示和隐藏时机正确。
- AirPlay 断开重连后 UI 状态不残留。
- AirPlay 原播放稳定性没有因为 UI 接入倒退。

#### 3.6.6 清理旧 UI 和文档

新 UI 覆盖 HID 和 AirPlay 后，先清理会影响最小版本的旧实现。UVC UI 清理跟随后置 Render 3H，不阻塞 AirPlay 最小版本。

清理条件：

- HID 新 UI 通过 30 分钟稳定性测试。
- AirPlay 新 UI 通过 discovery、casting、disconnect/reconnect 测试。
- `--no-overlay` 仍可用。
- debug 入口仍可用。
- 文档已说明 UxPlay Electron demo 是历史参考，不作为 NearCast UI 目标。

清理任务：

- 删除或降级旧 `src/ui/OverlayControls` 的使用范围。
- 合并 `src/ui` 和 `media/render/win32/ui` 中 HID/AirPlay 已验证路径的重复按钮绘制逻辑。
- README 更新 UI 行为说明。
- ROADMAP 中把 “UI overlay 是否共用” 从开放问题移出，改为“共用 UI 模型，按 source 适配命令”。

### 3.7 后置迭代 Hosted 3G：接入 NearCast hosted video HWND

这一迭代从原阶段 2C 后移而来。它不再阻塞 AirPlay native window 最小版本，也不阻塞 UI 控制与 UxPlay 模型替换。目标是在产品逻辑稳定后，再把 AirPlay 视频窗口纳入 NearCast 管理的 hosted HWND，减少窗口生命周期和 UI 分叉。

任务：

- 由 NearCast 创建宿主窗口或 video child HWND。
- 将 GStreamer `d3d11videosink` 通过 `GstVideoOverlay` 绑定到 NearCast 管理的 video HWND。
- UxPlay/GStreamer 继续负责协议、解密、解包、解码、clock 和 A/V sync。
- 不新增 AirPlay decoded-frame presenter。
- 不走 shared texture。
- 不把 AirPlay decoded texture 接进 `MediaCore`。
- 保留 UxPlay native window 作为稳定 fallback，直到 hosted HWND 经过真机和长稳验证。

验收：

- NearCast hosted window 路径下 AirPlay 画面稳定显示。
- resize、全屏/恢复、DPI 缩放下视频区域正确。
- 投屏结束后 GStreamer pipeline、video HWND 和相关资源能释放或回到待机。
- UxPlay native window 和 NearCast hosted video HWND 至少保留一个稳定 fallback。
- hosted HWND 不导致 AirPlay discovery、密码 toast、连接、断开重连和音频路径倒退。

### 3.8 后置迭代 Render 3H：合并 UVC 渲染到 MediaRenderHost

这一迭代从原阶段 2D 后移而来。UVC/UAC 仍然不是当前发布阻断主线；render 合并属于共享基础设施收敛，应该在 AirPlay 最小版本和 UI 控制路径稳定后进行。

任务边界：

- 保留 UVC device enumeration、Media Foundation source reader、H.264/NV12 media type selection 等输入侧逻辑。
- 将旧 `SourceReaderD3D11Player` 里的窗口、swap chain、D3D11 video processor、aspect-fit、present、resize、DPI 和渲染日志职责迁到 `MediaRenderHost` / `NearcastVideoRenderer`。
- 第一版新增一个 UVC source adapter，把 UVC 样本送入 NearCast render，而不是继续由 `App -> MainWindow -> SourceReaderD3D11Player` 独立创建渲染链路。
- 优先复用 `MediaRenderHost` 已有的 H.264 解码和 D3D11 present 路径；如果 UVC source reader 当前只能稳定输出 DXGI-backed NV12 sample，则先在 `MediaRenderHost` 增加受控的 external NV12 sample present 入口，但不要再复制一套 swap chain。
- UVC 音频继续走现有 UAC/WASAPI 路径；这一迭代先聚焦视频 render 合并。
- 保留旧 `SourceReaderD3D11Player` 作为临时 fallback 参数或编译路径，直到 UVC smoke 和 self-test 通过。

验收：

- 默认 `--source uvc` 能通过新 NearCast render 路径显示 self-test 或 UVC 设备画面。
- `--video-backend self-test`、UVC device smoke、窗口 resize、DPI 缩放、全屏/恢复都走同一套 NearCast window/render 逻辑。
- HID 和 UVC 的 aspect-fit、黑边、present stats、窗口关闭和 `--no-overlay` 行为一致。
- UVC self-test 和可选设备 smoke 能复用同一套 `CastOverlayControls`；UVC 不支持的 stop/session 能力要禁用或返回 `notApplicable`。
- 旧 `SourceReaderD3D11Player` fallback 与新路径 A/B 结果可比，日志能明确当前使用的是旧路径还是 `MediaRenderHost` 路径。
- 新路径稳定后，删除或降级旧 `SourceReaderD3D11Player` 的独立 D3D11 presenter，只保留可复用的 UVC source adapter 逻辑。

## 七、阶段 4：统一 WebSocket ControlPlane

4A 已经提前做出基础版，用于支持外部软件读取投屏状态和做少量确定性控制。后续不再等待 hosted HWND 才开始控制面，但更复杂的窗口/UI 控制和 FlowController 仍要等 HID/AirPlay 最小产品行为稳定后再推进。

### 4.1 当前缺口

当前仓库有两套不同用途的 WebSocket：

- HID 旧 `--hid-ws-port 7010`：仍是 AXTP 标准 media control bridge，用于实验室调试，不承诺作为统一产品控制面。
- UxPlay 内部 `--airplay-ws-port`：默认关闭，只作为 AirPlay 内部调试入口。
- NearCast 顶层 `ControlPlane`：固定监听 `127.0.0.1:7020`，只暴露 `cast.*`，这是后续外部软件应该使用的统一控制面。

### 4.2 迭代 4A：只读状态面与基础控制协议

状态：基础版已实现，仍需真机状态准确性和事件可靠性验证。

已实现：

- `ControlPlane` 监听 `ws://127.0.0.1:7020/`，端口占用时记录错误并让接收能力继续运行。
- 注册 `cast.getStatus`、`cast.getPinCodeConfig`、`cast.setAirPlayName`、`cast.subscribeEvents`、`cast.getFlowControlState`、`cast.requestKeyFrame`、`cast.stopSession`。
- `cast.setRenderFps` 和 `cast.setFlowPolicy` 已注册，但本阶段返回 `unsupported`。
- `cast.getPinCodeConfig({includeSensitive:true})` 可以按需返回 AirPlay 当前 4 位密码；默认状态快照必须脱敏。
- `cast.setAirPlayName({displayName, apply:"immediate"})` 走 AirPlay 受控 restart/republish，不让 App supervisor 退出。
- HID `cast.requestKeyFrame` 支持当前视频流；AirPlay 返回 `unsupported`。
- HID/AirPlay `cast.stopSession` 走各自 stop-current-session 语义。

待补：

- 把 AirPlay DNSSD/advertising 状态接入 `cast.getStatus`，支撑 2.3.1 的 mDNS 发现可靠性排障。
- `cast.statusChanged` 需要覆盖 HID source/stream、AirPlay PIN、AirPlay session、AirPlay name、active source、DNSSD advertising 变化，并做低频/去抖。
- 建立 control plane runtime smoke：identify 后调用 `cast.getStatus`、订阅事件、触发 HID/AirPlay start/stop/抢占，确认 snapshot 与实际一致。
- 补齐协议文档和 JSON 示例，明确只有 `cast.*`，不提供 `nearcast.*` 别名。

验收：

- 外部软件只调用 `cast.getStatus` 就能判断当前 source 是 none、hid 还是 airplay，并能看到 receiver/session/audio/window/backend/flow/pinCode 的结构化状态。
- AirPlay 连接、断开、PIN required/accepted/hidden、DNSSD 注册/重发布能通过 event 推送。
- 不支持的字段返回 `unsupported` 或 `notApplicable`，不是空猜测。

### 4.3 迭代 4B：确定性控制命令

只接确定语义的命令，不先做复杂流控。

任务：

- `cast.setMuted`
- `cast.setWindowState`
- `cast.setPinCodePolicy` 或等效 PIN policy/rotate 接口，名称实现前再固定
- 将当前已有的 `cast.stopSession` 语义补齐到 HID、AirPlay 和后续 UVC adapter
- 将当前已有的 `cast.setAirPlayName` 补真机回归：改名后 DNSSD 重新发布、当前 session 被受控停止、控制面不掉线

验收：

- 同一套静音、停止投屏、窗口控制能作用于 HID、UVC 和 AirPlay。
- HID/UVC 不支持 PIN 时返回结构化 unsupported。
- AirPlay PIN 状态能和 UxPlay PIN required/accepted/hidden 事件一致。

### 4.4 迭代 4C：FlowController 和手动流控

最后再接流控。这里才承接旧的 `cast.setRenderFps`、`cast.setFlowPolicy` 草案。

任务：

- 新增 `FlowPolicy`。
- 新增 `FlowSnapshot`。
- 新增 `FlowActuator`。
- `cast.setRenderFps` 作为 `cast.setFlowPolicy` 的简化入口。
- HID actuator 映射到 `MediaCore` target fps、queue limit、late drop、keyframe request。
- AirPlay actuator 第一版只映射 GStreamer queue/sink、native/hosted video HWND 和接收端生命周期中确定可控的部分。

验收：

- HID 设置目标渲染 fps 后，输入仍持续消费，队列和延迟不持续增长。
- AirPlay 设置 flow policy 时，只对当前支持的 GStreamer/native HWND 控制点生效，不支持项有结构化返回。
- 统一控制面异常时，各 source 能回到自己的稳定默认行为。

## 八、参考资料：AirPlay/UxPlay 集成细节

本节不是执行顺序。真正的执行顺序只看“唯一执行顺序”和阶段 1 到阶段 4 的主线章节。这里保留 AirPlay 集成时需要反复查的边界、依赖、验收和控制面设计。

### 目标

将隔壁 `UxPlay` 项目的 AirPlay、RAOP、FairPlay、DNSSD 和镜像接收能力迁入当前 `nearcast` 主工程：

```text
/Users/qing/Desktop/sources/gitee/UxPlay
```

迁移目标不是把 `nearcast` 改造成 UxPlay 的附属项目，而是让 `nearcast` 继续作为统一入口、统一构建、统一诊断和统一发布工程，在保留现有 UVC/UAC、HID/AXTP 路径的基础上新增 AirPlay 接收模式。

第一版目标是保持 UxPlay 原有效果：

- AirPlay 发现。
- iPhone/macOS 连接。
- 镜像画面。
- 音频播放。
- PIN/密码认证。
- GStreamer 渲染。

后续再逐步统一到 nearcast 的能力：

- 统一日志。
- 统一 CLI。
- 统一打包和 CI。
- 统一运行状态快照。
- 统一 UI overlay。
- 统一 WebSocket 控制。
- 逐步接入 NearCast native/hosted window 显示；不走 decoded-frame 级 D3D11 桥接。

### 4.1 UxPlay 基线审计

在迁移前，需要先记录 UxPlay 当前行为：

- 当前 build 方式。
- 当前 Windows 依赖。
- 当前 GStreamer pipeline。
- 当前视频 sink。
- 当前音频路径。
- 当前窗口和全屏行为。
- 当前命令行参数。
- 当前延迟表现。
- 当前掉帧表现。
- 当前 CPU/GPU 占用。
- 当前长时间运行稳定性。

建议建立基线测试表：

- 720p30。
- 1080p25。
- 1080p30。
- 1080p60，如果发射端支持。
- 30 分钟稳定性测试。
- resize 测试。
- 全屏/恢复测试。
- 静音/取消静音测试。
- 弱网络或抖动模拟测试，如果后续有条件。

### 4.2 源码导入范围

源码导入原则：

- UxPlay 源码放入 `third_party/uxplay/`。
- 保留 UxPlay 原始 copyright header。
- 保留 UxPlay/RPiPlay、playfair、llhttp、mongoose 等许可声明。
- 不导入 UxPlay 的 `main()` 作为 nearcast 入口。
- 从 UxPlay 中拆出协议、RAOP、FairPlay、DNSSD、renderer callback 和 control 逻辑。
- nearcast 新增 `src/airplay/` 适配层，把 UxPlay 的全局式入口封装成可 start/stop 的 C++ 类。

第一轮可以先导入源码和适配骨架，不要求所有 UxPlay 源码立即 MSVC 编译通过。真正接入前需要明确拆分这些边界：

- 哪些 UxPlay C 源码可以原样编译。
- 哪些 POSIX/pthread/unistd/socket 代码需要 Windows 适配。
- 哪些 renderer 代码依赖 GStreamer 官方 MSVC SDK。
- 哪些 Bonjour/OpenSSL/libplist 查找逻辑需要独立 CMake 模块。
- 哪些全局变量需要收束到 `AirPlayReceiverHost` 生命周期里。

### 4.3 MSVC 进程内集成

当前选择的方向是 MSVC 进程内集成，而不是 sidecar helper 进程。

这意味着：

- CMake 需要启用 C 和 CXX。
- UxPlay C/C++ 源码最终要能被 Visual Studio 2022 或 VS2026 x64 的 MSVC 工具链编译。
- UxPlay runtime 不能依赖 MSYS2/MinGW 才能工作。
- UxPlay 的 POSIX 线程、条件变量、socket、`clock_gettime`、`strtok_r` 等实现需要 Windows/MSVC 适配。
- GStreamer 使用官方 MSVC x86_64 SDK。
- OpenSSL 和 libplist 通过 vcpkg 或 CMake `find_package` 查找。
- Bonjour SDK 通过 `DNSSD_ROOT_DIR` 或默认 `C:\Program Files\Bonjour SDK` 查找。

依赖策略固定为：

- `GSTREAMER_1_0_ROOT_MSVC_X86_64` 或 `PKG_CONFIG_PATH` 指向 GStreamer MSVC SDK。
- `find_package(OpenSSL)` 查找 OpenSSL。
- `find_package(libplist)` 或 vcpkg 查找 libplist。
- `DNSSD_ROOT_DIR` 或默认安装路径查找 Bonjour SDK。

缺少关键依赖时，CMake 应该给出明确错误，不能在编译中后段才出现不可读的 include/link 失败。

### 4.4 nearcast 运行时集成

新增 AirPlay source mode：

```bat
nearcast.exe --source airplay
nearcast.exe --source airplay --airplay-name nearcast
nearcast.exe --source airplay --airplay-name nearcast --airplay-pin 1234
nearcast.exe --source airplay --airplay-password 1234
nearcast.exe --source airplay --airplay-no-audio
nearcast.exe --source airplay --airplay-video-sink d3d11videosink
nearcast.exe --source airplay --airplay-ws-port 7011
```

第一版默认策略：

- `--airplay-name` 默认 `nearcast`。
- `--airplay-video-sink` 默认 `d3d11videosink`。
- AirPlay runtime 在独立线程运行 RAOP、DNSSD 和 GStreamer loop。
- 日志桥接到 nearcast `Log::Write`。
- 第一版先使用 UxPlay 原 GStreamer renderer，保证功能效果与原 UxPlay 一致。
- 不替换成 decoded-frame 级 NearCast D3D11 渲染。

`AirPlayReceiverHost` 需要做到：

- `Initialize(options)` 只保存配置和检查依赖。
- `Run()` 启动/等待 AirPlay 接收 loop。
- `Shutdown()` 幂等停止。
- stop casting、窗口关闭、初始化失败、sender 断开都走同一套清理路径。
- 日志记录 AirPlay name、PIN/密码模式、音频开关、video sink、WebSocket 端口、依赖路径和最后状态。

### 阶段 4 参考：ControlPlane、诊断和流控统一

本节只是在阶段 4 开工时看的设计备忘，不在阶段 2 AirPlay 集成、阶段 3 UI 替换时执行。UxPlay 迁入 NearCast 后，不应立即改变 UxPlay 的默认行为。先保留原行为，再逐步接入 NearCast 的诊断；真正的跨 source 统一控制放在 AirPlay native/hosted window 播放和统一 UI 稳定之后推进，并且阶段 4 内部也要按只读状态面、确定性命令、FlowController/手动流控的顺序做。shared texture 路径因性能问题不纳入 NearCast 集成计划。

这里的统一不只指流控，而是 NearCast 对外提供的一套 WebSocket control plane。外部软件不应该分别理解 HID、AirPlay、UVC 的内部实现，而是通过同一套 API 查询状态、读取 PIN/认证状态、控制音频和窗口、停止当前投屏，并在支持时设置流控策略。

统一控制面在 NearCast 层定义这些对象：

- `ControlSnapshot`：当前 source、receiver state、session state、client、PIN/auth state、audio、window/UI、video、flow、lastError。
- `ControlCommand`：set/rotate PIN、set muted、stop casting、toggle fullscreen、show/hide window、set render fps、set flow policy、request key frame。
- `ControlCapability`：每个 source 当前支持、忽略或降级的控制项，以及 unsupported reason。
- `ControlEvent`：receiver ready、client connected/disconnected、PIN required/accepted/hidden、casting started/stopped、error、flow policy changed。

流控是 control plane 的一个子模型，在 NearCast 层定义三类对象：

- `FlowPolicy`：目标渲染 fps、队列上限、late threshold、drop mode、关键帧请求策略、音频连续性策略。
- `FlowSnapshot`：当前 source、输入速率、解码/渲染速率、present fps、队列深度、in-flight frame、dropped/late frame、A/V delta、last pressure reason。
- `FlowActuator`：每个 source 提供自己的执行点，HID 走 `MediaCore`，AirPlay native/hosted window 阶段优先控制 GStreamer queue/sink、video HWND 生命周期和接收端状态，UVC 只暴露能支持的最小控制。

需要逐步统一的 AirPlay 状态和指标：

- AirPlay 连接状态。
- AirPlay receiver advertising/ready 状态。
- RAOP session 状态。
- DNSSD 注册状态。
- PIN enabled、PIN required、PIN accepted、PIN visible、current PIN。
- client name/device 信息。
- video/audio packet rate。
- GStreamer pipeline state。
- appsrc queue/backpressure。
- video sink render fps。
- dropped/late frame。
- 音频连续性。
- A/V sync。
- 首帧时间。
- 断开原因。

WebSocket 私有方法固定使用 `cast.*` 命名，不提供 `nearcast.*` 别名：

- `cast.getStatus`
- `cast.getPinCodeConfig`
- `cast.setAirPlayName`
- `cast.subscribeEvents`
- `cast.getFlowControlState`
- `cast.requestKeyFrame`
- `cast.stopSession`
- `cast.setMuted`（后续 4B）
- `cast.setWindowState`（后续 4B）
- `cast.setRenderFps`（当前注册但 unsupported，后续 4C）
- `cast.setFlowPolicy`（当前注册但 unsupported，后续 4C）

返回格式建议统一：

- `ok`
- `error.code`
- `error.message`
- 当前生效状态。
- `capabilities`

AirPlay 模式的手动降帧能力不在第一版强行实现。等 UxPlay 原效果、native window / hosted window 显示和统一 UI 在 NearCast 中稳定后，再把 `cast.setFlowPolicy` 接到这些 AirPlay 控制点：

- queue element 的 `max-size-buffers`。
- queue element 的 `max-size-time`。
- queue element 的 leaky mode。
- GStreamer sink/window 路径的 backpressure 和 drop 策略。
- NearCast hosted video HWND 路径的 target fps 和 drop-late 策略。
- decoder 内部缓存。
- video sink 的 `sync`、`drop`、`max-lateness`。
- GStreamer pipeline clock。
- 协议层是否可以请求关键帧。

### 参考：UI 和渲染统一边界

第一版 AirPlay 模式可以保留 UxPlay/GStreamer 原窗口行为，优先保证投屏功能。后续不再把 NearCast 旧三按钮 overlay 作为 AirPlay 目标，而是按阶段 3.6 的路线接入 UxPlay 稳定 UI 模型的原生实现。

可能方案：

- 由 GStreamer sink 创建窗口，nearcast 只管理生命周期。
- nearcast 创建宿主窗口或 video child HWND，把 GStreamer `d3d11videosink` 通过 `GstVideoOverlay` 嵌入进去。
- 复用 UxPlay `feature/native-window-overlay` 的 overlay/PIN 小窗分层和控制语义，但在 NearCast 中用原生 Win32/Direct2D/GDI UI 实现，并由 NearCast 统一 control plane 驱动。
- 不采用 GStreamer 输出 shared texture 再交给 NearCast D3D11 swap chain present 的路径；该路径已经因为性能问题从 NearCast 集成路线中移除。

长期更理想的方向：

- UVC/HID/AirPlay 三条路径使用同一套 `CastUiState` / `CastUiCommand`、NearCast 原生窗口、UxPlay 风格控制层和 stats；HID/UVC 继续走 NearCast D3D11 present，AirPlay 在 packet 级接管前保持 GStreamer video HWND。
- AirPlay 第一阶段不为了统一 UI 而牺牲 UxPlay 已经可用的播放稳定性。

### 参考：许可、打包和发布

AirPlay 模式会引入第三方依赖，必须在文档和发布包中明确：

- nearcast 根 license 切换为 GPLv3。
- 增加 `THIRD_PARTY_NOTICES.md`。
- README 明确 UVC/HID 路径仍是 Windows 原生低开销架构。
- README 明确 AirPlay 模式引入 UxPlay、GStreamer、OpenSSL、libplist、Bonjour SDK 等依赖。
- Release zip 需要包含运行所需 GStreamer DLL、插件目录、Bonjour/OpenSSL/libplist DLL。
- CI 需要在缺少 AirPlay 依赖时能构建 UVC/HID 默认路径；启用 AirPlay 构建时依赖缺失要明确失败。

### 参考：AirPlay 验收标准

迁入完成前需要做 A/B 对比：

- 原 UxPlay。
- nearcast AirPlay 模式，使用 UxPlay GStreamer renderer。
- nearcast AirPlay 模式，接入 nearcast 日志和 status。
- nearcast AirPlay 模式，开启后续流控、UxPlay 风格原生 UI、NearCast hosted window 显示。

对比指标：

- 首帧时间。
- 平均 fps。
- 掉帧数量。
- late frame 数量。
- 端到端延迟。
- 音频连续性。
- A/V 同步。
- CPU 占用。
- GPU 占用。
- 内存增长。
- 30 分钟稳定性。

发布门槛：

- 正常 AirPlay 连接场景没有倒退。
- UxPlay 原有效果可以通过参数或配置保留。
- 新诊断能解释 AirPlay 模式为什么发生掉帧或卡顿。
- 新流控在过载情况下比旧行为更不容易积累延迟。
- 日志能解释为什么发生掉帧或卡顿。

### 参考：AirPlay 集成细节与主线映射

下面只记录细节，不重新定义阶段。主线顺序仍然是：AirPlay 先跑起来，再接 NearCast hosted window，再做原生 UI，最后做统一 ControlPlane。短期不抽掉 GStreamer，因为 GStreamer 在 UxPlay 中承担的不只是显示窗口，还包括解码、缓冲、clock、A/V sync、硬件加速适配和异常恢复。

细节 A（对应主线 AirPlay 2A）：适配 `feature/native-window-overlay` 的 MSVC opt-in 构建和运行边界。

- 以当前 submodule 分支为准重新梳理 NearCast CMake：`nearcast_uxplay_renderers` 必须包含 `native_window.cpp`，并继续排除 shared texture 作为 NearCast 路线。
- 重新定义 embedded runtime wrapper 边界。当前分支没有 `uxplay_runtime.cpp/.h`，NearCast 不能再假设旧 wrapper 存在；需要在 UxPlay fork 中补可复用 runtime API，或在 NearCast 侧新增不污染 submodule 的适配层。
- `AirPlayReceiverHost` 第一版只负责 options、日志桥、Start/Join/Destroy 生命周期，不急着抽象 UI 或统一 control plane。
- 默认构建使用 `NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO`；依赖齐全时启用 AirPlay target，依赖缺失时保留 HID/UVC-only 构建，`ON` 仅用于强制 AirPlay 必须可用的验证场景。

细节 A 验收：

- 默认构建和 HID tests 继续通过。
- 缺少 AirPlay 依赖时，CMake 明确提示缺 GStreamer、OpenSSL、libplist 或 Bonjour。
- 依赖齐全时，默认 AUTO 或 `cmake -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON` 都能生成并链接带 AirPlay 的 `nearcast.exe`。
- `nearcast.exe --source airplay --airplay-name nearcast --airplay-debug` 能进入 UxPlay runtime，而不是 `ERROR_NOT_SUPPORTED` 或链接失败。

细节 B（对应主线 AirPlay 2B）：验证 UxPlay 原生 AirPlay 发现、连接和 native window 渲染。

- 第一版使用 UxPlay 自己的 native window 行为，不接 NearCast 主窗口，不改 UI，不做 unified WebSocket。
- 验证 DNSSD/Bonjour advertising、RAOP session、4 位数字 password auth、音频开关、stop/shutdown、断开重连。
- 验证 `d3d11videosink` + `GstVideoOverlay` + UxPlay native `video_hwnd` 能稳定显示。
- UxPlay 自带 WebView2 overlay 只作为基线观察对象，用来记录视觉、状态、PIN 和按钮语义；不作为 NearCast UI 实现目标。

细节 B 验收：

- iPhone/macOS 能发现 NearCast AirPlay receiver。
- 能连接并显示 1080p 镜像，至少连续运行 10 分钟无崩溃和明显资源泄漏。
- 默认随机密码 toast 认证路径通过；`--airplay-password 1234` 和 `--airplay-pin 1234` 作为固定密码路径也能映射到 UxPlay `-pw 1234`。
- 静音、停止投屏、断开重连、进程退出都能从日志判断阶段和结果。
- AirPlay 卡顿、黑屏、断开能从日志看出发生在 discovery、RAOP、GStreamer、native HWND、video sink present 还是 control。

细节 C（对应阶段 3 后置 Hosted 3G）：接入 NearCast hosted video HWND。

- 由 NearCast 创建宿主窗口或 video child HWND，将 GStreamer `d3d11videosink` 通过 `GstVideoOverlay` 绑定到 NearCast 管理的 video HWND。
- UxPlay/GStreamer 继续负责 AirPlay 协议、解密、解包、解码和 A/V sync。
- NearCast 统一处理窗口生命周期：投屏开始显示窗口，投屏结束进入待机或隐藏窗口，退出时干净停止 runtime。
- 不新增 AirPlay decoded-frame presenter，不走 shared texture，不把 decoded texture 接进 `MediaCore`。

细节 C 验收：

- NearCast hosted window 路径下，GStreamer `d3d11videosink` 能绑定到 NearCast 管理的 video HWND。
- resize、全屏/恢复、DPI 缩放下视频区域正确，不拉伸变形，不残留黑屏。
- 断开投屏后 GStreamer pipeline、video HWND 和相关窗口资源能释放或回到待机。
- UxPlay native window 路径和 NearCast hosted video HWND 路径至少保留一个稳定 fallback。

细节 D（对应主线 MVP 3A 到 UI 3F）：统一 HID/AirPlay 产品 UI，UVC 跟随后置 Render 3H 接入。

- AirPlay native window 播放链路稳定后，先按阶段 3 的 UI 路线落地；hosted HWND 不再作为 UI 前置条件。
- 先审计 UxPlay 稳定 UI 的窗口生命周期、控制条、PIN、状态提示、DPI 和性能影响。
- 抽象 `CastUiState` / `CastUiCommand`，让 HID 和 AirPlay 先共用 UI 状态模型；UVC 在 Render 3H 后接入同一模型。
- 使用 NearCast 原生 Win32/Direct2D/GDI 复刻 UxPlay 风格控制条、状态提示和 PIN 小窗，不引入 WebView2 overlay。
- 先替换 HID product overlay，再接入 AirPlay UI；期间保留旧 UI 和 `--no-overlay` 回退。

细节 D 验收：

- AirPlay 和 HID 使用一致的 NearCast 窗口视觉和基础控制；UVC 在 Render 3H 后接入。
- 静音按钮能控制 HID 本地静音和 AirPlay mirror audio；UVC 在 Render 3H 后补齐。
- 停止按钮能停止当前投屏但不必退出整个进程。
- PIN 小窗能跟随 UxPlay PIN required/accepted/hidden 事件正确显示和隐藏。
- UI 接入后，AirPlay 原播放稳定性没有倒退。

细节 E（对应主线 ControlPlane 4A 到 4C）：统一 NearCast WebSocket 控制面和流控策略。

4A 已提前落地基础版，用于支持状态查询、事件和少量确定性控制。后续执行顺序仍然是：先硬化状态面和事件，再补确定性控制命令，最后才是 FlowController 和手动流控。

- 在 NearCast 中新增统一 `ControlPlane`，对外提供 WebSocket JSON-RPC/status/event API，对内连接 HID、AirPlay、UVC 的 source adapter。
- `cast.getStatus` 返回统一 `ControlSnapshot`，包括 source、receiver、session、client、PIN/auth、audio、window/UI、video、flow、lastError。
- `cast.getPinCodeConfig` 暴露 AirPlay PIN/密码状态；明文只在本地调用且显式 `includeSensitive=true` 时返回。
- `cast.subscribeEvents` 向外部软件推送 receiver ready、client connected/disconnected、PIN required/accepted/hidden、casting started/stopped、DNSSD advertising、error、flow policy changed。
- 在 `ControlPlane` 下新增统一 `FlowController`，对上接 `cast.setRenderFps`、`cast.setFlowPolicy` 和自动压力策略，对下接 source-specific `FlowActuator`。
- HID/AXTP actuator 映射到 `MediaCore` 的 target fps、queue limit、late drop、keyframe request 和 audio consume 策略。
- AirPlay actuator 映射到 GStreamer queue/sink、native/hosted video HWND、NearCast native overlay 状态和接收端生命周期。
- 保留 source 默认策略作为 fallback；统一控制面异常时可以回到 HID 当前策略或 UxPlay 默认策略。

细节 E 验收：

- 外部软件只通过 NearCast WebSocket API 就能获取当前投屏状态、client、PIN/auth、音频、窗口/UI、视频和 flow 状态。
- AirPlay PIN required/accepted/hidden 能通过 status 和 event 两条路径对外可见。
- 同一套 `cast.setMuted`、`cast.stopSession`、`cast.setWindowState` 能作用于 HID、UVC 和 AirPlay，unsupported/notApplicable 字段有结构化返回。
- 同一套 `cast.setFlowPolicy` 能作用于 HID、UVC 和 AirPlay，unsupported/notApplicable 字段有结构化返回。
- AirPlay 过载时优先通过 GStreamer queue/sink 的 leaky/drop/max-lateness 策略降压。

细节 F（远期实验，对应主线阶段 6）：研究 encoded packet 级接管。

- 只有在 AirPlay、hosted window、统一 UI 和统一 ControlPlane 都稳定后，才考虑让 UxPlay 输出 H.264/H.265/AAC/ALAC packet 给 NearCast。
- 目标边界是 UxPlay core 只负责 AirPlay 协议、鉴权、解密、解包和 session；NearCast 负责 stream 管理、decode、buffer、clock、A/V sync、render、audio output。
- 需要新增明确接口，例如 `onVideoPacket`、`onAudioPacket`、`onStreamFormatChanged`、`onSessionStateChanged`。
- 这一步会把 GStreamer 的播放器职责逐步迁移到 NearCast，风险包括解码兼容性、音视频同步、jitter buffer、硬件加速选择和异常恢复。

细节 F 验收：

- encoded packet 路径能在实验参数下打开，不影响默认 native/hosted window 路径。
- H.264 镜像视频能进入 NearCast 自己的 decoder/render 链路。
- 音频格式、clock 映射和 A/V sync 有可观测指标。

## 九、通用诊断和性能工作

### 8.1 日志策略

日志要有用，但不能拖慢渲染。

原则：

- 默认不对每一行日志做 `FlushFileBuffers`。
- 崩溃、退出、关键 checkpoint 时 flush。
- 每 5 秒定期 flush 一次。
- 视频线程、音频线程不要同步刷盘。
- 高频 stats 可以先聚合，再由低优先级线程写出。

当前方向：

- NearCast 继续保留自己的 `Log` 抽象、checkpoint 语义和 product/debug 分层，不把业务代码直接迁到第三方日志库。
- 如果后续要引日志库，优先只把它当作 `Log` 的后端实现，而不是改变 NearCast 现有日志模型、flush 策略和 crash 诊断边界。
- 强渲染路径优先保证可控性：日志级别、是否格式化、是否入队、是否 flush、是否允许丢弃低优先级日志，都由 NearCast 自己决定。

需要覆盖的 checkpoint：

- 进程启动。
- 命令行参数解析完成。
- 日志文件创建完成。
- HID 枚举完成。
- HID 打开成功。
- AXTP session 建立。
- video stream 打开。
- audio stream 打开。
- 解码器创建。
- D3D device 创建。
- swap chain 创建。
- 首帧输入。
- 首帧解码。
- 首帧 present。
- stop 开始。
- stop 完成。
- 崩溃 handler 触发。

日志系统演进 roadmap：

P0（先控噪声和热路径风险）：

- 完成 HID product 日志治理：默认 product 模式不持续输出 `video STREAM`，只保留异常相关 stream 日志；`--debug` 继续保留 stream trace。
- 完成 HID runtime stats 降频与条件触发：product 模式只在异常增量或 5 分钟摘要时输出，`--debug` 保持 1 秒一条。
- 完成 idle read-timeout 聚合：只输出 `started` / 低频 `summary` / `recovered`，不再在空闲期持续刷屏。
- 在现有 `Log` 上补正式日志级别：至少区分 `error` / `warn` / `info` / `debug` / `trace`，并让 `--debug` 直接提升日志详细度。
- 给日志队列增加容量上限和 dropped counter，避免异常刷日志时内存无限增长；优先丢弃低优先级 debug/trace，不丢 crash/checkpoint/error。
- 给热路径日志点补“先判断 level 再格式化”的能力，避免关闭的 debug/trace 仍然在 render/HID/audio 线程做字符串拼接。

P1（把日志从“能用”做成“长期可维护”）：

- 增加 category/source 维度，例如 `app`、`hid`、`airplay`、`control`、`media`、`audio`、`render`，后续过滤不再只靠字符串前缀。
- 增加日志文件轮转和保留策略，避免 `--log` 长跑时单文件无限增长；同时保持 crash/checkpoint 语义不变。
- 把普通异步日志、checkpoint、崩溃/terminate 日志的 sink/flush 策略显式分层，避免后续演进时所有日志都走最重路径。
- 增加轻量结构化字段约定，优先让新日志带 `source`、`session`、`client`、`state`、`reason` 之类 key-value 信息，便于后续 ControlPlane 和发布诊断复用。
- 形成一份“必须打的状态事件日志”基线：启动/退出、source 抢占、APP_READY、stream open/close、renderer start/stop、AirPlay advertise/connect/disconnect、ControlPlane listen/connect/stop、drop/resync/seq gap/keyframe fail。

P2（诊断产品化和后端可替换）：

- 新增更细的 CLI 日志开关，例如 `--log-level`、`--log-category`、`--trace-stream`、`--trace-render`，避免长期滥用 `--debug`。
- 让 ControlPlane 暴露日志运行状态，例如当前日志文件路径、日志级别、category filter、最近 dropped log lines 计数，方便远端调试。
- 把适合机器读取的 drop/resync/seq gap/read-timeout/keyframe request 指标从纯字符串日志中逐步抽成 snapshot/metrics，日志继续保留事件语义。
- 只有在现有 `Log` 的 rotation/sink/filter 成本开始明显高于收益时，才考虑把底层文件 sink 替换为第三方后端；优先候选是 `spdlog`，但仍保持 NearCast 自己的 `Log` API 和 checkpoint 语义。
- 把日志、dump、版本、关键 runtime option、最后 checkpoint 关联进统一发布诊断闭环，降低 field issue 回收成本。

### 8.2 性能目标

短期目标：

- 1080p25 稳定播放 30 分钟。
- 无持续 queue 增长。
- render fps 和目标 fps 基本一致。
- `--no-overlay` 下性能接近历史最稳定版本。
- 默认日志不造成明显掉帧。

中期目标：

- 1080p30 稳定。
- 常见 resize/fullscreen 不明显卡顿。
- CPU 占用稳定。
- GPU present 稳定。
- 长时间运行内存稳定。

长期目标：

- 1080p60 或更高码率场景下尽量接近商业投屏接收端体验。
- 自动根据压力调整 drop 策略。
- 更清晰地区分 transport 卡顿、decode 卡顿和 render 卡顿。

### 8.3 测试矩阵

每个重要版本建议优先套在 HID streaming 主路径和 HID/AirPlay 交替抢占场景上测试。AirPlay 在 `AUTO` 依赖齐全时进入同一个 `build\Release\nearcast.exe`，旧 `build-airplay` 只作为兼容测试目录；UVC/UAC 只保留 self-test 和可选设备 smoke。

- overlay 开。
- `--no-overlay`。
- 正常 fps。
- 10fps 手动 cap。
- 静音。
- 音频禁用。
- 普通窗口。
- 无框窗口。
- 最大化。
- 全屏/恢复。
- resize。
- stop/restart。
- HID 断开/重连，如果硬件支持。

## 十、CI 和发布

当前仓库已经有 Windows build/release 的基础，后续需要保持：

- 每次 push 能构建 Windows x64 Release。
- tag 发布能生成 zip。
- zip 中包含 exe、pdb、README、ROADMAP、config、必要脚本。
- 版本号和 tag 对应清楚。
- 重要版本保留性能对比记录。

建议后续增加轻量测试：

- 命令行参数解析测试。
- WebSocket JSON-RPC 解析测试。
- `MediaCore` 流控状态更新测试。
- `--no-overlay` 启动路径测试。
- 日志路径和 flush 策略测试。

## 十一、优先级 backlog

### P0：最优先

- AirPlay mDNS/DNSSD 发现可靠性：持续 callback pump、advertising 状态面、自愈重发布、网络/Bonjour 变化监听、clean-machine Bonjour/mDNSResponder 验证。
- HID/AirPlay 交替投屏隐私仲裁回归：AirPlay PIN required 不抢占 HID，`cast.sessionStarted` 后抢占；HID 抢占 AirPlay 时只 stop current session，不重启 runtime。
- HID/AXTP product 长稳回归：1080p25 30 分钟、stop casting、ESC/window close、sender disconnect、NA20 热插拔、NT10 断流后窗口关闭并后台等待。
- AirPlay 真机长稳回归：发现、连接、4 位数字 password、默认静音、stop/reconnect、10 分钟镜像播放、两台 iOS/macOS 交替投屏。
- ControlPlane 4A 硬化：`cast.getStatus` 快照准确、`cast.statusChanged` 事件低频可靠、PIN/session/active source/DNSSD 状态可观测。
- Release smoke：同一个 release ZIP 在干净 Windows 上验证 HID、AirPlay dependency runtime、Bonjour/mDNSResponder 状态和日志可诊断性。
- 日志 P0：完成 HID product 日志治理 1/2/3/4，默认 product 模式压低 `video STREAM`、runtime stats 和 idle read-timeout 噪声，同时保留异常和 checkpoint 证据。
- 日志 P0：在现有 `Log` 上增加正式日志级别、`--debug` 绑定详细度、队列容量上限和 dropped counter，先解决长期运行时的热路径与内存风险。

### P1：重要

- AirPlay 原生 UI/PIN 小窗：接入 NearCast 原生 UI 状态模型，覆盖 mute、stop、fullscreen/windowed、PIN required/accepted/hidden。
- `CastUiState` / `CastUiCommand` 抽象：从 HID product overlay 推广到 AirPlay native window，UVC 在 Render 3H 后接入。
- ControlPlane 4B：补 `cast.setMuted`、`cast.setWindowState`、PIN policy/rotate 等确定性命令，保持 unsupported/notApplicable 结构化返回。
- AirPlay dependency packaging 和 CI/release 文档继续收敛：依赖包校验、runtime 路径、诊断脚本、第三方许可。
- Hosted 3G：UI 和 AirPlay native window 稳定后，把 GStreamer `d3d11videosink` 绑定到 NearCast 管理的 hosted video HWND，保留 native window fallback。
- Render 3H：Hosted HWND 验证后，把 `SourceReaderD3D11Player` 的独立 D3D11 presenter 合并到 `MediaRenderHost`，旧路径只保留显式 fallback。
- 日志 P1：增加 category/source、日志轮转保留、sink/flush 语义分层、轻量结构化字段和“必须打”的状态事件日志基线。

### P2：后续增强

- UVC/UAC 产品功能优先级仍只做 self-test 和可选设备 smoke，除非后续重新出现实际使用场景；render 合并属于共享基础设施工作，不再作为 UVC 功能扩展处理。
- 增加更丰富的画面诊断视图或 debug overlay。
- 在 `ControlPlane` 下抽象 `FlowPolicy`、`FlowSnapshot`、`FlowActuator`，让 HID、UVC、AirPlay 通过 source adapter 接入统一流控。
- 阶段 4C 让 `cast.setRenderFps` 和 `cast.setFlowPolicy` 从 unsupported 进入可用状态，并让返回结果说明每个 source 支持、忽略或降级的控制项。
- 增加关键帧请求防抖和计数。
- 增加长时间运行的 handle/thread/memory 观察方法。
- 阶段 1 到 5 稳定后，再研究 encoded packet 级接管，让 AirPlay 进入 NearCast 自己的 decode/render 链路。
- 补齐 UVC/HID/AirPlay 共用的 `cast.*` 控制协议文档。
- 在统一 `ControlPlane` / `FlowController` 稳定后，研究更自动化的压力自适应流控。
- 日志 P2：新增 `--log-level` / `--log-category` / `--trace-stream` 之类更细的日志开关，把 dropped log lines、日志路径和日志级别接入 ControlPlane，并视维护成本再评估 `Log` 后端是否需要切到 `spdlog`。

## 十二、开放问题

这些问题后续需要边做边定。UI 方向已在阶段 3.6 收敛为：HID、UVC 和 AirPlay 共用 UI 状态模型，按 source 适配命令，产品视觉跟随 UxPlay 稳定 UI，技术实现保持 NearCast 原生路径。

- `cast.setMuted`、`cast.setWindowState`、PIN policy/rotate 的最终方法名和 payload 需要在 4B 实现前固定。
- `fps=0` 应该表示不限制，还是非法参数？
- 手动 fps cap 时，应该在解码前丢帧还是解码后丢帧？
- 关键帧请求在不同发射端协议下应该如何实现？
- AirPlay mDNS 自愈是只重新发布 service，还是在特定错误下允许受控重启 UxPlay runtime？
- Render 3H 首版应该优先复用 H.264 access-unit 进入 `MediaRenderHost`，还是先增加 external NV12 sample present 入口承接现有 SourceReader 输出？
- AirPlay native/hosted window 阶段的 `FlowActuator` 首版应该优先控制 GStreamer queue leaky 策略、sink/window 生命周期，还是只暴露状态观测和 stop/mute/fullscreen 等确定能力？
- UxPlay 的全局状态要拆到什么粒度，才能安全封装进 `AirPlayReceiverHost`？

## 十三、建议的近期执行顺序

建议接下来按这个顺序做：

1. 复现并记录 AirPlay 搜不到服务的场景：同一台机器、同一网络、同一 release，保存完整 `nearcast-*.log`、诊断脚本输出、Bonjour/mDNSResponder service 状态。
2. 实现 2.3.1 AirPlay mDNS/DNSSD 发现可靠性：持续 callback pump、advertising 状态快照、错误/冲突/重发布日志、network/Bonjour 变化 debounce。
3. 把 DNSSD advertising 状态接入 `cast.getStatus` 和 `cast.statusChanged`，让外部软件能判断 AirPlay 是否真的在发布。
4. 做 clean-machine AirPlay discovery 验证：区分 ZIP 内 `dnssd.dll`、Bonjour/mDNSResponder service 安装、网络防火墙/私有网络这些问题。
5. 回归 HID/AirPlay product 隐私仲裁：AirPlay 密码弹窗阶段不踢 HID，sessionStarted 后踢 HID；HID 再来时 stop AirPlay current session。
6. 回归 HID product/NA20/NT10：启动 receiving 自动续拉、NA20 拔插、NT10 断流、stop 后等待下一次 source event。
7. 硬化 ControlPlane 4A：状态字段、事件节流、订阅客户端、错误返回、协议文档和 JSON 示例。
8. 完成日志 P0：HID product 日志治理、日志级别、`--debug` 绑定详细度、队列上限和 dropped counter，确保长期运行日志量和热路径风险先降下来。
9. 实现 AirPlay 原生 UI/PIN 小窗 3E，让 HID 和 AirPlay 的产品控制视觉与基础命令一致。
10. 实现 ControlPlane 4B 的确定性命令：静音、窗口状态、PIN policy/rotate，保持 source capability 返回结构化。
11. UI 和控制稳定后，再做 Hosted 3G：NearCast hosted AirPlay video HWND。
12. Hosted HWND 稳定后，再做 Render 3H：UVC 渲染合并到 `MediaRenderHost`。
13. 再推进日志 P1：category/source、轮转保留、sink 分层和结构化字段，为长期发布和远端调试打底。
14. 最后推进 ControlPlane 4C FlowController、自动压力策略和远期 encoded packet 级接管。
