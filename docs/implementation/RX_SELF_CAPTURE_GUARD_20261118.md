# RX 同机整屏投屏的防回采调试

后续用户确认：启用防回采后，浅色/白色画面上的按钮依然难以辨认，深色画面
较正常。原生测试也复现了材质对比度不足；防回采没有解决这个主要故障。
当前修正和验收见[三键对比度记录](RX_SOURCE_CONTROL_CONTRAST_20261118.md)，
本机 UI 验收启动保持防回采关闭，以便正常截图。

## 现象与证据边界

1.0.12.165 的用户截图中，每路右下角按钮底板接近纯白，白色图标难以辨认。
用户确认：按钮显示后持续发白，发送端与 RX 在同机，采集整个显示器。
控制面的只读源元数据也显示 `displaySurface=monitor`。

同机整屏采集可能把 RX 的画面与透明 UI 再次送回 RX，形成反馈。单独的
原生窗口、D3D11 原始帧和 H.264 解码夹具都没有复现持续纯白；它们覆盖深浅
背景、隐藏重显、窄窗口、最大化还原、绑定更换和首次点击。不能据此宣称用户
截图异常不存在，也不能据此任意调整 Figma 的底色与透明度。

新的真实 Windows Graphics Capture 对照只读取自建夹具内的一个像素：

- 背景视频的红色通道为 64，正常白色 10% 按钮叠加后首次采集为 83。
- 将这个采集像素作为下一次合成源，连续回采 80 次，观测值升至 244/245，
  重现透明白色底板被反馈逐渐冲白的机制。
- 排除 RX 后，同一位置采到后面的合成背景值 12，继续回采仍为 12。

这个夹具证明反馈机制和采集排除效果；它没有重放用户的完整 WebCast 会话。
新版本在用户当前投屏链路上的最终观感仍需重新连接后确认。

## 开关与运行行为

增加进程级工程开关 `NEARCAST_SELF_CAPTURE_GUARD=1`，默认关闭。必须在启动
RX 前设置；运行中切换环境变量不会改变已创建窗口。普通模式继续允许录制
RX UI。仅精确值 `1` 启用，其他值不启用，也不写入用户配置。

```powershell
$env:NEARCAST_SELF_CAPTURE_GUARD='1'
# 然后使用原有参数启动 nearcast.exe，保留 WebCast。
```

启用后，Unified RX 主窗口、独立的 WebView 控制窗、所有原生后景窗口及圆角
分带、AirPlay 密码条、WebCast 码条、指纹提示和触摸反馈光环均设置
`WDA_EXCLUDEFROMCAPTURE`。普通子窗口随其顶层窗口处理，不向子窗口设置此属性。
窗口在本机仍显示、接收输入；受支持的系统屏幕采集会省略这些窗口，因此普通
截图和录屏也可能看不到 RX。需要录制 RX UI 时，去掉此环境变量并重启。

这是同机调试选项。支持条件来自
[Microsoft SetWindowDisplayAffinity 文档](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowdisplayaffinity)：
排除值从 Windows 10 2004 起受支持，需要 DWM；更早系统按空白窗口处理。
本选项不承诺覆盖所有采集方式，也不作为内容安全或 DRM 保证。

## 原生实现约束

`src/ui/SelfCaptureGuard.h` 集中读取开关并初始化新窗口的采集排除属性。
调用必须发生在首次显示和逐像素绘制之前。

本机原生实验发现两个必须处理的条件：

1. 只排除 owner，独立的 `WS_POPUP` 逐像素窗口仍会被采集；实验中红色测试
   像素仍为 200。因此必须逐个初始化浮层，不能只保护主窗口。
2. 对直接创建为 `WS_EX_LAYERED` 的逐像素窗口设置属性返回错误 8；在首次
   绘制前暂时移除该样式、设置排除、恢复样式后正常绘制，属性读回为 `0x11`，
   真实采集返回后面的背景值 12。仅把调用移到绘制后也不成立。

因此初始化函数仅对尚未绘制的 layered 窗口临时调整样式；之后沿用原有
`UpdateLayeredWindow` 或整体透明度初始化路径。不能在已绘制的窗口上重复
切换 layered 样式，否则会丢失位图。实现不在帧刷新中切换样式，不加入生产
视频回读、额外解码或 CPU 图像复制。

请求保护但主窗口/控制窗初始化失败时，保留明确启动错误；独立浮层初始化
失败则销毁该新窗口，不把未保护的浮层显示到采集画面。此行为只在显式开启
调试开关时生效。

本改动属于 NearCast 产品呈现层；没有 AXTP 协议、Axent/Runtime 指针、反控
编码、媒体重试或音频策略修改。

## 回归方法

| 测试 | 检查内容 |
| --- | --- |
| `PresentationSourceMaterialTest` | 静态 GDI 原生背景上的三键透明度 |
| `PresentationSourceD3DMaterialTest` | 产品 D3D11 sink、深浅背景及七种窗口/绑定状态 |
| `PresentationSourceH264MaterialTest` | 独立 H.264 源经产品解码器和 D3D11 sink 的相同检查 |
| `PresentationSelfCaptureDefaultTest` | 默认可采集 RX；真实回采能重现变白；浮层正常显示 |
| `PresentationSelfCaptureGuardTest` | 真实采集返回合成背景；浮层可见且逐个读回排除属性 |
| `PresentationSelfCaptureInputTest` | 开启防护仍可采集 Touch/Mouse、取消输入并显示受保护的反馈光环 |

采集探针只将受检查点的一像素拷贝到 CPU，不映射、保存显示器整帧或其他
应用内容。测试为自建窗口使用独立 WebView profile。C++/WinRT 探针独立使用
C++20；生产组件和已有 UI 测试继续使用原有语言标准。

保留失败过程证据：`self-capture-red4-tests.log` 中保护开关开启后仍采到视频值
64，默认模式通过；`self-capture-owned-layer-probe-tests.log` 记录上述独立
浮层实验。两者均位于忽略目录 `build-inputs`，不作为产品资源打包。

## 本地验证记录

- 三项防回采/输入检查一次全部通过（10.20 秒）；保护与默认模式各读回 24 个
  顶层窗口，属性正确，三类桌面提示仍可见，光环与原生输入检查通过。日志：
  `build-inputs/self-capture-affinity-init-tests.log`。
- 十二项相关 UI 回归首次运行十一项通过（81.64 秒），包括实际 D3D11 和
  H.264 的七种窗口/绑定状态。`PresentationNativeBackdropTest` 的最大化
  检查失败：移除 HTML 和后景后左侧仍为黑色。独立复验也在同一阶段失败。
  记录为 `self-capture-final-tests.log`、`self-capture-backdrop-recheck-tests.log`。
- 为上述 GDI 夹具补充持续绘制：在测量最大化的合成后景期间继续刷新其源图案，
  避免一次性 `GetDC` 绘制被延后的窗口重绘覆盖。生产渲染没有修改，模糊与
  均匀性断言没有放宽。独立连续运行两次通过，第三次在初始模糊检查失败，
  读数范围为 9..108，重新设置 accent 也没有恢复。这个既有原生模糊暂态仍
  未根治，不能用后续某次通过掩盖。记录：
  `build-inputs/self-capture-backdrop-source-refresh-tests.log`。
- AXTP 依赖边界、`git diff --check` 和当前六个子模块的干净状态检查通过。

## 独立检出与本机预览

- 实现提交：`fd7148e9eadd93ef9e1931c03f71491da7a01825`。
- 独立递归检出精确更新到实现提交及六个未变化的子模块，恢复锁定协议后，
  重新配置并编译 `PresentationControlsTest`、`PresentationControlsWebViewTest`、
  `PresentationCaptureGuardTest` 三个 Windows 目标。编译完成，构建后的七个
  仓库均无未提交改动，边界检查通过。
- 独立检出的十二项测试仍为十一项通过（71.98 秒）；
  `PresentationNativeBackdropTest` 在初始模糊检查失败，范围仍为 9..108。
  不把此结果标为全部验证通过。记录：
  `build-inputs/self-capture-clean-checkout-result.json`、
  `build-inputs/self-capture-clean-tests.log`。后者保留完整失败输出。
- 本机 Release 应用预留并构建为 **1.0.12.166**，测试目标没有消耗构建编号。
  构建成功后已清空 CMake 精确版本覆盖，后续正常应用构建继续自动递增。
  日志：`build-inputs/self-capture-app-build.log`。
- 产物：`build-inputs/ti1-rx-binaries/Release/nearcast.exe`。
  SHA-256：`a82c64dee8afec0e6b845970d2e8111e386dd540f4ab2f040b85ca84ae02a437`。
- 使用原有 `nearcast-jc5k`、HID+AirPlay+WebCast、容量 1、localhost:7020
  配置，附加防回采环境变量启动。参数预检通过，启动返回 `controlReady`，
  控制面确认窗口可见；WebCast 选用云端，状态 `ready` 且连接已建立，本地
  服务在 78 端口运行。启动日志：`build-inputs/self-capture-launch-result.log`，
  后端检查：`build-inputs/self-capture-webcast-ready.log`。
- 对运行中的真实预览进程再做只读 Win32 元数据查询：两个 Unified 顶层窗和
  一个后景窗均读回 `0x11`。查询不读取窗口内容或操作输入，结果保存于
  `build-inputs/self-capture-live-affinity.log`。后续新建浮层由同一初始化路径覆盖。
- 本机延时查询还发现：控制窗的裁剪区域为空并隐藏时，DWM 会读回 `0`；
  通过已有控制面的窗口唤起操作恢复显示后，同一个 HWND 再次读回 `0x11`，
  不需要重启或重新设置属性。只读检查器因此核验当前可见、非最小化窗口的
  排除状态，并保留总窗口数，避免把这个隐藏读数误报成保护丢失。
- 原生夹具测试已经结束。重启中断了旧投屏，使用 RX 当前显示的投屏码重新
  连接后，再检查三键常态、hover 和生效态。最终用户链路尚未回验；原生顶栏
  模糊的间歇性失败也保持为未解决事项。
