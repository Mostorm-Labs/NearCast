# 每路三键的半透明亚光涂层

本文记录 1.0.12.168 的三键版本。后续四键侧栏和顶部材质的当前约定见
[亚光顶栏与每路侧边控制](RX_MATTE_CHROME_SOURCE_RAIL_20261118.md)。

## 用户选择与范围

用户反馈玻璃材质不稳定，并在三个替代方向中明确选择“半透明亚光涂层”。
本次仅应用于每路反控、声音、断开三个按钮，保留已有图标、尺寸、蓝色开启态
和鼠标 hover。顶栏、桌面提示及布局 toast 不在此次材质替换范围。

这是自定义绘制的涂层，不是系统 Acrylic/Mica。材质方向参考
[Fluent 材质分类](https://fluent2.microsoft.design/material)；通过颜色、渐变和
描边表现表面质感，不要求系统读取、模糊后方的视频或其他窗口。

## 视觉合同

| 项目 | 约定 |
| --- | --- |
| 常态底色 | `rgba(28,30,34,.86)`，保留少量背景透色 |
| 表面高光 | 白色从顶部 10% 渐变到底部 2%，不过度模拟反射 |
| 描边 | 白色 10%，保留原有圆角和精细轮廓 |
| 原生轮廓 | 使用框内轮廓，不把外阴影裁成矩形脏边 |
| 图标 | 四张原始 Figma SVG 与断开几何不变，仍为 16 DIP |
| 开启态 | 原有 `#439BFC` 描边、蓝色径向填色与已确认图标 |
| hover | 原有瞬时提亮；断开按钮为克制红色提示，移出恢复 |
| 等待/禁用 | 保留原有权威状态、pending 限制、禁用行为 |

所有三键在原生与独立 HTML 模式中都为 `backdrop-filter:none`，没有断开
按钮专用的原生模糊窗。蓝色/琥珀色/红色填色叠在共同底色上，不另走合成层。

原生主窗口与手势命中区域没有扩张。没有视频回读、额外解码、AXTP 字段或
反控注入逻辑变更；防回采在本机 UI 验收启动中保持关闭。

## 测试与取证

新增页面契约先在旧实现上失败，原因是断开按钮仍会采样后景；修改后
`PresentationControlsPageTest` 通过（19.28 秒），继续覆盖真实图标、缩放、
生效/等待状态及三种 hover。日志为
`build-inputs/source-matte-contract-red-tests.log` 和
`build-inputs/source-matte-page-tests.log`。

原生采样的独立手算预期为：背景红色通道 32 / 224 / 255 时，按钮中部约为
42 / 67 / 71；图标对比度继续要求至少 3:1。条纹测试仍要求同一高度三键
底板一致，采集对照仍区分正常录制与工程排除模式。

原生夹具的活动消息发送到产品主窗口，避免借给 GStreamer 的视频 HWND
截获导航消息；真实鼠标验证等待输入队列收到两条按钮消息，保留“恰好两条”
断言。之前测试期间出现过窗口切换造成的采样所有权失败，最终原生检查需要
协调短暂不操作鼠标键盘；不会放宽所有权或像素断言来掩盖该问题。

## 构建记录

实现提交为 `75cbeca6d4e99211b04e4ee44e408a6b8e17766c`。三个 Windows 测试目标
已在新的 `build-inputs/source-matte-fresh-build` 编译完成，源代码来自独立的
七仓库递归检出；尚未以编译完成代替原生测试结论。

应用预留并构建为 **1.0.12.168**，构建后已清空精确版本覆盖。产物为
`build-inputs/ti1-rx-binaries/Release/nearcast.exe`，SHA-256 为
`fd38a4134403539396bb84335acbff3ea5cfa37be2f76cd8f6de9638da7a5ad9`。
生产 EXE 与两种 UI 测试 EXE 均已确认含有亚光页面。构建日志为
`build-inputs/source-matte-app-build.log` 和 `source-matte-fresh-build.log`。

## 最终验证与启动

用户提供两分钟无鼠标键盘操作的窗口后，全新构建的十二项相关检查一次全部
通过（74.25 秒）。覆盖模型、真实页面、原生命中、GDI/D3D11/H.264、三色
对比度、条纹背景、普通/保护采集和普通/保护输入；构建后七个仓库保持干净。
这解决了验证期间窗口切换的干扰，不把此前被打断的测试当作通过。

| 背景 | 反控比值 | 声音比值 | 断开比值 |
| --- | --- | --- | --- |
| 深色 | 12.64 | 13.65 | 12.85 |
| 浅灰 | 8.84 | 9.47 | 8.99 |
| 纯白 | 8.30 | 8.89 | 8.44 |

条纹背景的同高度三键底板检查通过。正常录制的底板实测从 46 收敛到 43；
保护模式仍采到合成背景值 12，两种模式都核验六个实际创建的顶层窗属性。
主要证据为 `build-inputs/source-matte-fresh-checkout-result.json`、
`source-matte-fresh-tests.log`、`source-matte-fresh-details.log`。

原生检查结束后已明确通知用户可以恢复鼠标键盘操作。随后真实启动 168，
参数预检通过、启动返回 `controlReady`，接收窗口可见；保留
`nearcast-jc5k`、HID+AirPlay+WebCast、容量 1、localhost:7020 配置。WebCast
云端连接/状态与本地信令均就绪，本地服务在 78 端口运行。启动明确设置
`NEARCAST_SELF_CAPTURE_GUARD=0`，不对 UI 验收开启截图排除。

启动及后端证据为 `build-inputs/source-matte-launch-result.log`、
`source-matte-webcast-ready.log`。活动预览记录为
`build-inputs/figma-rx-active-launch.json`。稳定合成预览位于
`build-inputs/figma-material-visuals/rx-source-controls-matte-bright.png` 和
`rx-source-controls-matte-pattern.png`。

用户实际投屏需要用当前投屏码重新连接后复验。这十二项通过是三键相关的
验证结论，不代表之前记录的顶栏原生模糊暂态已解决。
