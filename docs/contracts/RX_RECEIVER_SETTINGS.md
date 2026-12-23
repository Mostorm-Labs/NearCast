# NearCast RX 设备配置

Unified RX 是接收端偏好的保存方。配置文件位于
`%PROGRAMDATA%\NearCast\Settings\receiver-settings.json`，由同一台 Windows
设备上的账户共用。MSI 安装器创建并授权此目录，正常升级和卸载保留目录及配置。
应用二进制继续位于安装目录。AirPlay 临时密码、配对码、密钥、投屏会话、单路授权和
触点状态均有各自的生命周期，配置文件只记录下表中已保存的偏好。

| 配置项 | 无保存值的默认值 | 兼容启动参数 | WS 修改及生效 |
| --- | --- | --- | --- |
| 接收 - 容量 | 1 路 | `--capacity 1/2/4/9/16` | `cast.setPresentationSettings` 的 `capacity`，重启后生效 |
| 接收 - 协议 | HID + AirPlay | `--protocols "hid,airplay,webcast"`，`none` 表示全部关闭 | `cast.setPresentationSettings` 的 `enabledProtocols`，重启后生效 |
| AirPlay - 名称 | 每次启动生成 `nearcast-xxxx` | `--airplay-name "会议室"` | `cast.setReceiverSettings` 的 `airplayName`。AirPlay 已启动时请求重新发布名称。空字符串恢复自动名称 |
| AirPlay - 随机密码开关 | 关闭 | `--airplay-password` | `cast.setReceiverSettings` 的 `airplayRandomPassword`，重启后生效 |
| 控制面 - WS 端口 | 7020 | `--control-port <1–65535>` | `cast.setReceiverSettings` 的 `controlPort`，只接受整数，重启后生效 |
| 控制面 - 局域网监听 | 关闭，只监听 `127.0.0.1` | `--control-lan` 或 `--control-bind <地址>` | `cast.setReceiverSettings` 的 `controlListenOnLan`，接收布尔值，开启后下次启动监听 `0.0.0.0` |
| 反控 - 总开关 | 关闭 | 读取 RX 保存的总开关 | 接收端设置页或回环控制面的 `cast.setTouchbackMaster`，即时应用并保存 |
| 反控 - 自动反控 | 开启 | 读取 RX 保存的偏好 | 总开关开启时，网格和演示模式的左上角布局菜单、反控设置页都可修改，也可用 `cast.setPresentationSettings` 的布尔字段 `presentationAutoTouchback`。生效时锁定演示模式，自动进入，手动换主 |
| 呈现 - 布局、音频与画布 | 见启动合同与能力回报 | 仍接受已有呈现参数，本次运行覆盖 | `cast.setPresentationSettings`，按能力中声明的即时或重启生效 |
| 画布 - 基准与上限 | 基准和上限均为 1920×1080 | 读取 RX 的画布偏好 | `cast.setPresentationSettings` 写入 `baseWidth`、`baseHeight`、`maxWidth` 或 `maxHeight` |
| 窗口 - 顶部元素出现方式 | 点击画面后显示，空闲 4 秒后隐藏 | 读取 RX 的窗口偏好 | `topBarTrigger` - `canvas-click` 点击画面任意位置、`top-click` 点击画面顶部、`always` 常显、`none` 不显示，即时生效。两种点击模式都在空闲 4 秒后隐藏 |
| 窗口 - 布局选择按钮 | 显示 | 读取 RX 的窗口偏好 | `topBarShowLayout` - 布尔值，即时生效 |
| 窗口 - 调试设置按钮 | 不显示 | 读取 RX 的窗口偏好 | `topBarShowDebug` - 布尔值，即时生效 |
| 窗口 - 最小化按钮 | 不显示 | 读取 RX 的窗口偏好 | `topBarShowMinimize` - 布尔值，即时生效。仅开启最小化时靠右 |
| 窗口 - 最大化按钮 | 不显示 | 读取 RX 的窗口偏好 | `topBarShowMaximize` - 布尔值，即时生效 |
| 窗口 - 顶栏 Cast Code | 不显示 | 读取 RX 的窗口偏好 | `topBarShowCastCode` - 布尔值，即时生效 |
| 窗口 - 顶栏底板 | 不显示 | 读取 RX 的窗口偏好 | `topBarShowBackground` - 布尔值，即时生效。其他已开启的元素可以直接浮在画面上 |
| 窗口 - 启动模式 | 全屏 | 读取 RX 的窗口偏好 | `startupWindowMode` - `fullscreen` 全屏、`windowed` 窗口，下次启动生效 |

对每个字段依次使用本次显式参数、已保存值、内置默认值。上表前四项的有效启动
参数在 RX 启动后作为一次写入保存，其他字段保持原值。未传参数时读取已保存偏好。
新安装的 `Run-NearCast.bat -r` 为 HID + AirPlay、一路、未启用密码。
推荐第一次使用 `Run-NearCast.bat -r --airplay-password` 启动受随机密码保护的
AirPlay。后续只传 `-r` 即可复用已保存的密码开关。旧 Launcher 若显式提供参数，
该参数继续生效并保存。旧 `--settings-file` 参数仅报告已退役。Legacy profile
继续按其原有启动方式运行。Unified 的 `profileHint` 反映所选实现，不能通过配置切换。
显式 WS 启动参数仅覆盖本次运行。持续使用的 WS 端口和监听范围由控制面保存。

`--launch-check` 只读配置并预览解析结果。实际启动时，可从 Launcher 的结果文件
查看生效值和 `settingsStorageState`。若本次参数已用于启动但未能落盘，通过
`settingsPersistError` 和启动提示报告。

接收端按启动模式准备窗口，收到投屏或共享请求时按既有规则显示。F11
可切换当前全屏状态，Esc 可退出全屏。反控期间顶栏收起，避免遮挡远程输入。
`--internal-debug` 为本次启动开启调试按钮。当前运行仍按顶部元素出现方式显示。
桌面上方的独立弹窗显示 `Cast Code` 或 `AirPlay Code`，按原有的配对与认证流程显示。

## 切换主画面时，哪一路会出声？

默认是**手动选声、独占输出、跟随主画面声音开启**。以前，跟随功能会替没有操作过音量按钮的新主画面开声。现在手动模式下，每路第一次上屏都保持关闭，点该路的音量按钮才会开启。顶栏里的“自动切换主画面”只管画面。

| 要调什么 | WS 调试器 | 本次启动参数 |
| --- | --- | --- |
| 新投屏是否自动开声 | Layout & audio → Audio selection（`audioControlMode`） | `--audio-control manual` 或 `automatic` |
| 同时允许几路声音 | Layout & audio → Audio output（`audioMixMode`） | `--audio-mix exclusive` 或 `mix` |
| 声音是否跟随主画面 | Meeting → Follow main audio（`presentationAudioFollow`） | `--presentation-audio-follow true` 或 `false` |

也可以在接收端开启调试设置按钮后，进入演示模式，在设置的“布局”页切换跟随。以上三个字段都支持通过 `cast.setPresentationSettings` 单独保存。

- **独占并跟随**时，只有主画面有机会出声。侧栏隐藏不可用的音量按钮。A 开声后退到侧栏会暂时静音，再切回 A 可以继续出声。如果亲手关掉 A，再切多少次也保持关闭，直到重新点开。自动模式下，未操作过的来源默认开启。
- **混音并跟随**时，主画面和侧栏都能单独开关。切主只调整已开启且就绪的声音比例，不会开启新的一路。
- **关闭跟随**时，切主不改变选声。自动独占优先选最新上屏的一路，手动独占由用户选择，混音允许多路一起播放。

开关只记在本次投屏中，断开重连或重新上屏按当前模式初始化。按钮显示是否已选中，虚线表示已开启但尚未实际输出，例如音轨仍在准备或总静音生效。排查时可对照 `cast.getStatus` 的 `audioPolicy.enabledSessions`、`effectiveAudioSessions` 和 `appliedGains`。

## WS

`cast.getControlCapabilities` 宣告可用方法。一般读取
`cast.getStatus` 的 `presentationSettings` 了解呈现和接收配置。该快照包含
`configured`、`applied`、`activeStartup`、`persistedValues` 及
`pendingRestart`。用已有的 `cast.setPresentationSettings` 提交一项 patch，
并用 `cast.getControlOperation` 查看最终保存与应用结果。需要跨进程保存时传
`persist:true`。临时改动传 `persist:false`。RX 界面的偏好修改请求保存。

在 Debugger 的 **Receiver settings → Window** 中，勾选 **Save each change** 后，
用 **Apply & save** 即时应用并保存顶栏和按钮设置。Debugger 记住该勾选状态。
**Window on startup** 单独用 **Save for next launch** 保存，下次 RX 启动时读取。
重新连接后由 RX 回报保存值，Debugger 只在按下保存按钮时发送写入请求。

Windows 桌面控制台的 Receiver settings 可预览并确认重启同机 RX。控制台从本机
WS 监听端口识别进程及安装目录，用同一版本的启动脚本重启，再连接已确认的新端口。
在 **Receiver settings → Next startup → Control endpoint** 保存两项 WS 设置。
界面分别显示正在监听的值和下次启动的配置，待应用标记会在重启后更新。
已启用局域网监听时，从同机调试器连接回环地址并选 **Restart with local control**，
以一次性回环监听启动。之后可以修改已保存的配置。重启会结束现有投屏。

手动构造请求时，以 `cast.getStatus` 的 `presentationSettings.settingsRevision`
填入 `expectedSettingsRevision`。同一客户端实例内，每次新修改使用新的
`commandId`。同一次操作的原样重试沿用原 ID 和参数，响应丢失时可用
`cast.getControlOperation` 查原操作。改过 `patch`、`persist` 或期望版本后再
使用旧 ID，会收到 `INVALID_ARGUMENT` / `COMMAND_ID_CONFLICT`。新 ID 携带过期
配置版本时，操作会以 `SETTINGS_REVISION_CONFLICT` 拒绝。重新读配置后再提交。

新方法使用同一个 AXTP WS 连接与 `op=7` 请求格式。它们由 NearCast
提供，独立于 AXTP 公共注册表。按以下顺序操作。

1. 调用 `cast.getReceiverSettings`，参数为 `{}`。回报包括 `runtimeInstanceId`、
   `storeRevision`、`storageState`、`supportsPersistence`、备份状态以及
   AirPlay 与 WS 监听的 `configured`、`applied`，以及 AirPlay 的 `publishState`。
   支持 WS 启动偏好的 RX 在 `restartOnlyFields` 中声明 `controlPort`
   和 `controlListenOnLan`。`pendingRestart` 列出与当前运行值不同的字段。
   文件中实际保存的
   字段位于 `persistedOverrides`。名称为空的配置表示自动生成，此时
   `applied.airplayName` 仍包含本次名字。
   磁盘的 `storeRevision` 用于 `expectedStoreRevision`，体现持久化配置的版本。
   `expectedSettingsRevision` 使用呈现配置快照的版本，覆盖运行中的临时修改。
2. 调用 `cast.setReceiverSettings` 并提供上一步的实例 ID 和十进制版本字符串。
   一次提交一个字段。AirPlay 名称限制为 63 个 UTF-8 字节，支持 Unicode。
   两个 WS 字段都要求 `persist:true`。下例保存端口 17020，当前监听继续运行到重启。

```json
{
  "runtimeInstanceId": "<getReceiverSettings 返回的实例 ID>",
  "expectedStoreRevision": "<getReceiverSettings 返回的 storeRevision>",
  "persist": true,
  "patch": { "controlPort": 17020 }
}
```

结果中的 `persistenceStatus` 为 `stored`、`unchanged` 或 `notRequested`。
`applicationStatus` 单独报告是否已应用、正在重新发布、需要重启或申请失败。
保存成功但名称重新发布申请失败时，文件仍包含目标名称。可重试或重启。
旧 `cast.setAirPlayName` 保持即时临时改名接口。固定密码和当前随机码仍遵循
AirPlay 原有协议。

## 备份和恢复

同一时刻仅有一个进程持有写入租约。写入先验证字段和版本，在同目录创建临时文件，
再替换主文件。每次更新时保留上一份有效主文件为 `.bak`。主文件缺失或损坏时可
读取有效备份，`recoveredFromBackup=true` 表示本次从备份加载。较新版本的
文件会保留原状，写入被拒绝。首次没有任何有效文件时读取内置默认值。
RX 读取已有的 v1–v5 配置。写入 WS 端口或局域网监听偏好使用 v4，
保存 `touchbackMasterEnabled` 使用 v5，保存 `presentationAutoTouchback` 使用 v6。
仅在偏好实际写入文件时升级版本。较旧的 RX 会保护高版本文件，
并使用其可读配置和默认值。

调用 `cast.restoreReceiverSettings`，提交 `runtimeInstanceId`、
`expectedStoreRevision` 和 `source`（`defaults` 或 `backup`）。
恢复只更新下一次启动要读取的文件，返回 `applicationStatus: "pendingRestart"`。
现有投屏和密码挑战继续按当前进程的状态处理。遇到版本冲突时重新读取快照，再发起
修改。远程 LAN 监听仍可使用原有的临时操作，持久化写入、AirPlay 偏好修改和恢复
使用仅监听回环的本地控制面。这样 LAN 调试不会授予未认证客户端修改持久配置的权限。

RX 的宽度取值为 1–1920 像素，高度为 1–1080 像素。基准尺寸须在对应轴的
配置上限以内。限制作用于合成画布，尺寸更大的投屏源仍可缩放呈现。
读取旧配置和备份时，超出新上限的合法旧值会收敛到新上限，其他偏好照常加载。
下一次显式保存会写入归限后的尺寸。
