# 每路三键在浅色投屏内容上的可辨识度

本记录保存 167 的对比度修正。后续用户选择替换玻璃材质，当前方案见
[半透明亚光涂层](RX_SOURCE_CONTROL_MATTE_20261118.md)；断开残影的定位见
[原生合成修正](RX_SOURCE_CONTROL_NATIVE_COMPOSITION_20261118.md)。

## 原因与复现

用户在 1.0.12.166 的窗口模式下反馈：防回采阻止截图，却没有解决按钮形态
不清；浅色/白色画面最明显，深色画面较正常。因此，之前把回采当作主要原因
的判断不充分。防回采是可选工程功能，不作为按钮材质验收的前提。

重新读取 [Figma 6703:1998](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6703-1998)
的完整设计上下文及截图，确认常态白色图标叠加白色 10% 底板，示例视频背景
较暗。这套材质直接叠到白色桌面上时，底板与图标会接近同色。

旧的原生测试只验证底板符合 10% 白色混合结果，没有验证图标能否被辨认。
新增 `PresentationSourceContrastTest` 使用产品 D3D11 sink 呈现合成背景，
从自建窗口三键的图标区域和无字底板采样相对亮度：

- 旧实现深色背景下，三键比值约 9.23 / 9.82 / 9.33。
- 浅灰 `RGB(224,224,224)` 下，反控图标与底板仅约 **1.27:1**，测试失败。
- 保留失败图 `build-touchback-rx/source-controls-contrast-failure.png` 和日志
  `build-inputs/source-contrast-red2-tests.log`。图像还显示外阴影被工具条的
  Win32 裁剪区域切成矩形边缘。

直接采集真实 RX 窗口的工具在关闭防回采后仍报 `window capture timed out`，
刷新窗口选择并激活后重试也失败；没有把这个工具失败当作材质问题的证据。
上述复现图来自独立合成夹具，不能称为用户会话截图。

## 本次调整

保留三个按钮的 40 DIP 尺寸、间距、圆角、四张原始 Figma SVG 与 16 DIP 图标
尺寸，以及确认后生效、等待、禁用和鼠标 hover 的交互规则。

在原有白色 10% 高光下面增加黑色 60% 衬底。这是针对任意桌面背景的明确
设计适配，不能描述成 Figma 原稿本来就有暗色底板。白色投屏内容上的常态
底板约为 `RGB(117,117,117)`，让白色图标保持可辨识。确认后的蓝色径向渐变、
等待的琥珀色、错误的红色作为上层填色，继续共用该暗色衬底。

原生窗口原有裁剪区域同时承担交互隔离，不能为了外阴影直接扩张命中区域。
本次只在原生材质样式下改用内轮廓，去掉会被截断的外阴影；独立 HTML
仍保留 Figma 的外阴影。窗口裁剪、手势穿透和反控采集代码没有修改。

不读取视频亮度来猜测主题，不新增视频回读、解码路径或 AXTP 字段。

## 验证契约

- 对深色、浅灰、纯白三类实际 D3D11 背景，分别检查三键图标与无字底板的
  相对亮度比值至少 3:1；此项是本组件的像素验收，不宣称整体可访问性合规。
- 单独检查按钮圆角附近能看到原始视频背景，防止裁剪阴影形成矩形脏边。
- 原有材质采样使用独立手算的混合值：背景红色通道 32 / 224 / 255，常态
  底板分别约 37 / 106 / 117；D3D11 与 H.264 窗口生命周期仍走相同检查。
- 页面测试继续验证精确图标加载、缩放、三种 hover、移出恢复及确认/等待
  状态。状态填色改为上层背景图，测试也观察真实显示的背景图变化。
- 真实屏幕采集对照仍保留。普通模式下新底板连续回采应收敛到暗色，而不是
  再现旧实现接近纯白的结果；保护模式继续采到后面的合成背景。

## 本地验证

新增测试先在旧实现上因浅灰底比值 1.27:1 失败，修改后通过。修改后的比值为：

| 背景 | 反控 | 声音 | 断开 |
| --- | --- | --- | --- |
| 深色合成视频 | 13.31 | 14.26 | 13.52 |
| 浅灰 224 | 5.11 | 5.33 | 5.23 |
| 纯白 255 | 4.35 | 4.54 | 4.45 |

页面、三色对比度、保护采集、普通采集四项通过（34.52 秒）；模型、原生命中、
GDI/D3D11/H.264 材质生命周期、普通与受保护输入七项通过（33.21 秒）。
这十一项为本次受影响范围，日志为 `build-inputs/source-contrast-green-tests.log`
和 `build-inputs/source-contrast-regression-tests.log`。页面检查保留精确资产、
16 DIP 尺寸、生效/等待与 hover 行为验证。

新底板普通回采实测从 49 收敛到 41，保护模式保持背景值 12；不再需要以禁止
截图来掩盖按钮的低对比度。原生纯白成功预览输出
`source-controls-contrast-preview.png`，只含合成内容。

边界检查及 `git diff --check` 通过，六个子模块无修改。本次未修改顶栏材质，
之前 `PresentationNativeBackdropTest` 的间歇失败仍为独立未解决事项，没有
以本次三键测试通过宣称整个 RX UI 已验收。

## 独立验证与本机预览

生产实现提交：`9447a80ee69045a471ea51faaca0488c85bb8008`。
采集夹具还补充了初始化期间续期显示的条件，避免 GPU 初始化耗尽工具条
可见租期；该改动只在测试中发送自建窗口消息，没有调整生产隐藏行为。

复用临时目录中的增量构建最初得到 10/11 通过，普通采集对照失败。续期后
仍读到旧版底板值 83。进一步检查可执行文件确认：检出的头文件已经包含新
样式，但 `PresentationCaptureGuardTest.exe` 仍未包含它；较大的 WebView
测试程序自身包含页面定义，掩盖了旧界面静态库未重编的问题。因此这些增量
结果不能当作最终独立构建证据。原始失败日志保留于
`build-inputs/source-contrast-clean-tests.log` 和
`build-inputs/source-contrast-clean-capture-lease-tests.log`。

最终验证改用全新的 `build-inputs/source-contrast-fresh-build`，避免复用旧
构建缓存，并把中间/产物目录移出系统临时目录。源代码来自七个干净仓库组成
的独立递归检出。日志确认 `PresentationControlsHost.cpp` 等原生界面文件
实际重新编译，两个 UI 测试 EXE 均包含新样式。十一项相关测试一次全部通过
（66.65 秒），构建后七个仓库保持干净。最终记录为
`build-inputs/source-contrast-fresh-checkout-result.json`、
`build-inputs/source-contrast-fresh-tests.log` 和
`build-inputs/source-contrast-fresh-details.log`。

本机 Release 已构建并启动为 **1.0.12.167**。预留一次构建号，测试目标不
消耗编号，构建后已清空精确版本覆盖。生产 EXE 已另行确认包含新样式。

- 产物：`build-inputs/ti1-rx-binaries/Release/nearcast.exe`。
- SHA-256：`21cafd599246e77ba9abcc78c0ac1232a1d890a8a69d551360a8b076a9d873a9`。
- 参数预检通过，真实启动返回 `controlReady`，接收窗口可见。
- 保留 `nearcast-jc5k`、HID+AirPlay+WebCast、容量 1、localhost:7020 配置。
  WebCast 云端连接与状态均已就绪，本地服务在 78 端口运行。
- 明确设置 `NEARCAST_SELF_CAPTURE_GUARD=0`，本次不启用截图排除。
- 构建/启动/后端日志分别为 `source-contrast-app-build.log`、
  `source-contrast-launch-result.log`、`source-contrast-webcast-ready.log`，
  均位于 `build-inputs`。启动元数据更新至 `figma-rx-active-launch.json`。
- 合成白底预览保存于
  `build-inputs/figma-material-visuals/rx-source-controls-bright.png`。

用户真实投屏链路需要用 RX 当前显示的投屏码重新连接后复验；不把合成预览
称为用户会话截图，也不以本次修正宣称顶栏原生模糊的独立暂态已解决。
