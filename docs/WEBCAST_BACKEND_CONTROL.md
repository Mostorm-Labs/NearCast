# WebCast 后端状态控制面

此接口是可选的开发合同，来自 AXTP `specs/47-cast-webcast-backend.md`；保留旧的
`cast.getBackendStatus` / `cast.backendChanged`（UxPlay）语义。
当前开发绑定不是已发布的 `spec/v0.18.0`。精确源与快照见依赖的 `AXTP_SPEC.local.json`。

## 读取和订阅

连接 AXTP WebSocket，Identify 使用 `eventMasks: "cast.*"`，先查询
`cast.getControlCapabilities`。只有返回 `webcastBackend` 且 methods/events 中分别
包含以下方法/事件时才启用此功能；缺少 capability 表示不支持，不表示当前后端是 none。

- `cast.getWebCastBackendState`，参数 `{"controlVersion":1}`。
- `cast.webcastBackendChanged`，payload 与查询的完整返回体相同。
- 联合快照：`cast.getStatus`，参数
  `{"controlVersion":1,"include":["unifiedControl","presentationSettings","webcastBackend"]}`。
  `unifiedControl` 自身不会隐含新字段。

返回结构：

```json
{
  "backendContext": {
    "controlVersion": 1,
    "runtimeInstanceId": "11111111-1111-4111-8111-111111111111",
    "backendRevision": "3",
    "backendEventSequence": "3"
  },
  "state": {
    "enabled": true,
    "state": "ready",
    "selectedBackend": "local",
    "cloud": {
      "state": "offline",
      "transportConnected": false,
      "retainedPeerCount": 1,
      "connectedPeerCount": 1,
      "lastNetworkError": 12002
    },
    "local": {
      "fallbackEnabled": true,
      "serviceState": "running",
      "servicePort": 50000,
      "startAttempts": "1",
      "signaling": {
        "state": "ready",
        "transportConnected": true,
        "retainedPeerCount": 0,
        "connectedPeerCount": 0
      }
    }
  }
}
```

以上为合成示例。`selectedBackend` 是**当前提供给新连接的后端**。云端信令离线时，
已有 P2P 连接可以继续留在云端节点；云端恢复后，本地已有连接也不会被伪装成已迁移。
云端房间恢复后，RX 收到有效投屏码才重新选择 Cloud。等待期间可以用已就绪的 Local 投屏。
RX 会重试没有响应的建房和取码请求，并探测长时间没有消息的信令连接。换码响应超时后，RX 会撤下旧码并请求后端提供有效码。
`retainedPeerCount` 包含协商中的 peer，`connectedPeerCount` 表示控制/数据通道已打开。
这些字段不能证明媒体播放质量。历史 `lastNetworkError` / `lastStartError` 也不覆盖当前 state。

状态字段：

| 字段 | 取值 |
| --- | --- |
| state.state | disabled / starting / ready / failed / stopped |
| state.selectedBackend | none / cloud / local |
| cloud.state、local.signaling.state | disabled / offline / creatingRoom / awaitingRestore / ready / failed / stopped |
| local.serviceState | disabled / dormant / running / failed / stopped |

`servicePort` 仅在本机监听服务 running 时出现。错误仅返回脱敏的数值码，不返回路径或原始异常。
返回体和事件不包含投屏码、凭据、端点 URL、token、SDP/ICE 或身份私钥。

## 同步和兼容

宿主在同一次控制提交边界捕获后端与 P0/P1 状态。后端使用独立的 revision / eventSequence，
均为十进制 uint64 字符串；不会占用 P0 事件组，也不会推进 P1 设置编号。
仅可观察状态有变化时发完整替换事件，轮询本身不发心跳事件。

控制端先订阅再读取快照，有界暂存期间的事件，丢弃不高于快照屏障的旧事件，按连续编号应用
其余事件。遇缺号、溢出、epoch 变化、无效计数时重新同步。不得自动重放控制命令。
每次进程运行使用新 runtimeInstanceId；断开时旧状态必须标为过期。

调试器 `control-plane-ws-debugger` 已提供查询模板、状态摘要、完整 JSON 和独立同步实现。
旧接收端不会被自动调用新方法。新方法不操作后端、不重启服务、不修改重试、布局或音频策略。
