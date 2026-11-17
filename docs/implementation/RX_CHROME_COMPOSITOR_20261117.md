# RX Chrome 合成与第二轮材质

本文记录 1.0.12.163 的实现与验证。后续最大化修复及底部 toast 材质调整见
[第三轮记录](RX_CHROME_MAXIMIZE_TOAST_20261117.md)，其中的合成与圆角规则替代本文对应说明。

设计源：[Launcher / Screen Cast](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6790-1554)。
本轮根据本地测试反馈，同时修正桌面顶部窄提示条和投屏窗口内顶栏。

## 视觉规则

- 桌面顶部密码、投屏码、指纹提示的外部宽高和工作区顶部居中锚点不变。
  顶部衔接从 16 DIP 收小为 4 DIP，底部圆角从 20 DIP 收小为 8 DIP。
  浮点路径经过抗锯齿栅格化，底板与描边保留边缘覆盖率；窗口区域从非零
  alpha 的实际覆盖范围生成，不再用整数 HRGN 同时裁剪、填充和描边。
- 桌面窄提示条使用顶栏的 55% 黑色，而非首轮浮层的 80%。白色描边仍为
  20%，文字独立绘制且保持不透明。提示的内容校验、滚动和私有凭据租期不变。
- 投屏窗口顶栏保留 56 DIP 高度和完整客户区宽度、55% 黑色、20% 白色底边。
  设置浮层和 toast 保留 80% 黑色、20% 白色描边。按钮、尺寸和操作语义不变。
- CSS 保留设计标注的 `blur(50px)`。原生后景模糊由 Windows 合成器实现，半径
  由系统管理；不把它描述为精确可配置的 50px 高斯模糊。

## 原生视频与 UI 的合成

首轮仅设置 CSS backdrop-filter，无法模糊独立 HWND 中的原生视频。
现在 HTML 使用一个属于主窗口的工具型 popup 宿主：不加入任务栏，不自行激活，
客户区屏幕位置和尺寸跟随主窗口。透明 WebView 仍负责文字、按钮、底色和描边。

顶栏、设置浮层、toast 各有一个位于 HTML 宿主下方、原生视频上方的后景窗口。
每个后景 HWND 的实际尺寸仅覆盖对应面板。Windows accent blur 可能忽略一个
完整画布 HWND 的区域裁剪，所以不能在完整画布上打开 blur 再依靠 HRGN 限制。
这种做法会连面板外视频一起模糊，已经被原生像素回归排除。

后景窗口的内容为固定的 alpha=1 黑色透明表面，避免全零 alpha 被合成器剔除。
它不绘制文字，不接收输入，不采集桌面，不向 HTML 复制视频，也没有第二条视频
解码或逐帧 CPU 图像处理路径。色彩、按压和禁用等交互样式继续由原页面管理。
系统不提供此能力时保留页面半透明底板。

## 输入、焦点与生命周期

- `PresentationControlsHost` 仍独占 UI 线程、主窗口与原生视频 HWND。媒体侧借用
  的视频句柄不变，不涉及 AXTP、Axent、协议重试、输入采集或注入格式迁移。
- 可见顶栏上有原生 caption 输入层；视觉层淡出后，主窗口原有 caption 输入层
  继续接收首按拖动。两层调用同一套按下、恢复全屏/最大化、移动、捕获和取消逻辑。
  不依赖 WebView 跨进程触摸捕获，也没有新增长按阈值。
- 所属窗口通过 `GA_ROOTOWNER` 归属到主窗口；移动、DPI 和置顶状态同步。显示时
  确认 WebView controller 可见，淡出时撤下原生宿主。最小化、隐藏和退出立即
  撤下所有材质窗口，不把一次性 raise 变成浮层持续置顶。
- toast 输入转发层位于 HTML 宿主内，坐标仍映射到主窗口客户区。
  窗口按钮、反控总开关、每路目标绑定和控制面的窗口状态继续使用主窗口语义。
- 密码提示仍为独立的屏幕顶部非激活窗口，不受主窗口最小化/隐藏影响。

## 验证与产物

`PresentationNativeBackdropTest` 直接在自建宿主的原生视频 HWND 上绘制高反差
图案，与 HTML 文档分离。它验证面板外图案保持清晰、顶栏内实际模糊、后景随原生
图案变化更新，另检查设置浮层、toast 的模糊和最小化清理。旧实现的失败证据为
`build-inputs/figma-native-video-red2-tests.log`。

`PresentationChromeMaterialTest` 验证桌面提示条的尺寸、收小的衔接、半透明底板、
不透明白字和实际后景模糊。拖动测试继续使用真实 D3D11 sink 和原生鼠标/触摸输入。
认证时序测试将空闲的前台测试窗口移出鼠标可达区域，避免操作者的正常鼠标活动
续期顶栏；独立桌面密码提示仍在屏幕内，八秒断言没有放宽。

- 完整窗口与拖动回归通过：`figma-chrome-v2-exclusive-tests.log` 中
  `PresentationControlsWebViewTest` 61.01 秒、`PresentationCaptionDragTest` 21.63 秒。
  首轮受实际鼠标操作影响的失败日志保留，没有放宽时间或输入归属断言。
- 六项模型、材质、DOM、触摸和投屏码测试通过：`figma-chrome-v2-proof-tests.log`。
  其中 `PresentationNativeBackdropTest` 1.21 秒，检查三种面板的真实后景模糊。
  设置面板在左内边距采样，避开右侧不透明滚动条；布局 toast 按已有产品规则
  在合成投屏源存在时切换视图触发，不改变空闲状态的产品行为。
- 控制面及实际 WebRTC/媒体集成通过：`figma-chrome-v2-integration-tests.log`，
  `UnifiedControlHostIntegrationTest` 22.03 秒。测试的 UI 查找改为共享的所属窗口
  fixture，等待图形的原生裁剪和数据连接仍使用真实产品路径。
- 九项不同的受影响测试均已通过，日志分批记录，未描述为一次性整组通过。
  依赖边界与 `git diff --check` 通过。
- 合成截图：`build-touchback-rx/figma-native-video-chrome-preview.png` 和
  `build-touchback-rx/figma-native-material-preview.png`。背景和代码均为测试内容。

## 干净检出与本地运行

- 实现提交：`51f0df85142e6fc96a162ad04b0a74270b31b823`。
- 独立目录 `C:/Users/Chado/AppData/Local/Temp/nc-chrome-5zxjb8ev` 从提交和六个
  精确子模块指针重新检出、恢复锁定协议包、配置并编译两个 Windows UI 目标。
  五项材质/页面测试一次性通过（21.44 秒），包含原生视频、设置浮层、toast
  的实际模糊验证；构建后七个仓库保持干净。记录为
  `build-inputs/figma-chrome-v2-clean-checkout-result.json`，日志前缀为
  `build-inputs/figma-chrome-v2-clean-`。
- 应用 Release 构建成功，版本 **1.0.12.163**，源码 Git 标识为 `51f0df8`。
  首次并行构建因分配计数后 CMake 并行重新生成冲突而失败；保留失败日志，按
  `docs/VERSIONING.md` 在同一批产物中显式复用已经分配的 163 串行完成，没有
  回退计数。之后已清空本地 CMake 的精确版本覆盖，恢复下次构建自动递增。
  成功日志：`build-inputs/figma-chrome-v2-app-resume-build.log`。
- 产物：`build-inputs/ti1-rx-binaries/Release/nearcast.exe`。
  SHA-256：`e7dc44d4c1cc6f7acf8478c21c5e43ab526059275da3607f2fd52d957a243f3a`。
- 本地启动已经通过非运行参数校验和真实 `controlReady` 回执。接收端名称为
  `nearcast-jc5k`，沿用 HID+AirPlay、容量 1、随机连接密码、localhost:7020。
  控制面确认主窗口可见且非持续置顶。没有覆盖安装目录，也没有发布分发包。
- 稳定截图副本为 `build-inputs/figma-material-visuals/rx-chrome-v2-preview.png`、
  `build-inputs/figma-material-visuals/rx-desktop-strip-v2-preview.png`。

以上自动化仅使用合成内容，真实投屏和触摸硬件的视觉验收仍由本机实测确认。
