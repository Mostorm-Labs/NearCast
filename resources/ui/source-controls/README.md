# 每路控制按钮图标

当前布局：[Launcher 6849:1762](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6849-1762)。
开启状态沿用此前 [6703:1998](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6703-1998) 的已确认方案。
原始 SVG 下载后保持内容及根尺寸 48×48 不变，由 48px 图标容器按 1/3 缩放为
16 DIP。CMake 将原始字节编码为内嵌 data URL，不依赖运行目录或 Figma 临时 URL。

| 文件 | Figma 节点 | SHA-256 |
| --- | --- | --- |
| fullscreen.svg | 6849:1772 | 8847534b0f4f00ad9287f2c3cc8abdd037872be983d709cfd7864aa4f943ece9 |
| fullscreen-exit.svg | 6857:1893 | 7170127e2eebd113a6e3e1937dbd3599621343d1520a5f368164f9df08bce4bf |
| touchback.svg | 6849:1776 | f7e569d1340b267f93795614275a443c545437f7b5154e53c4a9a9f71b341d87 |
| touchback-on.svg | 6808:1689 | 7581b1c254e895db9c5bad883038f97e4e3894b1eba85021771134c6b0486c83 |
| audio-off.svg | 6849:1781（与原文件相同） | e62ce8c06caa46c49718586ca898980495a80ee610140a78b086a588e51a3a7e |
| audio-on.svg | 6808:1698 | 1bbfa6b459ae9a5b55f12a35f805f3f16df787968ced88a6fb6781d8876732fa |

断开图标对应 6849:1784，按设计的两根 36×4 圆角矩形旋转 ±45° 组成，使用
CSS 保留其原始几何和同一缩放方式。背景画面是动态投屏内容，不打包设计示例视频。
