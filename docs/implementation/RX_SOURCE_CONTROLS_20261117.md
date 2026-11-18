# 每路反控、声音和断开按钮

同机整屏投屏的按钮发白调查和工程防回采选项，见
[RX 同机防回采记录](RX_SELF_CAPTURE_GUARD_20261118.md)。
浅色画面下三键不可辨识的正式修正，见
[三键对比度修正](RX_SOURCE_CONTROL_CONTRAST_20261118.md)。
断开按钮的分层残影修正，见
[三键原生合成修正](RX_SOURCE_CONTROL_NATIVE_COMPOSITION_20261118.md)。
当前采用用户选择的[半透明亚光涂层](RX_SOURCE_CONTROL_MATTE_20261118.md)。

设计源：[Launcher 6703:1998](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6703-1998)。
采用更新后的关闭态 `6703:2056` 和生效态 `6808:1683`；图稿中两行用来展示
状态，产品中每路只显示一组三个按钮。

## 布局与素材

三个按钮从左到右为反控、声音、断开，位于各自投屏画面右下角。移除原先
右侧居中的两键竖条，以及右上角单独的“控”文字按钮。

按现有 3840px 设计画布到 1280 DIP 的尺度，按钮为 40 DIP，图标为 16 DIP，
间距 13⅓ DIP，距画面右边和底边各 18⅔ DIP。反控、声音圆角为 12 DIP，
断开圆角为 13⅓ DIP；共用 `rgba(28,30,34,.86)` 亚光底色、白色 10% 到 2%
的轻微渐变和白色 10% 描边，确保白色桌面上也能看清原始图标。独立 HTML
保留黑色 25% 外阴影；
原生窗口使用内轮廓，避免外阴影被严格的交互裁剪区切成矩形脏边。
横条总宽 146⅔ DIP，没有公共底板。小卡片统一缩放整组按钮、图标和间距，
几何以所属画面和实际 DPI 计算，不根据整个窗口右边定位。

四个原始 SVG 包括反控关闭/开启、声音关闭/开启，保存于
`resources/ui/source-controls`，来源节点和 SHA-256 见该目录 README。
根尺寸 48×48 不改动，48px 容器缩放为 16 DIP。构建时从原始字节生成内嵌
data URL，运行时不读取开发目录或访问 Figma。断开符号按图稿的两根圆角
矩形组成，不替换原始图标系统。设计中的示例视频不作为产品资产。

## 状态与反馈

| 状态 | 呈现 |
| --- | --- |
| 反控关闭 | 图稿的白色触控图标、半透明亚光涂层和细描边 |
| 反控已生效 | 图稿的蓝色触控指示 SVG、`#439BFC` 描边、中心 50% 到边缘 20% 的蓝色径向渐变 |
| 等待/异常 | 沿用主机投影的琥珀色或红色提示；不会把未确认请求画成生效态 |
| 声音关闭/开启 | 分别使用图稿的静音和扬声器 SVG；底板保持图稿样式 |
| 普通鼠标 hover | 额外白色 10% 提亮层和更清晰的描边，120ms 过渡 |
| 反控已生效 hover | 保留原始渐变和蓝色图标，叠加提亮层、稍浅蓝色描边 |
| 断开 hover | 额外红色 22% 提示层及淡红色描边 |

hover 为瞬时反馈，鼠标移出后消失，不改变 `aria-pressed`、图标语义或发出
反控、声音、断开指令。按住按钮仅增强瞬时反馈。禁用/处理中抑制 hover，
键盘焦点使用内侧描边，减少动画偏好关闭过渡。

反控请求沿用每目标 pending 限制，待确认时不能重复提交。图标和材质在主机
状态到达后更新；声音不乐观切换，断开仍针对精确的会话及绑定代数。
反控生效后保留可关闭入口；普通工具条按原有空闲租期隐藏。

## 原生合成与验证

HTML 和 Windows 原生命中区域共用三键几何，原有双击保护、目标校验和退出
清理保持有效。Windows 三键统一使用同一 WebView 材质，移除断开按钮独有的
原生分带模糊，避免跨窗口合成产生横纹或残影。不增加视频回读或额外解码路径。
没有 AXTP 字段、协议流程、音频策略或输入注入格式修改。

验证包含生产页面中的四张图标实际加载与 16 DIP 渲染、开启/关闭/等待状态、
两路并存、待确认重复操作、退役绑定迟到事件、小卡片缩放与命中，以及真实
浏览器鼠标事件触发三种 hover 和移出恢复。浏览器内部鼠标事件只作用于合成
夹具，不操作用户的发送端或反控系统。

`PresentationSourceControlsTest` 将现有 `--compact-only` 原生回归注册为独立
CTest，并沿用正常测试所需的 GStreamer、vcpkg、DNS-SD 依赖路径。
合成截图为 `source-controls-states-preview.png`、
`source-controls-active-hover-preview.png`、`source-controls-disconnect-hover-preview.png`。

本地页面（包含三键 hover、移出恢复及开启态保持）通过，最新整组记录在
`build-inputs/source-controls-final-tests.log`：模型、桌面提示条、页面、原生
小卡片命中和触摸模式五项通过；其中原生顶栏模糊在该次运行出现一次失败，
高反差图案仅被底色压暗，没有实际模糊。为其补充失败截图和重新绑定效果的
诊断后，独立三次运行全部通过（9.21 秒），见
`build-inputs/source-controls-blur-diagnostic-tests.log`。未稳定复现该首次失败，
没有据此修改生产模糊实现、放宽采样阈值或跳过断言，也不宣称该暂态已根治。

## 独立检出与本机预览

- 实现和测试提交：`00452dd4a2c1d7158554e78516a06d08454b640d`。
- 独立递归检出目录 `C:/Users/Chado/AppData/Local/Temp/nc-chrome-v3-7g_y1_dj`
  精确更新到该提交及六个子模块指针，恢复锁定开发协议，重新配置、编译两个
  Windows UI 目标。六项回归一次性全部通过（28.22 秒），其中原生模糊 3.35 秒、
  页面含 hover 19.31 秒、小卡片命中 0.78 秒。构建后七个仓库保持干净。
  记录为 `build-inputs/source-controls-clean-checkout-result.json`；日志为
  `source-controls-clean-validation.log`、`source-controls-clean-tests.log`。
- 边界检查及 `git diff --check` 通过。上文首次模糊暂态未在独立检出中复现，
  继续保留失败及诊断证据。
- 应用 Release 预留并构建为 **1.0.12.165**，源码为上述实现提交。构建后清空
  CMake 精确版本覆盖，下一次应用构建继续自动递增；测试目标没有消耗编号。
  构建日志：`build-inputs/source-controls-app-build.log`。
- 产物：`build-inputs/ti1-rx-binaries/Release/nearcast.exe`。
  SHA-256：`b4224bedcb28ee3f5ec4116a5a384958dba9b0de72c65bffe712738ccfe3dace`。
- 本机参数预检成功，真实启动返回 `controlReady`，控制面确认主窗口可见且非
  持续置顶。保留 `nearcast-jc5k`、HID+AirPlay、容量 1、localhost:7020 的调试配置。
  启动回执为 `build-inputs/source-controls-launch-result.log`，未覆盖已安装应用。
- 合成预览稳定副本位于 `build-inputs/figma-material-visuals/`：
  `rx-source-controls-states.png`、`rx-source-controls-active-hover.png`、
  `rx-source-controls-disconnect-hover.png`。它们用于组件验收，真实投屏内容和
  硬件注入体验继续由本机实测确认。
