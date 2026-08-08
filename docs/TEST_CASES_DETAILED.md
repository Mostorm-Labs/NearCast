# NearCast 详细测试用例

本文基于当前 [ROADMAP.MD](D:/GitRepos/castreciever-demo/docs/ROADMAP.MD) 的最新排期整理，目标是把“当前必须测什么”和“后续阶段接入后再打开什么用例”说清楚。它不是历史设计说明，而是可执行的测试清单。

## 1. 适用范围

当前版本把测试范围分成四层：

| 层级 | 对应 roadmap | 当前状态 | 用途 |
| --- | --- | --- | --- |
| P0 当前发布主线 | 3、4A、2.3.1、9.1、10 | 立即执行 | 每次重要合并和发布前必测 |
| 阶段 3 UI/仲裁 | 3.0、3.5、3.6 | 代码落地后启用 | 验证产品行为统一和 source 抢占 |
| 阶段 4B/4C 控制面 | 4.3、4.4 | 能力落地后启用 | 验证确定性控制和流控 |
| 后置渲染/UVC | 3.7、3.8 | 相关能力落地后启用 | 验证 hosted HWND 和 UVC render 合并 |

结论先写在前面：

- 当前发布阻断主线仍是 `HID + AirPlay + ControlPlane 4A + 日志 P0`。
- `UVC/UAC` 仍以 smoke 为主，不默认阻断发布。
- 阶段 3、4B、4C、3G、3H 的用例要先和功能落地绑定，避免“功能没做完，测试先变红”。

## 2. 通用测试规则

### 2.1 统一环境记录

每次测试至少记录：

- git commit 和 submodule commit
- 构建配置：默认构建 / AirPlay AUTO / AirPlay ON
- Windows 版本、CPU、GPU、显示器分辨率、缩放比例
- HID 设备信息：VID、PID、usage page、固件版本
- AirPlay 设备信息：iPhone/macOS 型号、系统版本、同网段信息
- 是否启用 `--log`、`--debug`、`--control-lan`

### 2.2 统一证据要求

每个失败 case 至少保留：

- 启动命令
- `nearcast-*.log`
- `scripts\Run-nearcast-Diagnostics.ps1` 输出
- 如有崩溃，保留 `.dmp`
- Windows 事件查看器中的应用错误
- 任务管理器或性能监视器中的 CPU / GPU / 内存 / handle / thread 变化

### 2.3 判定状态

统一使用四种结果：

- `PASS`：完全符合预期
- `FAIL`：功能错误、回归或发布阻断
- `BLOCKED`：外部条件缺失，例如设备不可用、Bonjour 未安装
- `SKIP`：当前阶段还未启用该能力，或本轮明确不在范围

### 2.4 建议启动方式

优先用诊断脚本启动：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Run-nearcast-Diagnostics.ps1 -ExePath .\build\Release\nearcast.exe
```

如需直接运行：

```powershell
.\build\Release\nearcast.exe --log
```

## 3. 当前 P0 详细用例

### TC-BLD-001 默认 Release 构建不受 AirPlay 依赖影响

- 阶段：当前 P0
- 优先级：阻断发布
- 前置条件：Windows x64 构建环境可用
- 步骤：
  1. 执行 `git submodule update --init --recursive`
  2. 执行 `cmake -S . -B build -A x64`
  3. 执行 `cmake --build build --config Release --parallel`
  4. 执行 `ctest --test-dir build -C Release --output-on-failure`
- 期望结果：
  - `nearcast.exe` 成功生成
  - 默认构建不要求 GStreamer、OpenSSL、libplist、Bonjour
  - 现有测试通过
  - `--source airplay` 在未编译 AirPlay 时给出明确 unsupported/未启用提示，而不是崩溃

### TC-BLD-002 AirPlay ON 缺依赖时错误清晰

- 阶段：当前 P0
- 优先级：高
- 前置条件：本机故意缺失一项 AirPlay 依赖，或在干净机验证
- 步骤：
  1. 执行 `cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON`
  2. 观察 configure 输出
- 期望结果：
  - CMake 明确指出缺的是 GStreamer、OpenSSL、libplist 或 Bonjour 中的哪一项
  - 不出现后段难以理解的编译或链接失败

### TC-BLD-003 AirPlay ON 构建成功并可进入 runtime

- 阶段：当前 P0
- 优先级：阻断 AirPlay 发布
- 前置条件：AirPlay 依赖齐全
- 步骤：
  1. 执行 AirPlay ON 构建
  2. 启动 `.\build\Release\nearcast.exe --source airplay --airplay-name nearcast --airplay-debug --log`
- 期望结果：
  - `nearcast_uxplay_*` 相关 target 成功链接
  - nearcast 进入 embedded UxPlay runtime
  - 日志能看到依赖加载、DNSSD、RAOP、native window / sink 初始化

### TC-SRC-001 `--source` 选择与 supervisor 行为

- 阶段：当前 P0
- 优先级：高
- 前置条件：准备默认构建和 AirPlay 构建各一套
- 步骤：
  1. 分别执行不带 `--source`、`--source all`、`--source hid`、`--source airplay`、`--source uvc`
  2. 记录启动日志中的 source 解析结果和启动 receiver 列表
- 期望结果：
  - 不带 `--source` 等价于 `all`
  - 默认构建下 `all` 只启动 HID，明确跳过未编译的 AirPlay，不自动进入 UVC
  - AirPlay 构建下 `all` 启动 HID + AirPlay
  - `--source uvc` 只进入旧 UVC 路径

### TC-PKG-001 发布包内容和 opt-in 文档

- 阶段：当前 P0
- 优先级：高
- 前置条件：已有 ZIP/MSI 产物
- 步骤：
  1. 打开发布 ZIP 根目录
  2. 检查 `OPT_IN_OPTIONS.md`
  3. 检查 AirPlay runtime 依赖和 Bonjour 相关目录
- 期望结果：
  - 主包包含 `OPT_IN_OPTIONS.md`
  - 包中不带无关的全量 `docs/` 噪声
  - AirPlay 包含所需 runtime 或明确说明依赖安装方式

### TC-HID-001 HID 设备枚举、握手和基础播放

- 阶段：当前 P0
- 优先级：阻断发布
- 前置条件：目标 HID 发射端已连接
- 步骤：
  1. 执行 `.\build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 list-hid`
  2. 执行 `.\build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 handshake`
  3. 执行 `.\build\Release\nearcast.exe --source hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 --log`
- 期望结果：
  - nearcast 能枚举并选中目标设备
  - 状态机走到 `transport-open`、`session-open`、`video-open`、`audio-open`、`rendering`
  - 画面和声音都可用

### TC-HID-002 HID 静音和禁音频行为

- 阶段：当前 P0
- 优先级：高
- 前置条件：HID 基础播放正常
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --hid-debug --hid-muted --log`
  2. 执行 `.\build\Release\nearcast.exe --hid-debug --hid-no-audio --log`
- 期望结果：
  - `--hid-muted` 时无声音，但音频数据仍被消费，视频不受影响
  - `--hid-no-audio` 时不打开音频流，视频仍正常

### TC-HID-003 Overlay 开关不影响 HID 播放

- 阶段：当前 P0
- 优先级：高
- 前置条件：HID 基础播放正常
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --hid-debug --log`
  2. 执行 `.\build\Release\nearcast.exe --hid-debug --no-overlay --log`
  3. 对比窗口显示、操作延迟和掉帧体感
- 期望结果：
  - 两种模式都能稳定显示
  - `--no-overlay` 可用于排除 UI 对 present 的影响
  - overlay 不应造成明显掉帧增长

### TC-HID-004 Stop、ESC、窗口关闭路径一致

- 阶段：当前 P0
- 优先级：阻断发布
- 前置条件：HID 基础播放正常
- 步骤：
  1. 在一次会话中点击 stop
  2. 在另一次会话中按 ESC
  3. 在另一次会话中直接关闭窗口
  4. 在另一次会话中让 sender 主动断开
- 期望结果：
  - 每条路径都能干净收流
  - 日志能看到 stream close、MediaCore stop、transport close
  - 不出现卡死、double free、进程残留

### TC-HID-005 HID 30 分钟稳定性

- 阶段：当前 P0
- 优先级：阻断发布
- 前置条件：1080p25 发射端可持续推流
- 步骤：
  1. 启动 `.\build\Release\nearcast.exe --source hid --log`
  2. 连续运行 30 分钟
  3. 期间执行 10 次静音/取消静音
  4. 期间执行 10 次最大化/恢复
  5. 期间拖动窗口、改比例
- 期望结果：
  - 30 分钟无崩溃
  - 内存、handle、线程数不持续增长
  - video queue depth 不无限增长
  - A/V delta 不持续发散

### TC-HID-006 HID 自动关键帧恢复

- 阶段：当前 P0
- 优先级：中高
- 前置条件：可制造 drop burst 或已有压测场景
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --hid-debug --hid-auto-keyframe-on-drop --log`
  2. 观察连续 drop burst 后关键帧请求行为
  3. 如支持，再对比关闭自动关键帧请求的版本
- 期望结果：
  - 开启时最多每约 1000ms 请求一次关键帧
  - 关闭时只记录 drop，不自动请求关键帧
  - 不因关键帧恢复逻辑造成死循环刷日志

### TC-AIR-001 AirPlay 发现与 Bonjour 依赖

- 阶段：当前 P0
- 优先级：阻断 AirPlay 发布
- 前置条件：AirPlay 依赖齐全，iPhone/macOS 与接收端同网段
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --source airplay --airplay-name nearcast --log`
  2. 在 iPhone 控制中心和 macOS 屏幕镜像列表中查找 `nearcast`
  3. 查看日志中的 DNSSD、RAOP、service 注册信息
- 期望结果：
  - iPhone/macOS 能看到接收器
  - 日志能看到 DNSSD 初始化、RAOP port、AirPlay service 注册
  - 看不到设备时，日志足以区分 Bonjour 未启动、网络不可见或发布失败

### TC-AIR-002 AirPlay 默认随机 PIN / toast 路径

- 阶段：当前 P0
- 优先级：高
- 前置条件：AirPlay 发现正常
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --source airplay --airplay-name nearcast --log`
  2. 从 iPhone/macOS 发起连接
  3. 观察是否出现 4 位随机密码展示
  4. 输入密码完成连接
- 期望结果：
  - 能展示随机 PIN 或等效密码提示
  - 认证通过后正常出画面和音频
  - 日志能记录 PIN required / accepted / hidden 相关状态变化

### TC-AIR-003 `--airplay-password` 与 `--airplay-pin` 固定密码路径

- 阶段：当前 P0
- 优先级：高
- 前置条件：AirPlay 发现正常
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --source airplay --airplay-password 1234 --log`
  2. 验证固定密码可连接
  3. 执行 `.\build\Release\nearcast.exe --source airplay --airplay-pin 1234 --log`
  4. 验证兼容别名也可连接
- 期望结果：
  - `--airplay-password 1234` 可正常认证
  - `--airplay-pin 1234` 能正确映射到 UxPlay 固定密码模式
  - 固定密码模式下不应错误弹出随机密码提示

### TC-AIR-004 `--airplay-no-audio` 行为

- 阶段：当前 P0
- 优先级：中高
- 前置条件：AirPlay 基础连接正常
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --source airplay --airplay-no-audio --log`
  2. 连接 iPhone/macOS 投屏
- 期望结果：
  - 视频正常
  - 音频不播放
  - 日志能明确标记当前音频策略

### TC-AIR-005 AirPlay 断开、重连和 30 分钟稳定性

- 阶段：当前 P0
- 优先级：阻断 AirPlay 发布
- 前置条件：AirPlay 基础连接正常
- 异常断开补充步骤：在镜像过程中直接切换发射端 Wi-Fi、关闭 Wi-Fi，或让发射端离开当前网络，不发送正常 AirPlay TEARDOWN。
- 异常断开预期：UxPlay feedback watchdog 判定客户端离线后，旧 native video window/renderer 被销毁，最后一帧不再持续留在接收端；AirPlay source 回到 idle/ready 并允许下一次 AirPlay 或 HID 会话接管。当前保留 UxPlay 默认约 15 秒离线判定窗口，避免瞬时网络抖动造成误断。
- 步骤：
  1. 运行 30 分钟 1080p25 或 1080p30 镜像
  2. 期间切换横竖屏
  3. 期间断开再连接 5 次
  4. 期间切换视频 App、桌面镜像、照片、浏览器滚动等内容
- 期望结果：
  - 30 分钟无崩溃
  - reconnect 后仍可恢复
  - 端口、线程、进程资源不异常残留
  - 首帧时间、卡顿体感、音频连续性可接受

### TC-AIR-006 AirPlay mDNS / DNSSD 可靠性

- 阶段：当前 P0
- 优先级：高
- 前置条件：Bonjour 正常安装，ControlPlane 4A 可用
- 步骤：
  1. 启动 AirPlay receiver 并保持运行 30 分钟
  2. 连续刷新 iPhone/macOS 的可发现列表
  3. 期间做断网/切网/睡眠恢复/Bonjour service restart
  4. 查询 `cast.getStatus` 中的 advertising 状态
- 期望结果：
  - 服务不应无故从发现列表消失
  - 如消失，日志和状态面能明确定位到 DNSSD、Bonjour 或网络变化
  - 具备 debounce 的重发布行为，不应反复重启整个 runtime

### TC-CTL-001 ControlPlane 本地监听与 `cast.getStatus`

- 阶段：当前 P0
- 优先级：阻断外部软件集成
- 前置条件：nearcast 启动成功
- 步骤：
  1. 启动 `.\build\Release\nearcast.exe --log`
  2. 连接 `ws://127.0.0.1:7020/`
  3. 调用 `cast.getStatus`
- 期望结果：
  - ControlPlane 正常监听
  - `cast.getStatus` 返回结构化 source、session、audio、window、backend、flow、pinCode 等状态
  - 未支持字段返回 `unsupported` 或 `notApplicable`，不是空猜

### TC-CTL-002 `cast.subscribeEvents` 事件准确性

- 阶段：当前 P0
- 优先级：高
- 前置条件：可进行 HID start/stop 和 AirPlay PIN / connect / disconnect
- 步骤：
  1. 建立 ControlPlane 连接并订阅事件
  2. 触发 HID 开始、结束
  3. 触发 AirPlay PIN required、accepted、hidden
  4. 触发 AirPlay connect、disconnect
- 期望结果：
  - 事件与真实状态一致
  - 事件频率不过量，不出现明显抖动
  - 能覆盖 active source、AirPlay session、PIN、advertising 等关键状态

### TC-CTL-003 `cast.stopSession`、`cast.getPinCodeConfig`、`cast.setAirPlayName`

- 阶段：当前 P0
- 优先级：高
- 前置条件：HID 或 AirPlay 会话已建立
- 步骤：
  1. 对 HID 会话调用 `cast.stopSession`
  2. 对 AirPlay 会话调用 `cast.stopSession`
  3. 调用 `cast.getPinCodeConfig({includeSensitive:true})`
  4. 调用 `cast.setAirPlayName`
- 期望结果：
  - `cast.stopSession` 能走各自 source 的 stop-current-session 语义
  - `includeSensitive:true` 时才返回敏感 PIN
  - 改名后 AirPlay 进入受控 republish，不导致 supervisor 退出

### TC-CTL-004 `--control-lan` 调试地址

- 阶段：当前 P0
- 优先级：中高
- 前置条件：机器存在可用 LAN 地址
- 步骤：
  1. 启动 `.\build\Release\nearcast.exe --control-lan --log`
  2. 观察日志中的 LAN debug URL
  3. 从同网段另一台机器尝试连接
- 期望结果：
  - 日志打印真实可用的 LAN URL
  - 不打印无意义的 `0.0.0.0` 作为客户端连接地址
  - 过滤 APIPA 等无效地址

### TC-LOG-001 Product 模式日志控噪

- 阶段：当前 P0
- 优先级：高
- 前置条件：HID 能稳定推流，已开启 `--log`
- 步骤：
  1. 启动 `.\build\Release\nearcast.exe --log`
  2. 进行 2 分钟 HID 投屏
  3. 结束投屏后保持空闲 1 分钟
  4. 检查日志内容和体量
- 期望结果：
  - product 模式不持续输出普通 `video STREAM` / `audio STREAM`
  - `HID runtime stats` 不再按 60 秒研发式刷屏，而是低频摘要或异常触发
  - idle read-timeout 不再连续刷屏
  - 启动、设备、APP_READY、open/close stream、异常、checkpoint 仍保留

### TC-LOG-002 Debug 模式保留详细追踪

- 阶段：当前 P0
- 优先级：高
- 前置条件：HID 能稳定推流
- 步骤：
  1. 启动 `.\build\Release\nearcast.exe --log --debug`
  2. 进行 1 到 2 分钟 HID 投屏
  3. 检查日志
- 期望结果：
  - `video STREAM` 和 1 秒 stats 仍可见
  - 便于研发复现时使用
  - 不改变实际播放行为

### TC-LOG-003 Idle read-timeout 聚合

- 阶段：当前 P0
- 优先级：中高
- 前置条件：可制造 HID 空闲或等待下一次 report 的场景
- 步骤：
  1. 让 HID 进入空闲等待
  2. 观察日志 5 分钟以内的 read-timeout 行为
  3. 恢复正常 report
- 期望结果：
  - 第一次连续 timeout 打一条 `started`
  - 连续期间最多低频输出 `summary`
  - 恢复后输出一次 `recovered`
  - 不再每 10 秒持续刷屏

## 4. 阶段 3 激活用例

以下用例在阶段 3.0 / 3.5 / 3.6 功能真正合入后，转为必测。

### TC-UI-001 HID product lifecycle 与 lazy window

- 阶段：3.0A
- 优先级：阶段阻断
- 步骤：
  1. product 模式启动 nearcast，但不发流
  2. 发起 HID 推流
  3. 点击 stop
  4. 再触发下一次真实 source-state
- 期望结果：
  - 无流时不显示 render window
  - 有流时显示产品态窗口和工具条
  - stop 后关窗且不因旧 chunk 自动重开
  - 只有下一次真实 source-state 才重新拉起

### TC-UI-002 UxPlay 风格工具条与窗口交互

- 阶段：3.5 / 3.6
- 优先级：高
- 步骤：
  1. 在 100%、150%、200% DPI 下分别测试窗口
  2. 验证 stop、mute、fullscreen/restore 图标与 hover/pressed 状态
  3. 测试普通窗口、最大化、类全屏
- 期望结果：
  - 工具条视觉统一
  - 图标状态和实际行为一致
  - 不需要右侧黑边预留
  - overlay 不遮挡核心内容，不抢错鼠标事件

### TC-ARB-001 Product 模式 HID 被 AirPlay 抢占

- 阶段：3.0C
- 优先级：阶段阻断
- 步骤：
  1. 先让 HID 正在投屏
  2. 再从 iPhone/macOS 发起 AirPlay
- 期望结果：
  - HID 被干净 stop
  - HID 窗口关闭
  - AirPlay 成为 active source
  - 抢占过程有明确日志

### TC-ARB-002 Product 模式 AirPlay 被 HID 抢占

- 阶段：3.0C
- 优先级：阶段阻断
- 步骤：
  1. 先让 AirPlay 正在投屏
  2. 再触发 HID 有效 source-state
- 期望结果：
  - NearCast 调用 AirPlay stop-current-session
  - 当前 AirPlay session 断开，但 receiver 仍可被发现
  - HID 成为 active source

### TC-ARB-003 Debug 模式不做隐私踢线

- 阶段：3.0C
- 优先级：高
- 步骤：
  1. 以 debug 模式运行
  2. 先启动一个 source
  3. 再启动另一 source
- 期望结果：
  - debug 模式不执行 product 隐私抢占
  - 允许同时观察多个调试窗口或流

## 5. 阶段 4B / 4C 激活用例

### TC-CTL-101 确定性控制命令

- 阶段：4B
- 优先级：阶段阻断
- 步骤：
  1. 调用 `cast.setMuted`
  2. 调用 `cast.setWindowState`
  3. 调用 PIN policy/rotate 等最终确定的方法
  4. 分别对 HID、AirPlay、UVC 执行
- 期望结果：
  - 同一套命令模型可作用于不同 source
  - 不支持的 source 返回结构化 unsupported
  - AirPlay PIN 状态和真实 UI/会话状态一致

### TC-FLOW-101 `cast.setRenderFps`

- 阶段：4C
- 优先级：高
- 步骤：
  1. 在 HID 会话中设置不同 target fps
  2. 观察输入持续消费、队列深度、延迟和呈现帧率
- 期望结果：
  - 目标渲染 fps 生效
  - 输入仍持续消费
  - 队列与延迟不持续增长

### TC-FLOW-102 `cast.setFlowPolicy`

- 阶段：4C
- 优先级：高
- 步骤：
  1. 对 HID 调用 `cast.setFlowPolicy`
  2. 对 AirPlay 调用 `cast.setFlowPolicy`
  3. 对 UVC 调用 `cast.setFlowPolicy`
- 期望结果：
  - HID 能映射到 `MediaCore` 控制点
  - AirPlay 仅对首版支持的 queue/sink/window 控制点生效
  - 不支持项有结构化返回，不默默忽略

## 6. 后置渲染 / UVC 用例

### TC-UVC-001 Self-test 彩条和窗口基本行为

- 阶段：当前可测
- 优先级：P2 smoke
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --video-backend self-test --log`
  2. 再执行 `.\build\Release\nearcast.exe --video-backend self-test --no-overlay --log`
- 期望结果：
  - 彩条正常显示
  - overlay 开和关都正常
  - 窗口拖动、最大化、恢复、ESC 正常

### TC-UVC-002 显式 UVC 设备 smoke

- 阶段：当前可测
- 优先级：P2 smoke
- 前置条件：UVC 设备可用
- 步骤：
  1. 执行 `.\build\Release\nearcast.exe --source uvc --uvc-match "Wireless transceiver NA20 " --video-fps 25 --log`
- 期望结果：
  - 日志能枚举 UVC 设备
  - 能显示画面，或明确记录格式/驱动失败原因
  - 不应影响 HID / AirPlay 主路径

### TC-RND-001 Hosted HWND 与 `MediaRenderHost` 合并回归

- 阶段：3.7 / 3.8
- 优先级：阶段阻断
- 步骤：
  1. 在 AirPlay hosted video HWND 路径上验证显示
  2. 在 UVC 新 render path 上验证显示
  3. 检查日志是否明确标记当前 render path
- 期望结果：
  - AirPlay hosted HWND 稳定
  - UVC 优先走 `MediaRenderHost`
  - 旧独立 presenter 仅作为显式 fallback

## 7. 结果回传模板

建议每条失败都按下面格式记录：

```text
case:
result: PASS | FAIL | BLOCKED | SKIP
source: hid | airplay | uvc | control | log | build
command:
commit:
submodules:
windows:
device:
expected:
actual:
log:
dump:
repro_rate:
notes:
```

## 8. 当前执行建议

如果是今天就要拿来跑，建议先只把下面这些标成发布阻断：

- `TC-BLD-001`
- `TC-BLD-003`
- `TC-SRC-001`
- `TC-HID-001` 到 `TC-HID-006`
- `TC-AIR-001` 到 `TC-AIR-006`
- `TC-CTL-001` 到 `TC-CTL-004`
- `TC-LOG-001` 到 `TC-LOG-003`
- `TC-UVC-001`

其余阶段性用例跟着 roadmap 对应功能落地后再打开，这样测试面会完整，但不会比研发节奏跑得更前面。
