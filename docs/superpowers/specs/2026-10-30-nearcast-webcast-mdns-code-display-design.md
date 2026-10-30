# NearCast WebCast mDNS and code-display 设计

## 意图

发送端在局域网中选择 WebCast 接收端后，可以请求现场接收端把当前四位投屏码显示在顶部悬浮窗。mDNS 只负责发现接收端和声明能力；投屏码仍由现场用户读取并输入，避免发现设备后绕过现场确认。

## 目标与边界

- NearCast WebCast 本地 backend 在服务生命周期内发布 DNS-SD 服务。
- 只发布 `_nearcast._tcp`（Bonjour domain 为 `local.`，完整服务实例类型为 `_nearcast._tcp.local.`）。NearCast 是接收端产品身份，WebCast、`code-display-v1` 和 `touchback-v1` 都作为同一服务的能力声明；本阶段不发布 `_webcast._tcp`，避免同一设备重复发现和能力判断分叉。
- TXT 记录只包含 opaque device id、显示名、协议版本、能力、HTTPS endpoint 和有界 TTL；不包含 pairCode、roomCode、token、password 或 secret。
- 发送端发现设备后，通过 HTTPS POST 请求 code-display；接收端返回 `shown`、`unavailable`、`rate_limited`、`not_supported` 或 `invalid_argument`，绝不返回 code。
- AirPlay 不发布 `code-display-v1`，不发送 touchback 数据。

## 协议

DNS-SD TXT：

```text
id=<opaque device id>
display=<display name>
version=1
capability=webcast[,code-display-v1][,touchback-v1][,trust-display-v1]
endpoint=https://<host>:<port>
ttl=60
```

`_nearcast._tcp` 表示产品身份与本地控制入口，`capability` 是能力集合，不是投屏会话的授权状态。`touchback-v1` 仍需在对应已认证 DataChannel 上协商并由用户启用；发现记录不能直接授权输入注入。AirPlay 继续使用其标准服务类型，不从 NearCast 的能力集合推断 AirPlay 支持触控。

TXT endpoint 只用于显示码请求。默认投屏信令仍走 `wss://cast.nearhub.us`，不能将 HTTPS 地址自动转换成本地信令地址。云端不可用时，独立的本地 room/code 由接收端 fallback owner 创建。根 host 在云端正常时也保留一个 discovery listener；延迟创建的 local receiver 复用该监听器，关闭其自身 discovery/fallback，避免递归。

发送端需以该服务的 SRV hostname、port 和解析地址确定可达目标。多网卡场景不能只采用 TXT 中最低 metric 网卡的 IP；也不能因 TXT 中出现任意 URL 就访问其他主机。`ttl=60` 是应用缓存提示，不是 Bonjour 实际记录 TTL 的覆盖。原生浏览器应处理 DNS-SD removal 和持续解析/续期，不能只等待首次 `ServiceResolved` 后让健康设备超时消失。

请求 `POST /nearcast/code-display`：

```json
{"type":"nearcast.code_display.request","version":1,
 "deviceId":"<opaque id>","requestId":"<opaque id>",
 "reason":"sender-device-selected"}
```

响应：

```json
{"type":"nearcast.code_display.result","version":1,
 "requestId":"<same id>","status":"shown"}
```

请求体上限 1 KiB，requestId 上限 128 字节；设备 ID 必须与当前发布者一致；同一来源最多每 10 秒接受 3 次。请求仅唤起本地顶部悬浮窗，不改变 pairing code、不建立 WebCast session，也不授权触控。

请求要求 `Content-Type: application/json` 和严格的 `Content-Length`，拒绝未知 JSON 字段、错误类型和异源浏览器 Origin。`shown` 只表示本地提示已显示，不承诺用户已看到或投屏已建立。HTTP worker 通过现有有界 owner 队列请求 UI；排队请求超时取消，退出先封闭队列再停止监听器。顶部 WebCast 提示持续 15 秒，不打开媒体窗口，码退役立即清除；AirPlay 认证提示优先。

## 首次设备信任（用户选择）

采用现场指纹核对与后续公钥固定信任。本地 HTTPS 沿用单独生成的自签名身份，私钥限制在用户目录内；固定身份是 `SHA256(DER SubjectPublicKeyInfo)`，表示为 64 位大写十六进制。证书 SAN 随 IP 变化更新时保留私钥，所以固定公钥不要求信任每张续签证书。公钥变化必须阻止原有代码显示请求并重新现场核对，不能用 mDNS 的 pin 自动覆盖信任。

首次发送端只完成 TLS 握手观察候选公钥，不发送业务 HTTP；随后用该候选 SPKI 的精确校验建立连接，在发送 HTTP 前验证 pin，只允许请求以下固定端点：

```text
POST /nearcast/trust-display
Content-Type: application/json
```

```json
{"type":"nearcast.trust_display.request","version":1,
 "deviceId":"<opaque id>","requestId":"<opaque id>"}
```

响应不带 fingerprint 或 code：

```json
{"type":"nearcast.trust_display.result","version":1,
 "requestId":"<same id>","status":"shown"}
```

接收端从自己的 TLS 公钥计算指纹，经产品 owner 在顶部独立提示中显示完整指纹 60 秒，按 4 行、每行 4 组、每组 4 位排版。请求不能指定或替换接收端显示的指纹，也不能显示 code。发送端显示从 TLS 握手观察到的相同格式指纹；现场人员逐组核对后显式确认，才按精确 deviceId 保存 SPKI pin 并允许后续 code-display。此操作不替代现场四位码输入。用户可撤销保存的信任；公钥变更不得静默续信任。

`trust-display-v1` 仅在接收端具备本地指纹显示回调时发布。该端点共用 code-display 的 1 KiB 请求限制、严格字段/版本/类型校验、Origin 检查和每源 3 次/10 秒预算。指纹提示与 WebCast code 提示互相替换；AirPlay 认证提示优先。它不会授权媒体或触控，协议和最终信任 UI 仍需两端真机验收。

## 实现归属

NearCast 产品层拥有 mDNS lease、HTTP 控制端点、限流和悬浮窗策略；DNS-SD SDK 只作为现有 Bonjour 依赖的适配器。Axent/AXTP 不承载发现私有字段，也不生成临时 wire ID。Tauri sender 只消费单一 NearCast 服务的能力声明并在用户选择设备后发起请求，随后仍要求用户输入现场四位 code。若未来需要第三方通用 WebCast 兼容，再单独评估是否注册兼容服务。

## 验收

自动化测试覆盖 TXT 敏感字段拒绝、单一 service type 的能力声明、请求校验/限流/过期、成功请求不返回 code，以及服务停止时注销 mDNS。真机验证覆盖同一局域网发现、设备选择、顶部显示 code、手动输入 code 建立 WebCast；AirPlay 设备不得显示 touchback 或 code-display 能力。
