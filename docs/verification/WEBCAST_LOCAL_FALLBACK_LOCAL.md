# WebCast 本地信令回退

本轮仅在 NearCast 产品层实现本地后端和回退，不修改 AXTP wire 合同、Axent Core、
媒体准入、布局或音频策略。参考 NearHub Launcher 提交
`2bb918dd99c8532566f271d5885493416bda67fe` 中：

- `packages/main/src/modules/webcast/index.ts`、`endpointCandidates.ts`、`transportState.ts`
- `packages/smart-failover-socket/src/SmartFailoverSocket.ts`
- `packages/webcast-service/src/plugins/{room,pair-code,reconnection,webrtc-relay,receiver-control,heartbeat}/index.ts`
- `packages/webcast-service/src/core/https-server.ts`

参考仓库只读消费。未复制其证书或私钥，也不加载已有接收实例的 AirPlay 身份。

## 启动与恢复

启用 WebCast 后连接配置的云端，同时由局域网发现 owner 启动本进程的本地 HTTPS/WSS
后端和独立本地房间，云端健康时也可用。原有全局码栏／v1 放码保留云端优先规则；
新版 native TX 通过 v2 请求明确选择 local 或 cloud，不自动跨模式回退。
关闭发现但保留 localFallback 的配置仍使用连续离线 3 秒后的有界启动。
参见 [本地信令选择](../architecture/LOCAL_SIGNALING_SELECTION.md)。

本地默认绑定 IPv4 `0.0.0.0:78`，与 Launcher 默认端口一致。端口不可用时最多尝试
连续 16 个端口，不连接或停止占用该端口的其他程序。启动失败保留云端原有重试，
记录数值错误和尝试次数；本地重试间隔为 30 秒，避免循环创建服务。
隔离测试通过 `WebCastHostOptions.local` 指定 loopback、临时端口和独立数据目录。

本地和云端分别拥有信令状态机、房间、投屏码和重连 token，提供者绑定分别使用
`webcast-cloud` 和 `webcast-local`。两者共用已有 Unified 媒体宿主；上下屏及逐路
控制仍使用原精确 session/fence。云端中断不主动断开已有 P2P，本地新投屏也不
提前占用媒体槽位。云端恢复后保留已启动的本地服务及其会话，直到接收宿主退出；
不迁移房间、不重放媒体，不强制让本地发送端改连云端。

本地停止遵循原来的交互封闭、协议/媒体停止和宿主回收顺序。只关闭自己拥有的
监听器和连接；晚回调不能重建已封闭的后端或媒体会话。

## 使用

普通码栏保持云端优先，云端不可用且本地就绪时显示本地码。新版 TX 请求 local/cloud
后，独立提示及提示期间的码栏显示所请求服务的码，二者不可互换。局域网地址保留在
私有诊断与本地服务入口中；普通码栏不同时展示两套码或地址。浏览器在同一局域网
显式访问对应本地服务地址，例如：

```text
https://<接收端局域网地址>:<实际端口>/#/sender
```

本地网页、样式和脚本随 EXE 内嵌，不依赖 CDN、Node 或 Electron。先输入本地投屏码，
建立 data-first 控制连接，再由用户点击“选择屏幕或窗口”调用浏览器选屏。
媒体使用已有 H.264/Opus 接收路径，浏览器必须支持相应编码与屏幕共享。
取消选屏不伪造媒体；停止、下屏和页面退出释放浏览器采集。
信令重连不重新请求或重放屏幕采集授权；服务重启后身份未知时要求重新连接。

后台启动、关闭仅隐藏、最后活动退出后隐藏、无托盘入口保持原行为。
需要查看空闲码栏时，使用已有控制面 `cast.setWindowState`，参数为
`{"alwaysOnTop":true}`，只恢复/前置窗口一次。

## TLS 与边界

本地服务在 `%LOCALAPPDATA%/NearCast/webcast-local-tls` 中独立生成 ECDSA 身份，
目录 ACL 限当前用户和 SYSTEM。私钥稳定保留；证书在有效期和当前地址仍匹配时复用，
需要更新 SAN 或续期时沿用本机私钥签发。不会导入系统信任，不会读、复制或 hash
已有接收实例的 `receiver.pem`，私钥和 token 不进入普通诊断或测试包。

浏览器首次访问本地自签名 HTTPS 时需要用户确认本机证书。Windows 防火墙须允许
发送端访问实际本地端口；程序不自动修改防火墙或系统证书信任。
云端 WinHTTP 继续使用系统证书和主机名校验；本机内嵌接收端仅信任这个后端的
证书文件，通过证书中的 `localhost` DNS 名称连接并验证主机名（现有 IXWebSocket
版本的 host 校验按 DNS 名称处理 IP 字面量）。LAN 地址另有正确的 IP SAN。
服务端无需客户端证书，receiver 角色另外要求 loopback
来源与本进程的随机 owner 凭证。普通 LAN 客户端只能作为 sender 加入。

后端使用固定 HTTP 路由，不读取请求指定的磁盘文件；请求头限制 16 KiB、3 秒，
拒绝请求体及跨源 WebSocket Origin。JSON 消息限制 1 MiB/32 层，客户端/token
保留最多 64 项，房间成员最多 32 个；短时间重复 join 有界。重连 token TTL 为
60 秒，过期、主动下屏或停止后不能恢复旧房间。中继身份来自连接记录，不信任
消息里的 `userId`/`hostUserId`。投屏容量仍由产品媒体 owner 执行。

IXWebSocket 使用其已有 OpenSSL TLS 实现，CMake 补全 Windows Crypt32 链接。
`cmake/LocalWebCastIXTLS.cmake` 对固定上游源码的 LF 归一化 SHA256
`befffe0990b053651d0938545618be56f9ae95c49dd4ca062f22e87fd171cd45`
做严格检查，只在构建目录生成带 3 秒服务端握手上限、按 socket 就绪等待的副本。
原版本 `SSL_accept` 在非阻塞连接上无限忙等，静默 TCP 客户端可阻塞监听和退出；
已保留补丁前失败与补丁后通过的实际回归证据。上游内容变化会导致配置失败，须重新
审查补丁。子模块工作树和 pin 未修改，没有放宽公共云端 TLS 校验。
同一构建补丁还对 `IXSocketServer.cpp` 的 LF 归一化指纹
`ad5f4bb07a960cf05eaaeb765c8e762294a91838e0f3ec19a81034aa5c94cfe3`
做严格检查。Windows 监听采用 `SO_EXCLUSIVEADDRUSE`，避免 `SO_REUSEADDR` 与
已存在的服务共享端点；其他平台保留原绑定选项。占用测试刻意让既有独立监听器允许
地址复用，仍要求新服务另选端口并保留原监听器。该补丁同样只生成构建目录副本。

## 验证入口

- `LocalWebCastSignalingTest`：角色、码轮换、中继身份、踢出、重连、TTL、容量和封闭。
- `LocalWebCastSenderPageTest`：生产页面脚本的连接/协商、H.264/Opus 选择、采集授权、
  取消、停止、重连和跨重启 fencing。使用替身，不是真实浏览器权限验收。
- `WebCastLocalFallbackTest`：真实 loopback HTTPS/WSS、局部证书信任、端口占用、
  公共文件路由、稳定证书、静默 TLS 客户端时的退出上限、角色/跨源拒绝、实际 WinHTTP 连接失败回退，以及云端中断/恢复时的
  原有 P2P 与新本地 H.264/Opus 媒体共存、精确独立下屏和有界启动失败。
- 受影响的原 WebCast、共享控制宿主、窗口/viewport、until-closed 和边界检查。
- 全新递归检出构建、`git diff --check`；协议开发绑定和依赖 pin 原样保留。

真实桌面浏览器的证书确认、原生选屏、局域网路由/防火墙及实际画音仍需人工验收。
测试只使用独立 loopback 监听器和生成媒体，不操作当前用户接收实例，不恢复自动观察。
