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
和 DOM / 布局回归已通过；独立检出、原生交互与最终构建结果在验证后补齐。
