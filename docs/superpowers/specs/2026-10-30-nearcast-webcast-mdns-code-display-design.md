# NearCast WebCast mDNS and code-display 设计

## 意图

发送端在局域网中选择 WebCast 接收端后，可以请求现场接收端把当前四位投屏码显示在顶部悬浮窗。mDNS 只负责发现接收端和声明能力；投屏码仍由现场用户读取并输入，避免发现设备后绕过现场确认。

## 目标与边界

- NearCast WebCast 本地 backend 在服务生命周期内发布 DNS-SD 服务。
- 只发布 `_nearcast._tcp.local.`。NearCast 是接收端产品身份，WebCast、`code-display-v1` 和 `touchback-v1` 都作为同一服务的能力声明；本阶段不发布 `_webcast._tcp.local.`，避免同一设备重复发现和能力判断分叉。
- TXT 记录只包含 opaque device id、显示名、协议版本、能力、HTTPS/WSS endpoint 和有界 TTL；不包含 pairCode、roomCode、token、password 或 secret。
- 发送端发现设备后，通过 HTTPS POST 请求 code-display；接收端只返回 `shown`、`unavailable`、`rate_limited` 或 `not_supported`，绝不返回 code。
- AirPlay 不发布 `code-display-v1`，不发送 touchback 数据。

## 协议

DNS-SD TXT：

```text
id=<opaque device id>
display=<display name>
version=1
capability=webcast[,code-display-v1][,touchback-v1]
endpoint=wss://<host>:<port>
ttl=60
```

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

## 实现归属

NearCast 产品层拥有 mDNS lease、HTTP 控制端点、限流和悬浮窗策略；DNS-SD SDK 只作为现有 Bonjour 依赖的适配器。Axent/AXTP 不承载发现私有字段，也不生成临时 wire ID。Tauri sender 只消费单一 NearCast 服务的能力声明并在用户选择设备后发起请求，随后仍要求用户输入现场四位 code。若未来需要第三方通用 WebCast 兼容，再单独评估是否注册兼容服务。

## 验收

自动化测试覆盖 TXT 敏感字段拒绝、单一 service type 的能力声明、请求校验/限流/过期、成功请求不返回 code，以及服务停止时注销 mDNS。真机验证覆盖同一局域网发现、设备选择、顶部显示 code、手动输入 code 建立 WebCast；AirPlay 设备不得显示 touchback 或 code-display 能力。
