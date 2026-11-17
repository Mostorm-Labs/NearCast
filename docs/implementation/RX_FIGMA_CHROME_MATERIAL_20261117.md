# RX 顶栏、桌面提示与 toast 材质

日期：2026-11-17。
设计源：[Launcher / Screen Cast，6790:1554](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6790-1554)。
参考节点：顶栏 `6790:1557`、按钮 `6790:1561`、浮层 `6790:1575`。

## 本轮修改

| 对象 | 材质 |
|---|---|
| RX 顶栏 | 黑色 55%，底边白色 20%，CSS 背景模糊 50px |
| 顶栏按钮 | 白色 5%，描边白色 10%，阴影 0 / 2px / 30px / 黑色 10% |
| 设置浮层与布局/反控 toast | 黑色 80%，描边白色 20%，CSS 背景模糊 50px |
| 桌面顶部 AirPlay / WebCast / 指纹弹窗 | 黑色底板 alpha=204，白色描边 alpha=51，文字单独以全不透明度绘制；宿主支持时使用系统合成器背景模糊 |

沿用 RX 当前位置、尺寸、图标、水滴轮廓及交互。设计中的视频画面属于动态内容，
本轮不把参考视频或图标截图作为实现素材，不调整等待页及来源工具条的基础主题。
协议、AXTP/Axent/Runtime 依赖、采集、解码、反控和媒体重试行为不变。

`NearHubGlass.h` 保存独立 chrome tokens；页面只覆盖相应组件。
原生 `ChromeMaterialSurface.h` 通过独立灰度字形遮罩合成预乘 ARGB，避免将文字
与底板一起淡化，保持现有字体、字距和私有凭据生命周期。
`NativeChromeBackdrop.h` 为顶部原生窗口探测系统模糊能力，失败时保留透明底板，
不复制桌面/视频到 HTML。透明度减少与强制色彩模式保留可读性覆盖样式。

## 模糊的实际生效边界

顶部原生弹窗已通过真实合成器像素验证，后景高反差条纹被模糊，白色字形仍保持
不透明；原生模糊半径由 Windows 管理，不伪称为精确 50px。

顶栏、设置浮层、toast 的 WebView 样式按设计设为 50px。但当前原生 D3D 视频与
WebView 属于独立合成层，CSS backdrop-filter 无法采样该视频；系统模糊 API 在
当前 WebView 子窗口上也返回不支持。**本轮没有实现顶栏/toast 下方原生视频的真实
局部模糊**，不能把 CSS 属性断言当成该效果的证据。若要复刻这一部分，需要单独
调整视频/Chrome 合成方案，而不只是改变 CSS 参数。

## 验证记录

- 先更新真实 WebView2 预期，旧代码在“黑色 55% 顶栏”断言失败：
  `build-inputs/figma-material-red-tests.log`。
- Windows UI 5/5 通过：`PresentationControlsTest`、`PresentationControlsWebViewTest`、
  `PresentationChromeMaterialTest`、`PresentationControlsPageTest`、`WebCastCodePromptTest`。
  日志：`build-inputs/figma-material-review-tests.log`。
- 原生像素验证：仅使用自建窗口、固定测试文本和合成底图。验证 80% 黑色混合、
  不透明白字及实际系统模糊；没有读取真实配对码到截图。
- 完整窗口测试曾因 Windows 拒绝 SetForegroundWindow 而失败；测试现在复用已有
  owned-fixture 激活辅助函数建立前置条件，不改变产品的前台策略。
- 截图：`build-touchback-rx/figma-chrome-material-preview.png` 与
  `build-touchback-rx/figma-native-material-preview.png`；Figma 参考保存在
  `build-inputs/figma-material-visuals/figma-reference.png`。均不作为运行时资源。
- 依赖边界与 `git diff --check` 通过。干净递归检出与应用构建结果在完成后追加。
