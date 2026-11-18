# RX 亚光顶栏与每路侧边控制

设计来源：Launcher Figma `VyCrgYgQadCLdj5nSjt0mJ` / `6849:1762`。
本轮替代此前每路右下角三键横排，延续已选定的半透明亚光涂层。

本文为 1.0.12.169 的记录。后续顶部文字平滑、toast 亚光材质及按钮内边距参数
见 [1.0.12.170 修订](RX_CHROME_TEXT_TOAST_20261118.md)。

## 材质与贴顶轮廓

- 顶栏、AirPlay 密码 / WebCast 投屏码 / 设备指纹弹窗、每路按钮共用
  RGB(28,30,34) 86% 底色，叠加白色 10%→2% 的纵向渐变、白色 10% 轮廓。
- 顶栏和桌面顶部弹窗取消原生 compositor blur，按钮只保留内部轮廓。
  不再在这些表面下方叠加模糊窗口或外部投影。
- 桌面弹窗外部宽高不变，保持工作区顶部居中；顶部平直并覆盖第零像素行，
  两侧不再凹入。底部保留 8 DIP 圆角；不改变显示租约、私密内容过滤、
  无激活 / 无 owner 的显示机制。
- 桌面弹窗使用 premultiplied ARGB 绘制同一亚光材质，文字独立以不透明
  mask 合成。其形状仍以抗锯齿像素覆盖生成 HWND 区域。
- 设置菜单和底部状态提示维持各自现有材质，本轮不改变它们的显示流程。

## 每路控制布局

从上往下：**全屏 / 展开、反控、声音、断开**。

Figma 的 120 px 按钮、48 px 图标、40 px 间隔和48 px右边距按 1/3 映射为
40 DIP 按钮、16 DIP 图标、13⅓ DIP 间隔、16 DIP 右边距。整列 40×200 DIP，
在该路实际投屏区域右侧垂直居中；不是整个窗口的右侧。左右侧预览均沿用
同一规则，整个按钮列按 DPI 和可用区域等比缩小，不能溢出自己的卡片。

原始 SVG 48×48 尺寸不改，由 48→16 的外层 wrapper 缩放。
`fullscreen.svg` 来自 `6849:1772`，SHA256
`8847534b0f4f00ad9287f2c3cc8abdd037872be983d709cfd7864aa4f943ece9`。
反控关闭图标更新为 `6849:1776` 的原始资源；音频关闭图标与新设计逐字节相同，
复用已有文件。图标嵌入应用，不使用临时 Figma URL。

四键均支持 hover、按下、键盘焦点、禁用及 reduced-motion；hover 不发送操作。
反控确认后的蓝色状态和声音开关仍由后端状态决定。淡出后仅保留需要可见的
反控按钮，位于第二个槽位，原生输入区域也只保留该槽位。

## 展开动作与一致性

新按钮走与 presentation 双击相同的 `PresentationDoubleClickAction`：

| 当前上下文 | 结果 |
| --- | --- |
| 非主画面 / Split | 该路成为主画面，进入 Sidebar |
| Sidebar 主画面 | 按现有 Focus / Grid 双击设置转换 |
| Focus 主画面 | 按现有双击设置返回 Sidebar 或 Split |
| presentation 未启用 / 不支持 | 与普通视频双击相同，切换窗口全屏并可再次还原 |

页面发送本地 `source-expand` 消息，含完整 admission target、字符串表示的
meeting revision 和 settings revision。主机校验当前绑定、可见控制租约及两类
revision 后，在自己的最新状态上确定动作。页面不猜主画面 / Focus，也不新增
AXTP 字段或远端业务协议。角色动作继续进入现有命令队列并等待应用确认；
窗口全屏由 UI 主机完成并立即确认。等待期间禁止重复按钮操作，撤销的绑定
不能被延迟确认恢复。

## 验证

本地应用 `1.0.12.169` 构建成功，SHA256
`3b88b6cddd3fe54c1ac7193a49b1f8d6ecfd81ce7f8e707a2bfeab74fc2a5b9a`。
已重启并确认 WebCast `ready`，cloud 已连接、本地信令就绪；防回采仍关闭。

独立递归检出 `6359511` 的完整根仓库和六个固定子模块，在新建 binary 目录
重新编译三个 Windows 测试目标。确认实际编译了 `PresentationControlsHost.cpp`
和 `AirPlayPasswordToast.cpp`，没有复用旧 UI 静态库。

18 项检查最终全部通过：模型、完整窗口生命周期、原生顶部弹窗、原生视频上的
顶栏 / 最大化 / 还原、DOM、紧凑卡片、真实展开点击、GDI / D3D / H.264 视频、
浅色对比度、高反差条纹、默认 / 开启防回采、拖动、Touchback、受防回采保护的
输入及 WebCast 提示。首轮 185.29 秒通过 15 项；剩余三项在 `0d1de0a` 修正
测试前提后复测，9.39 秒全部通过，生产实现与首轮相同：

- 真实展开测试先通过已有 `activateOwnedFixture` 完成前台激活，避免后台
  测试进程的首次点击只完成激活。之后依次验证 A 主画面进入 Focus、B 成为主
  画面、Focus 回到 Sidebar，以及普通窗口全屏 / 还原；均命中实际 WebView。
- 捕获策略不再要求被移除的第六个顶栏 blur HWND，而是明确断言两个宿主表面
  和 AirPlay / WebCast / 指纹三类独立弹窗均存在且策略正确。
- 顶部弹窗的第零像素行全宽有材质覆盖，两侧没有额外投影；白色文字保持不透明。
  四键在黑 / 灰 / 白背景均达到至少 3:1 图标对比度；每键对自己的视频条纹采样
  行验证亚光合成，防止旧横排测试漏过竖排中的分层问题。

根仓库与独立检出均通过 AXTP 边界检查、`git diff --check`，六个子模块保持固定
版本且无未提交文件。测试输出位于 `build-inputs/source-rail-fresh-tests.log` 和
`source-rail-fresh-retests.log`；复核记录为 `source-rail-fresh-checkout-result.json`。
合成视觉证据保存在 `build-inputs/figma-material-visuals/rx-source-rail-matte-states.png`、
`rx-top-code-matte.png`、`rx-title-matte-maximized.png`。这些结果是本机测试证据；
用户真实投屏画面的最终主观材质效果仍由实际连接确认。
