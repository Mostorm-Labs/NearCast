# RX 顶栏缩放与底部 toast 材质修正

设计源：[Launcher / Screen Cast](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6790-1554)，浮层材质节点 `6790:1575`。
本轮范围为投屏窗口最大化后的顶栏，以及底部布局、反控状态 toast。
桌面顶部密码提示沿用上一轮实现，协议、采集、注入与媒体路径不变。

## 最大化问题与修复

在原生视频 HWND 绘制高反差合成图案，然后真实执行最大化，可以稳定复现：
顶栏左侧保留旧窗口宽度的灰色区域，右侧为正常的半透明材质。
分别隐藏 HTML 宿主、原生后景窗口的采样表明，残留位于透明 WebView 宿主。
仅重新启用系统 accent blur 或移除 CSS blur 均不能消除问题。

`PresentationControlsHost::SyncChrome` 在宿主尺寸变化时为 `SetWindowPos`
增加 `SWP_NOCOPYBITS`，丢弃已经不适用于新尺寸的客户区像素。普通窗口移动
继续使用原有标志，不改变标题拖动和捕获行为。最大化、还原、进入/退出 F11
全屏都走相同的尺寸同步路径。

原生宿主的页面帧带 `nativeMaterial: true`，页面据此停用重复 CSS backdrop
滤镜。实际视频由 Windows 合成器模糊，HTML 负责底色、描边、文字与交互。
独立 HTML 预览保留 `blur(50px)`；系统模糊半径由 Windows 决定，不能描述为
与 Figma 的 50px 高斯模糊逐像素一致。

## 底部 toast 与浮层边界

- toast 保留现有宽度（常规 320 DIP、状态提示 520 DIP）、64 DIP 高度、底部
  位置与文本语义。设置浮层也不改变布局与操作。
- 统一使用 Figma 浮层的 80% 黑色底板、20% 白色描边。圆角来自设计 48px
  按现有 1/3 显示尺度转换为 16 DIP；没有添加设计中不存在的投影。
- Windows 10 accent blur 会忽略 HWND 圆角区域与 DWM blur region。只设置
  HTML 圆角仍会在角外留下矩形模糊，因此圆角需要约束真实模糊窗口的物理范围。
- 圆角面板分成不重叠的水平矩形条带，圆弧内缩量按每行像素中心计算，相邻
  相同内缩量合并。条带只在面板尺寸或 DPI 圆角改变时重建，普通帧复用 HWND。
  完全透明的逻辑窗口保留整体几何；它本身没有 blur。
- 所有条带仍属于主窗口、位于 HTML 下方、不激活、不接收输入，并跟随主窗口
  置顶状态。隐藏、最小化、销毁时同时清理。顶栏仍使用单个矩形后景窗口。
  没有桌面采集、视频回读、额外解码或逐帧 CPU 图像处理。

## 回归与证据

`PresentationNativeBackdropTest` 使用自建原生窗口与合成视频内容，检查：

1. 最大化、还原、F11 全屏转换后的顶栏左右两侧都实际模糊，且颜色一致。
2. 面板外视频保持清晰；设置浮层及 toast 内部实际模糊。
3. toast 圆角外保持清晰，顶部圆弧中段仍模糊，没有矩形底板泄漏。
4. 最小化后包括圆角条带在内的后景窗口全部隐藏。

页面回归另验证原生/独立预览滤镜切换、常规及状态 toast 的 16px 圆角。
旧实现的最大化失败日志为 `build-inputs/figma-v3-max-red-tests.log`；圆角只改
CSS 而原生模糊仍为矩形的失败日志为 `build-inputs/figma-v3-rounded-tests.log`。

`build-inputs/figma-v3-final-tests.log` 中六项受影响 Windows 测试全部通过：
`PresentationControlsTest`、`PresentationChromeMaterialTest`、
`PresentationNativeBackdropTest`、`PresentationControlsPageTest`、
`PresentationTouchbackModeTest`、`WebCastCodePromptTest`（合计 22.77 秒）。
测试表达式简化后另跑原生后景回归，记录为 `figma-v3-readability-tests.log`。
依赖边界检查与 `git diff --check` 通过。

首次独立检出的原生回归在最大化时失败：右侧不论隐藏 HTML 或后景窗口都为
黑色，失败截图证实合成视频只画到了旧范围。夹具在 HWND 尺寸更新后、DWM
完成 DC 裁剪更新前绘制，不能把这次黑底采样用作材质结论。回归补充绘制就绪
条件：初次显示和尺寸改变后，反复绘制直到相应位置的原生视频具有高反差，
再按原有阈值验证模糊。初次绘制的同类失败另记录于
`build-inputs/figma-v3-clean-tests-initial-paint.log`。
没有放宽左右一致性、模糊程度或圆角泄漏断言。初次日志保留为
`build-inputs/figma-v3-clean-tests-first-attempt.log`。

合成截图为 `build-touchback-rx/figma-v3-maximized-preview.png` 与
`build-touchback-rx/figma-native-video-chrome-preview.png`。测试仅证明本机系统
合成和布局回归；真实投屏下的最终视觉效果由本机体验确认。

## 干净检出与本机预览

- 产品实现提交：`94fa89282a84a5e98c8e03f3766e99f4128b5d2b`。
  最终测试夹具及计数提交：`afc03c1981ad1327b740e2cdc2317549bacab3e9`。
  两者之间 `src/` 与子模块没有差异。
- 独立目录 `C:/Users/Chado/AppData/Local/Temp/nc-chrome-v3-7g_y1_dj` 从提交和
  六个子模块精确检出，恢复锁定的开发协议包并重新配置、编译两个 Windows
  UI 目标。夹具就绪修正提交后更新到精确提交，再编译并运行五项 UI 回归，
  全部通过（21.82 秒）；构建后主仓库及六个子模块保持干净。
  记录：`build-inputs/figma-v3-clean-checkout-result.json`；最终日志：
  `build-inputs/figma-v3-clean-revalidation-final.log` 和 `figma-v3-clean-tests.log`。
- 应用 Release 构建成功：**1.0.12.164**。本批先预留计数 164，再以精确预留
  版本串行编译，日志为 `build-inputs/figma-v3-app-build.log`。构建后已清空
  CMake 精确版本覆盖，后续应用构建继续自动递增，没有再次编译应用。
- 产物：`build-inputs/ti1-rx-binaries/Release/nearcast.exe`。
  SHA-256：`6fcffaa61c8afdaba547301ab4c9536726e25b6cfbec99b99bcb6fe653b2ac84`。
- 本机预览已通过非运行参数校验，真实启动返回 `controlReady`。控制面确认
  主窗口可见且非持续置顶。名称仍为 `nearcast-jc5k`，沿用 HID+AirPlay、
  容量 1、随机连接密码、localhost:7020。启动记录为
  `build-inputs/figma-v3-launch-result.log`；没有覆盖安装目录或发布分发包。
- 合成截图稳定副本：`build-inputs/figma-material-visuals/rx-chrome-v3-maximized.png`
  与 `build-inputs/figma-material-visuals/rx-chrome-v3-toast.png`。
