# RX 全屏状态图标与应用图标

设计来源：[全屏后的四键](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6857-1908)、
[应用图标](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6849-1877)。

## 每路全屏按钮

保留已经确认的亚光材质、40 DIP 按钮和 16 DIP 图标。进入展开状态后使用
`6857:1893` 的原始收起图标，根尺寸 48×48 不变；退出后恢复此前的展开图标。
不因鼠标按下或命令确认就猜测展开状态。

`PresentationSourceExpanded` 与已有展开动作使用同一上下文：

| 场景 | 显示收起图标的条件 |
| --- | --- |
| presentation 已启用 | 此路是当前 primary，且实际视图是 Focus |
| 普通窗口 / presentation 不支持或关闭 | 实际窗口处于 fullscreen |
| Sidebar / Split / 非主路预览 | 显示展开图标 |

即使窗口本身 F11 全屏，Sidebar 中的每路按钮仍表示进入 Focus 的动作；窗口顶栏
的全屏按钮继续管理窗口状态。宿主发布每路 `expanded` UI 字段，页面据此设置
原始 SVG、提示文字及 `aria-pressed` / `aria-expanded`。这是本机展示状态，
不修改 AXTP、输入控制权或远端注入协议。

## 应用图标与主题

使用未修改的 Figma SVG，1166×1166、200 原始圆角、深蓝底板 RGB(30,33,46)、
白色标志并保留原始裁切。由 SDK 自带 librsvg/Cairo 分别直接渲染 16、20、24、
32、40、48、64、96、128、256 像素，生成含透明边缘的 32-bit 多尺寸 ICO。
来源哈希与复现步骤见 [资源记录](../../resources/branding/README.md)。

日夜转换要检查对比度，但不必把带底板的品牌图标整体反色。本轮三个既有 ICO
路径保存同一幅深底白标，兼容 exe、安装器和主题资源 ID。Windows 允许提供
不同主题图标，也允许共用资源，参见[微软图标指南](https://learn.microsoft.com/en-us/windows/apps/design/iconography/app-icon-design)。
此实现保留系统主题通知，同时用窗口当前 DPI 取得大小图标尺寸；对普通主窗口
和统一投屏窗口均同步窗口图标、class 图标，避免只替换 exe 后运行窗口仍显示旧图。

## 资源测试与版本

图标测试覆盖三个资源 ID、十个尺寸、深浅两种背景共 60 次实际 HICON 绘制，
验证白色标志、深色底板、圆角的部分透明覆盖及各主题资源一致。另在隐藏 HWND
检查大小窗口图标和 class 图标均已设置；不修改用户的 Windows 主题。

最初将产品 `nearcast.rc` 引入资源测试时，误触发了产品版本生成的依赖，分配了
171–173。已保留这些计数，改用独立的 `test-icon-resources.rc`，并验证测试目标
构建不再改变计数。新应用构建使用 1.0.12.174。

回归先在旧实现上失败：旧图标没有新底板、按钮没有确认后的还原状态。新资源
和 DOM / 布局回归已通过。

## 后台验证与交付

用户要求继续使用桌面，本轮最终验证采用不显示窗口、不移动系统鼠标的路径。
测试程序只创建隐藏 HWND；Edge 使用独立的 headless 会话，虚拟鼠标属于该会话。
原生鼠标、拖动、最大化等可见桌面回归按用户要求留待空闲时执行。

- 独立递归检出在新 binary 目录编译了三个 Windows 测试目标，六个固定子模块
  无变动。模型和图标资源测试通过，包含 60 次 HICON 绘制及隐藏窗口图标设置。
- 使用独立 WebView profile 启动 `allowDisplay=false` 的隐藏投屏宿主，确认实际
  宿主已经设置大小应用图标，并通过紧凑卡片的原生裁切检查；没有显示测试窗口。
- 无界面 Edge 加载独立检出导出的实际生产 HTML，检查展开与还原图标的完整
  SVG 哈希、Focus/窗口状态分离、无乐观切换、确认后的状态、另一来源不继承
  Focus、48→16 图标几何、hover 和更换绑定后的延迟确认。全部通过。
- 应用 exe 以 `LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE` 只读
  映射，验证最终二进制的三个图标资源与全部尺寸。不会执行另一个接收端实例。
- 应用 1.0.12.174 已构建并保持 WebCast 接收运行；后续测试与元数据更新不重启
  用户正在使用的进程。exe SHA-256：
  `09f0c34666f112c0e735513b843de85791d5220e89d010fc3d9a0f0831c7d722`。

本轮完成五项后台检查：模型、图标 fixture、隐藏投屏宿主、无界面 Edge、最终
exe 资源。其中 fixture 和最终 exe 各完成三个资源 ID × 十个尺寸 × 两种背景
的 60 次绘制。资源构建前后产品计数均为 174。可见的鼠标 / 拖动回归本轮未运行。
根仓库与独立检出均完成边界、差异和递归干净状态核验，固定子模块保持不变。

后台脚本为 `tests/presentation_expand_state.browser.mjs`，浏览器预览保存至
`build-inputs/brand-icons-headless-preview.png`；应用图标的深浅背景预览和生成
记录在 `build-inputs/brand-icon-preview`。这些是合成测试证据，不包含实际投屏。
验证输出为 `brand-icons-fresh-headless.log`、`brand-icons-fresh-hidden-host.log`、
`brand-icons-headless-browser.log` 和 `brand-icons-executable-resource.log`。
