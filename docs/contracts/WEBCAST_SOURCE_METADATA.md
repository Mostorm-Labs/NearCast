# WebCast 发送端与采集来源声明

版本：2026-11-13，NearHub Cast 产品协议 v1。此消息属于 WebCast 产品层，
不新增 AXTP 数字方法，不改变 `input-sample-v1`、CONTROL 或 STREAM 字节格式。

## 发送消息

在已配对 WebRTC peer 的 ordered/reliable `control` DataChannel 上发送文本：

```json
{
  "action": "nearcast-source",
  "data": {
    "version": 1,
    "roomId": "current-room",
    "senderUserId": "current-sender",
    "receiverUserId": "current-receiver",
    "revision": "1",
    "source": {
      "platform": "windows",
      "clientKind": "desktop",
      "product": "nearhub-cast",
      "displaySurface": "monitor"
    }
  }
}
```

| 字段 | 可用值／含义 |
| --- | --- |
| `platform` | `windows`, `macos`, `linux`, `android`, `ios`, `unknown` |
| `clientKind` | `desktop` 桌面软件，`mobile` 移动原生客户端，`web` 网页，`unknown` 未声明 |
| `product` | 软件标识，1–64 个小写字母、数字、`.`、`-`；本项目桌面软件为 `nearhub-cast`，内置网页为 `webcast` |
| `displaySurface` | `monitor` 整屏，`window` 窗口，`browser` 标签页，`unknown` 未分享或无法确认 |
| `revision` | 十进制 uint64 字符串，首条从 `1` 开始；来源值改变时递增，不回绕 |

消息初版 `data` 固定六个字段，`source` 固定四个字段。未知枚举或无效身份／版本／revision
会被丢弃，不创建会话，不改变现有输入格式。扩展结构时需明确版本兼容策略。

平台：桌面 TX 使用原生 `nearcast_platform_info`，不把 WebView UA 当成操作系统事实；
网页按浏览器暴露的平台信息尽力识别。软件类型不通过窗口标题或 User-Agent 猜测。
`displaySurface` 使用当前视频轨道的 `getSettings().displaySurface`，不根据视频尺寸猜测。

## 生命周期与隔离

- 控制通道打开时发送当前状态；即使尚未分享、未打开“允许反控”或没有原生输入能力也发送。
- 新采集成功后、停止分享或采集结束时更新；取消选源保留原有来源。
- 来源消息在相应的分享状态／输入能力更新之前发送。停止分享用 `displaySurface:unknown` 撤销来源。
- 通道重建后重发当前状态和当前 revision；RX 按媒体 peer 的身份与 generation 去重，
  不因更换 DataChannel 重置 revision。新媒体 peer 从未知来源开始。
- RX 校验 room、sender、receiver 必须匹配该已准入通道；不能声明其他投屏者的来源。
- 相同或更小 revision 不得覆盖已接受状态。信息变化立即停止旧输入采样／发送，
  仍使用旧 stream 上下文确认释放，不将旧触点移交给新来源。

来源属于**对端自声明的分类信息**，已配对通道证明其来自该 peer，不证明其是官方软件。
`desktop` 或 `product` 字符串不能替代软件身份认证，也不授予原生输入权限。

## 反控产品规则

| 投屏来源 | 来源类别是否允许反控 |
| --- | --- |
| NearHub Cast Windows／macOS 桌面客户端＋`monitor` | 允许进入能力／授权／开流检查 |
| NearHub Cast Android 原生客户端＋`monitor` | 预留支持，允许进入能力／授权／开流检查 |
| 网页 WebCast，包括电脑网页分享整屏 | 不允许；音视频投屏继续 |
| 桌面客户端分享窗口或标签页 | 不允许；音视频投屏继续 |
| 旧客户端无声明、未知平台或未知采集来源 | 不允许；音视频投屏继续 |
| NA20＋NT10 桌面采集 | 走 HID 的设备身份、来源绑定和实际开流检查 |
| AirPlay 等其他方式 | 不允许 |

WebCast 资格要求 `product=nearhub-cast`、`displaySurface=monitor`，并满足
`clientKind=desktop + platform=windows|macos` 或 `clientKind=mobile + platform=android`。
Android 应声明 `{"platform":"android","clientKind":"mobile","product":"nearhub-cast","displaySurface":"monitor"}`；
整屏内容包括系统状态栏／导航区域时，输入终点需使用相同采集区域进行映射，旋转或区域改变时退役旧绑定。
这里是 RX 协议与资格支持，不代表已经实现 Android 应用的系统输入注入／权限。
Android 后续应使用相同的 typed-input 能力、授权、开流与清理契约；浏览器 UA 是 Android 不会获得反控资格。
然后仍需：RX 总开关与逐路开关、
TX 授权、有效 `nearcast-input-source` 能力与屏幕物理绑定、APP_READY、成功开流、
旧输入清理完成。已有 input-source 如带 `displaySurface`，必须和来源声明一致。

仅关闭 TX 输入权限不会撤销软件／屏幕类型，RX 仍可按已有 8 秒授权流程请求允许反控。
暂停／停止分享会停止输入；重新分享必须建立新的有效物理来源后才能恢复。

NA20＋NT10 的产品定义是**始终采集完整桌面显示器**，主屏、复制屏和扩展屏均属于
`monitor`，不会因为扩展屏而变成窗口或标签页。RX 按 NA20 的设备身份和准确媒体
路线判断桌面来源类别，不要求固件额外证明它不是窗口。
USB `0581:2582` 不能证明 NT10 已实现原生输入，也不能确定上游操作系统或具体哪块显示器。
NT10／电脑输入终点必须将归一化坐标映射到实际采集的显示器，不能默认映射主屏；
更换扩展屏或显示布局时先释放旧输入，再建立当前来源绑定。
没有新增或虚构固件来源上报字段。本消息不能直接作为 HID 固件已实现的 AXTP 消息使用。
NA20／NT10 当前首次真机开流返回 NOT_SUPPORTED(3)，尚无实机反控验收通过结论。
详见 [固件对接文档](NA20_NT10_TOUCHBACK_INTEGRATION.md)。

## 接收端呈现与查询

反控卡片显示 `Windows · 桌面客户端 · 整个屏幕` 等来源信息；未知来源明确显示未知。
私有控制方法 `cast.getInputMode` 返回附加的 `source` 与 `supported`，控制台与 RX
使用同一分类规则。正式 AXTP `cast.getTouchbackState` 的 schema 不增加这些产品字段。

外部网页／其他发送端需自行实现本声明。升级 RX 不会自动给旧网页补充客户端事实。

HID 的私有呈现来源使用 `clientKind:hardware, product:na20-nt10, displaySurface:monitor`；
显示器角色标为 `displayRole:unknown`。NA20＋NT10 每路投屏在首个有效视频帧进入呈现后，
优先通过当前 AXTP 会话调用 `device.getChildInfo`，请求参数为 `{"target":"tail"}`。
当次投屏保存固件上报的 `firmwareVersion`、`model` 和 `usbHostOs`，并通过私有
`cast.getInputMode` 的 `source.nt10` 提供这三项。RX 根据上报的 OS 设置 `source.platform`。
开启反控时，RX 使用当次投屏已知的平台。平台缺失时，等待进行中的 Tail 查询，或在同一路投屏上补查一次，
最多等待 500 毫秒。固件仍未返回可识别的 OS 时，平台保持为 `unknown`，RX 拒绝开启输入流。两个固件版本都无法识别时，提示使用旧设备的用户检查升级。

RX 使用已知的 NA20 固件版本。缺少版本时，在首个 Tail 查询结束后通过当前 AXTP 会话用 `device.getInfo` 查询一次，并在私有 `source.na20.firmwareVersion` 中提供成功读取的版本。每项查询以 500 毫秒为限。
尝试开启反控时，NA20 版本小于或等于 `V1.0.0.0.R.261112`，或 NT10 版本小于或等于 `V1.0.0.0.R.261106`，界面点明需升级的是 NA20、Tail 或两者，并提示通过 NearHub 的 USB 口升级。

Tail 上报的 `macos` 也可能来自 iPhone 或 iPad。因此，反控生效后的提示以「Apple 设备」称呼发送端，并提供反控帮助。帮助页说明 iOS 和 iPadOS 暂不支持 Tail 投屏反控。macOS 13 及以上版本的用户可以先在「用途」中确认内建显示器已镜像 Tail，再按需在「适配」中选择 Tail，或在发送端的 Mac 上使用 NearHub Cast App 投屏。
Tail 上报 `ios` 或 `ipados` 时，RX 提示「当前投屏无法使用反控」，并拒绝开启输入流。
其他非 Windows 平台若已成功开启反控，RX 提示部分操作可能受限。

反控总开关开启时，已判定不可用的来源以灰色样式显示反控按钮。点击该按钮显示对应原因。
