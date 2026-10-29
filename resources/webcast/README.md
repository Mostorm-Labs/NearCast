# WebCast 等待选屏提示

提示复用 [NearHub Launcher](https://github.com/Liar0320/Launcher) 的
`WaitingShare.vue`、中文文案和两张 SVG 装饰图，基于提交
`2bb918dd99c8532566f271d5885493416bda67fe`。本次只读参考 Launcher，未修改该仓库。

上游文件和 SHA256（UTF-8 原始内容）：

| 路径 | SHA256 |
| --- | --- |
| `packages/renderer/src/apps/webcast/views/Receiver/components/WaitingShare.vue` | `3eab871fcbd50ced610b976d324486b8de2b1068b1caf0e2cb83631893a6d25a` |
| `packages/renderer/src/assets/icons/decorator-img01.svg` | `b88d3869d613e494581afa4c6dfd8b3e9b979d11220de33fc0421b224f845140` |
| `packages/renderer/src/assets/icons/decorator-img03.svg` | `85e451be92cc69e44aa5091ae2a1ec32a144430a0bff7e6632c08f32f631f59d` |
| `packages/renderer/src/apps/webcast/vendors/i18n/locales/zh_CN.json` | `39d35790d1aa5fe6bb84a5d86e4372ed2e58288368cb83d7611d8fabe5c302c4` |

SVG 图形及渐变直接嵌入 `src/ui/PresentationControlsPage.h`，避免运行时文件路径、
外网请求和额外图片解码依赖；仅调整根节点尺寸、类名和辅助功能属性。文案为：

- 等待投屏
- 请在你的设备上选择要分享的内容
- 在设备窗口中选择并共享到此屏幕

WebCast 精确 peer/generation 的数据通道已打开且尚未收到首帧视频时，产品宿主
向 WebView 投影等待状态。信令成员加入本身不触发显示，收到音频不冒充视频就绪。
开始收到真实视频后移除；不根据视频暂时无进展或静态画面重新显示此提示。
断开或退休的 peer 不再出现在投影中，晚回调不能让已移除的 peer 复活。

没有媒体呈现时使用大幅提示；已有其他媒体呈现时使用右下角紧凑提示，
不改变布局、容量、音频及准入策略。多台等待设备共用一张提示并显示数量。
提示区域避开常驻码栏、顶部窗口按钮，跟随客户区和 DPI 缩放，并纳入原生 WebView
裁剪区域。等待状态属于窗口唤醒活动，但不建立媒体会话，也不触发投屏成功的码刷新。

启动后台、关闭仅隐藏、同一活动不反复唤醒、无托盘入口的行为保持不变。
共享 App 与工程入口都使用该状态投影；不增加 AXTP wire 字段或方法。

验证覆盖真实本机 GStreamer data-first 连接及后续媒体协商、共享宿主到原生
WebView 裁剪的联通、生产 HTML/内嵌 SVG、DPI/小窗口几何、隐藏和断开清理。
WebView 预览仅使用合成画面和空投屏码，不是桌面截图或真实发送端画音验收。
