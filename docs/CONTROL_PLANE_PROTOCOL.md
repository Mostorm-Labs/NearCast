# NearCast ControlPlane 协议

最后更新：2026-06-24

本文档记录当前已经实现或已经注册的 NearCast 顶层 ControlPlane 协议。它只描述 `ws://127.0.0.1:7020/` 上的 `cast.*` 接口，不描述 HID 旧调试端口 `--hid-ws-port 7010` 上的 AXTP media bridge，也不描述 UxPlay 内部 `--airplay-ws-port`。

## 1. 传输与会话

### 1.1 WebSocket 地址

```text
ws://127.0.0.1:7020/
```

ControlPlane 只监听本机回环地址。端口占用时 NearCast 会记录错误，但 HID/AirPlay 接收能力会继续运行。

### 1.2 协议 envelope

当前 WebSocket payload 使用 AXTP WebSocket JSON profile，不是标准 JSON-RPC 2.0。

通用字段：

- `sid`：会话 id。客户端 identify 前为空字符串；identify 后使用服务端返回值。
- `op`：AXTP RPC 操作码。
- `d`：业务数据对象。

当前相关 op：

| op | 名称 | 方向 | 说明 |
| --- | --- | --- | --- |
| `0` | `Hello` | server -> client | 连接建立后服务端自动发送 |
| `2` | `Identify` | client -> server | 客户端必须先 identify |
| `3` | `Identified` | server -> client | identify 成功 |
| `6` | `Event` | server -> client | 事件推送 |
| `7` | `Request` | client -> server | 方法调用 |
| `8` | `RequestResponse` | server -> client | 方法响应 |

### 1.3 握手

服务端 hello 示例：

```json
{
  "sid": "",
  "op": 0,
  "d": {
    "axtpVersion": "0.10.0"
  }
}
```

说明：

- `d.axtpVersion` 是 AXTP spec 版本。
- 当前源码中的 `axtp-cpp-runtime` 包版本是 `0.10.0.0`，但该包版本目前没有通过 ControlPlane status 字段暴露。

客户端 identify 请求：

```json
{
  "sid": "",
  "op": 2,
  "d": {
    "randomSeed": 1,
    "eventMasks": "cast.*"
  }
}
```

服务端 identified 响应：

```json
{
  "sid": "1",
  "op": 3,
  "d": {}
}
```

后续所有 request 都使用 identified 返回的 `sid`。

### 1.3.1 Hello 重连语义与验证结果

`Hello` 是连接级消息：每一个新的 WebSocket client 连接建立后，服务端都必须主动发送一次 `op=0` hello。客户端不应该复用旧连接上的 hello，也不需要先发送 identify 来“唤醒” hello。

2026-06-24 修复并验证过一个重连问题：旧实现只在 `hasConnection=false -> true` 时发送 hello，如果旧 client 连接状态没有及时归零，后续重连 client 可能收不到 hello。当前实现用 WebSocket transport 的 connection generation 判断新连接，因此以下场景均已通过：

| 场景 | 预期 | 实测 |
| --- | --- | --- |
| 第一个 client 连接 | 收到 `op=0` hello | 通过，`axtpVersion=0.10.0` |
| 第一个 client 保持连接，第二个 client 连接 | 第二个 client 仍收到自己的 `op=0` hello | 通过，`axtpVersion=0.10.0` |
| 所有 client 断开后第三个 client 重连 | 第三个 client 收到新的 `op=0` hello | 通过，`axtpVersion=0.10.0` |
| hello 后 identify | 返回 `op=3` identified 和新的 `sid` | 通过，实测 sid 递增 |
| identify 后请求 `cast.getStatus` | 返回 `op=8` 且 `status.ok=true` | 通过 |
| identify 后请求 `cast.subscribeEvents` | 返回 `accepted=true`，事件列表包含 `cast.statusChanged` | 通过 |

本次 smoke 的状态快照显示：`activeSource=none`，`sources.hid.backend.connected=true`，`sources.airplay.backend.discoverable=true`。

### 1.4 请求与响应格式

请求：

```json
{
  "sid": "1",
  "op": 7,
  "d": {
    "id": 1001,
    "method": "cast.getStatus",
    "params": {}
  }
}
```

成功响应：

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 1001,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {}
  }
}
```

参数错误响应示例：

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 1002,
    "status": {
      "ok": false,
      "code": 12,
      "msg": "INVALID_ARGUMENT"
    }
  }
}
```

未 identify 就请求会返回 `CONTROL_OPEN_REQUIRED`；当前客户端应始终先完成 identify。

## 2. 方法列表

| 方法名 | 方法 ID | 状态 | 说明 |
| --- | ---: | --- | --- |
| `cast.getStatus` | `0x7F20` | 已实现 | 获取完整状态快照 |
| `cast.getPinCodeConfig` | `0x7F21` | 已实现 | 获取 AirPlay PIN/密码状态 |
| `cast.setAirPlayName` | `0x7F22` | 已实现 | 设置 AirPlay 搜索名称并立即重发布 |
| `cast.subscribeEvents` | `0x7F23` | 已实现 | 订阅事件，当前为 broadcast-all |
| `cast.getFlowControlState` | `0x7F24` | 已实现 | 获取当前 active source 的流控/统计状态 |
| `cast.requestKeyFrame` | `0x7F25` | 已实现 | HID 当前视频流请求关键帧；AirPlay unsupported |
| `cast.stopSession` | `0x7F26` | 已实现 | 停止当前 active session |
| `cast.setRenderFps` | `0x7F27` | 已注册 | 当前返回 unsupported |
| `cast.setFlowPolicy` | `0x7F28` | 已注册 | 当前返回 unsupported |

事件：

| 事件名 | 事件 ID | 状态 | 说明 |
| --- | ---: | --- | --- |
| `cast.statusChanged` | `0x7F60` | 已实现 | 状态变化广播，payload 内带完整 status 快照 |

## 3. `cast.getStatus`

获取 NearCast 当前完整状态快照。

### 3.1 请求参数

```json
{}
```

可选参数：

```json
{
  "includeSensitive": true
}
```

字段说明：

- `includeSensitive=false` 或不传：PIN/密码字段脱敏。
- `includeSensitive=true`：如果当前有 AirPlay PIN/密码，响应中允许返回明文 `pinCode`。

### 3.2 请求示例

```json
{
  "sid": "1",
  "op": 7,
  "d": {
    "id": 1,
    "method": "cast.getStatus",
    "params": {}
  }
}
```

### 3.3 无 active source 响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 1,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "receiver": {
        "role": "receiver",
        "protocols": ["hid", "airplay"],
        "state": "ready",
        "receiverPhase": "ready"
      },
      "activeSource": "none",
      "sources": {
        "hid": {
          "receiver": {
            "role": "receiver",
            "protocols": ["hid"],
            "state": "ready",
            "receiverPhase": "device-waiting"
          },
          "session": {
            "protocol": "hid",
            "sessionId": null,
            "receiverPhase": "device-waiting",
            "sessionState": "device-waiting",
            "activeStreams": 0
          },
          "pinCode": {
            "supported": false,
            "notApplicable": true,
            "protocol": "hid",
            "required": false,
            "visible": false,
            "pinCode": null,
            "redacted": false
          },
          "audio": {
            "enabled": true,
            "muted": true,
            "effectivePlayback": false
          },
          "window": {
            "hasWindow": false,
            "visible": false,
            "mode": "fullscreen",
            "fullscreen": false,
            "alwaysOnTop": false
          },
          "backend": {
            "backendType": "hid-axtp",
            "state": "device-waiting",
            "connected": false,
            "websocketPort": 7010
          },
          "flowControl": {
            "supported": true,
            "source": "hid",
            "targetRenderFps": null,
            "inputFps": null,
            "renderFps": null,
            "dropMode": "drop-late",
            "videoQueueFrames": 0,
            "videoQueueBytes": 0,
            "videoQueueDepth": 8,
            "lateFrameThresholdMs": null,
            "droppedFrames": 0,
            "lateFrames": 0,
            "keyframeRequestCount": 0,
            "videoChunks": 0,
            "audioChunks": 0,
            "seqGaps": 0,
            "unknownChunks": 0
          }
        },
        "airplay": {
          "receiver": {
            "role": "receiver",
            "protocols": ["airplay"],
            "state": "ready",
            "receiverPhase": "ready"
          },
          "session": {
            "protocol": "airplay",
            "sessionId": null,
            "receiverPhase": "ready",
            "sessionState": "idle",
            "sourceName": null
          },
          "pinCode": {
            "supported": true,
            "protocol": "airplay",
            "required": false,
            "mode": "random-toast",
            "visible": false,
            "hasPinCode": false,
            "pinCode": null,
            "redacted": false
          },
          "audio": {
            "enabled": true,
            "muted": true,
            "effectivePlayback": false
          },
          "window": {
            "hasWindow": false,
            "visible": false,
            "mode": "fullscreen",
            "fullscreen": true,
            "alwaysOnTop": false
          },
          "backend": {
            "backendType": "uxplay",
            "state": "ready",
            "discoverable": true,
            "displayName": "nearcast"
          },
          "flowControl": {
            "supported": false,
            "notApplicable": true,
            "source": "airplay",
            "reason": "uxplay-native-window-flow-control-not-wired"
          }
        }
      },
      "session": null,
      "pinCode": {
        "supported": true,
        "protocol": "airplay",
        "required": false,
        "mode": "random-toast",
        "visible": false,
        "hasPinCode": false,
        "pinCode": null,
        "redacted": false,
        "source": "uxplay-event"
      },
      "audio": {},
      "window": {},
      "backend": {},
      "flowControl": {
        "supported": false,
        "reason": "unsupported",
        "capability": "flowControl"
      },
      "sampledAt": "2026-06-24T06:30:00Z"
    }
  }
}
```

说明：

- `sources.hid.backend.connected` 表示 NA20 HID transport 当前是否打开。
- `sources.airplay.backend.discoverable` 表示 AirPlay runtime 当前是否运行；它目前还不是 DNSSD 注册健康度的完整证明。
- `activeSource` 为 `none`、`hid` 或 `airplay`。
- 顶层 `session/audio/window/backend/flowControl` 来自 active source；没有 active source 时这些字段为空对象、`null` 或 unsupported。

### 3.4 HID 投屏中响应重点字段

```json
{
  "activeSource": "hid",
  "sources": {
    "hid": {
      "session": {
        "protocol": "hid",
        "sessionState": "casting",
        "activeStreams": 2
      },
      "backend": {
        "backendType": "hid-axtp",
        "state": "rendering",
        "connected": true,
        "websocketPort": 7010
      },
      "window": {
        "hasWindow": true,
        "visible": true,
        "mode": "fullscreen",
        "fullscreen": true
      },
      "flowControl": {
        "supported": true,
        "source": "hid",
        "videoQueueFrames": 1,
        "videoQueueBytes": 120000,
        "droppedFrames": 0,
        "lateFrames": 0,
        "keyframeRequestCount": 0,
        "videoChunks": 300,
        "audioChunks": 300,
        "seqGaps": 0,
        "unknownChunks": 0
      }
    }
  },
  "session": {
    "protocol": "hid",
    "sessionState": "casting",
    "activeStreams": 2
  }
}
```

### 3.5 AirPlay 认证/投屏中响应重点字段

密码 toast 已出现但尚未认证成功：

```json
{
  "activeSource": "hid",
  "sources": {
    "airplay": {
      "session": {
        "protocol": "airplay",
        "receiverPhase": "authenticating",
        "sessionState": "waitingForPassword",
        "sourceName": null
      },
      "pinCode": {
        "supported": true,
        "protocol": "airplay",
        "required": true,
        "mode": "random-toast",
        "visible": true,
        "hasPinCode": true,
        "pinCode": null,
        "redacted": true
      }
    }
  }
}
```

说明：此阶段不应该抢占 HID。HID 只应在 AirPlay `cast.sessionStarted` 后被抢占。

AirPlay 投屏中：

```json
{
  "activeSource": "airplay",
  "sources": {
    "airplay": {
      "session": {
        "protocol": "airplay",
        "sessionId": "current",
        "receiverPhase": "rendering",
        "sessionState": "casting",
        "sourceName": "iPhone"
      },
      "audio": {
        "enabled": true,
        "muted": true,
        "effectivePlayback": false
      },
      "window": {
        "hasWindow": true,
        "visible": true,
        "mode": "fullscreen",
        "fullscreen": true,
        "alwaysOnTop": false
      },
      "backend": {
        "backendType": "uxplay",
        "state": "ready",
        "discoverable": true,
        "displayName": "nearcast"
      }
    }
  }
}
```

## 4. `cast.getPinCodeConfig`

获取 AirPlay PIN/密码状态。HID 不支持 PIN，因此该方法返回的是 AirPlay 侧状态；如果当前 build 没有 AirPlay host，会返回 unsupported。

### 4.1 请求参数

```json
{}
```

可选参数：

```json
{
  "includeSensitive": true
}
```

### 4.2 脱敏响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 2,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "supported": true,
      "protocol": "airplay",
      "required": true,
      "mode": "random-toast",
      "visible": true,
      "hasPinCode": true,
      "pinCode": null,
      "redacted": true,
      "source": "uxplay-event"
    }
  }
}
```

### 4.3 明文响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 3,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "supported": true,
      "protocol": "airplay",
      "required": true,
      "mode": "random-toast",
      "visible": true,
      "hasPinCode": true,
      "pinCode": "1234",
      "redacted": false,
      "source": "uxplay-event"
    }
  }
}
```

固定密码模式示例：

```json
{
  "supported": true,
  "protocol": "airplay",
  "required": false,
  "mode": "fixed-password",
  "visible": false,
  "hasPinCode": true,
  "pinCode": null,
  "redacted": true,
  "source": "configured"
}
```

## 5. `cast.setAirPlayName`

设置 AirPlay 搜索名称，并在 AirPlay 空闲或停止状态下立即重启 UxPlay runtime 重新发布 Bonjour 服务。当前实现不会在 AirPlay 认证中或投屏中强制改名；这类请求会返回 `publishState=busy`，由调用方稍后重试，避免改名操作误断开用户正在进行的投屏。

### 5.1 请求参数

```json
{
  "displayName": "nearcast-test",
  "apply": "immediate"
}
```

约束：

- `displayName` 必须非空。
- `displayName` 当前最大长度为 64 字节。
- `apply` 当前只支持 `immediate`。

### 5.2 成功响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 4,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "accepted": true,
      "displayName": "nearcast-test",
      "apply": "immediate",
      "publishState": "republished",
      "backendType": "uxplay"
    }
  }
}
```

如果调用发生在 AirPlay run thread 内，响应还可能包含：

```json
{
  "previousDisplayName": "nearcast"
}
```

### 5.3 忙碌、超时或失败响应示例

业务失败仍可能使用 AXTP 成功状态返回，调用方应检查 `result.accepted` 和 `result.publishState`。

AirPlay 正在认证或投屏时，改名请求不会打断当前 session：

```json
{
  "accepted": false,
  "displayName": "nearcast",
  "requestedDisplayName": "nearcast-test",
  "apply": "immediate",
  "publishState": "busy",
  "reason": "airplay-session-active",
  "backendType": "uxplay"
}
```

已有改名重发布仍在进行时，新的改名请求也会返回 busy：

```json
{
  "accepted": false,
  "displayName": "nearcast",
  "requestedDisplayName": "nearcast-test",
  "apply": "immediate",
  "publishState": "busy",
  "reason": "airplay-restart-in-progress",
  "backendType": "uxplay"
}
```

重发布超时时：

```json
{
  "accepted": false,
  "displayName": "nearcast-test",
  "apply": "immediate",
  "publishState": "timeout",
  "backendType": "uxplay"
}
```

参数非法时，AXTP status 为 `INVALID_ARGUMENT`：

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 5,
    "status": {
      "ok": false,
      "code": 12,
      "msg": "INVALID_ARGUMENT"
    }
  }
}
```

AirPlay 不可用时：

```json
{
  "supported": false,
  "reason": "unsupported",
  "capability": "airplay.name"
}
```

### 5.4 实测结果

2026-06-24 验证过以下运行时改名流程：

| 步骤 | 结果 |
| --- | --- |
| 初始状态 `displayName=nearcast` | `airplayState=ready`，`discoverable=true` |
| 调用 `cast.setAirPlayName({"displayName":"nearcast-rename-test","apply":"immediate"})` | 返回 `accepted=true`，`publishState=republished` |
| 等待状态快照 | `displayName=nearcast-rename-test`，`airplayState=ready`，`discoverable=true` |
| 再调用 `cast.setAirPlayName({"displayName":"nearcast","apply":"immediate"})` | 返回 `accepted=true`，`publishState=republished` |
| 最终状态快照 | `displayName=nearcast`，`airplayState=ready`，`discoverable=true` |

结论：空闲态运行中改名后可以继续发布 AirPlay 服务；真实 sender 需要重新从 AirPlay 列表中选择新的服务名。认证中或投屏中的改名请求应由调用方延后重试。

## 6. `cast.subscribeEvents`

订阅事件。当前实现是 broadcast-all：只要客户端完成 identify，服务端就会向连接上的客户端广播 `cast.statusChanged`。本方法主要用于显式确认订阅能力。

### 6.1 请求参数

```json
{}
```

### 6.2 响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 6,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "accepted": true,
      "mode": "broadcast-all",
      "events": ["cast.statusChanged"]
    }
  }
}
```

## 7. `cast.getFlowControlState`

获取当前 active source 的流控/统计状态。

### 7.1 请求参数

```json
{}
```

### 7.2 HID active 响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 7,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "supported": true,
      "source": "hid",
      "targetRenderFps": null,
      "inputFps": null,
      "renderFps": null,
      "dropMode": "drop-late",
      "videoQueueFrames": 1,
      "videoQueueBytes": 120000,
      "videoQueueDepth": 8,
      "lateFrameThresholdMs": null,
      "droppedFrames": 0,
      "lateFrames": 0,
      "keyframeRequestCount": 1,
      "videoChunks": 300,
      "audioChunks": 300,
      "seqGaps": 0,
      "unknownChunks": 0
    }
  }
}
```

### 7.3 AirPlay active 响应示例

```json
{
  "supported": false,
  "notApplicable": true,
  "source": "airplay",
  "reason": "uxplay-native-window-flow-control-not-wired"
}
```

### 7.4 无 active source 响应示例

```json
{
  "supported": false,
  "reason": "unsupported",
  "capability": "flowControl"
}
```

## 8. `cast.requestKeyFrame`

请求当前 HID 视频流生成关键帧。当前只支持 active source 为 HID 的场景。

### 8.1 请求参数

```json
{
  "reason": "control-plane-test"
}
```

`params` 会转发给 HID `video.requestKeyFrame` 路径；具体下游是否使用 `reason` 取决于发送端/AXTP 实现。

### 8.2 HID active 成功响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 8,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "accepted": true,
      "statusCode": 0,
      "result": {
        "streamId": 1
      }
    }
  }
}
```

### 8.3 超时或失败响应示例

```json
{
  "accepted": false,
  "statusCode": 20,
  "reason": "timeout"
}
```

### 8.4 非 HID active 响应示例

```json
{
  "supported": false,
  "reason": "unsupported",
  "capability": "requestKeyFrame"
}
```

## 9. `cast.stopSession`

停止当前 active source 的 session。

当前语义：

- HID active：调用 HID privacy stop 路径，关闭 active streams、flush/mute、关闭 product window，并释放 active source。
- AirPlay active：调用 UxPlay stop-current-session，不销毁整个 AirPlay runtime，Bonjour/发现能力应保持在线。
- 无 active source：返回 `accepted=false`。

### 9.1 请求参数

```json
{
  "reason": "control-plane-test"
}
```

### 9.2 HID/AirPlay active 响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 9,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "accepted": true,
      "statusCode": 0,
      "reason": "control-plane-test"
    }
  }
}
```

### 9.3 无 active source 响应示例

```json
{
  "accepted": false,
  "reason": "no-active-session"
}
```

## 10. `cast.setRenderFps`

当前已注册，但尚未实现。

### 10.1 请求参数示例

```json
{
  "fps": 10
}
```

### 10.2 响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 10,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "supported": false,
      "reason": "unsupported",
      "capability": "setRenderFps"
    }
  }
}
```

## 11. `cast.setFlowPolicy`

当前已注册，但尚未实现。

### 11.1 请求参数示例

```json
{
  "targetRenderFps": 10,
  "dropMode": "drop-late",
  "videoQueueDepth": 4
}
```

### 11.2 响应示例

```json
{
  "sid": "1",
  "op": 8,
  "d": {
    "id": 11,
    "status": {
      "ok": true,
      "code": 0
    },
    "result": {
      "supported": false,
      "reason": "unsupported",
      "capability": "setFlowPolicy"
    }
  }
}
```

## 12. `cast.statusChanged` 事件

当前所有状态变化统一广播为 `cast.statusChanged`。客户端应根据事件 payload 内的 `status` 快照判断具体变化类型，例如 NT10 投屏开始/结束、NA20 插拔、AirPlay PIN 状态变化、AirPlay session started/stopped、active source 变化等。

### 12.1 事件 envelope

```json
{
  "sid": "1",
  "op": 6,
  "d": {
    "event": "cast.statusChanged",
    "data": {
      "changedSections": [
        "receiver",
        "session",
        "pinCode",
        "audio",
        "window",
        "backend",
        "flowControl"
      ],
      "status": {},
      "sampledAt": "2026-06-24T06:35:00Z"
    }
  }
}
```

### 12.2 NA20 拔出事件重点字段示例

```json
{
  "event": "cast.statusChanged",
  "data": {
    "status": {
      "activeSource": "none",
      "sources": {
        "hid": {
          "receiver": {
            "receiverPhase": "device-waiting"
          },
          "session": {
            "sessionState": "device-waiting",
            "activeStreams": 0
          },
          "backend": {
            "backendType": "hid-axtp",
            "state": "device-waiting",
            "connected": false
          },
          "window": {
            "visible": false
          }
        }
      }
    }
  }
}
```

### 12.3 NT10 HID 投屏开始事件重点字段示例

```json
{
  "event": "cast.statusChanged",
  "data": {
    "status": {
      "activeSource": "hid",
      "sources": {
        "hid": {
          "session": {
            "sessionState": "casting",
            "activeStreams": 2
          },
          "window": {
            "visible": true,
            "fullscreen": true
          },
          "audio": {
            "muted": true
          }
        }
      }
    }
  }
}
```

### 12.4 AirPlay PIN 变化事件重点字段示例

```json
{
  "event": "cast.statusChanged",
  "data": {
    "status": {
      "sources": {
        "airplay": {
          "session": {
            "receiverPhase": "authenticating",
            "sessionState": "waitingForPassword"
          },
          "pinCode": {
            "required": true,
            "visible": true,
            "hasPinCode": true,
            "pinCode": null,
            "redacted": true
          }
        }
      }
    }
  }
}
```

### 12.5 AirPlay 投屏开始事件重点字段示例

```json
{
  "event": "cast.statusChanged",
  "data": {
    "status": {
      "activeSource": "airplay",
      "sources": {
        "airplay": {
          "session": {
            "sessionState": "casting",
            "receiverPhase": "rendering",
            "sourceName": "iPhone"
          },
          "audio": {
            "muted": true,
            "effectivePlayback": false
          },
          "window": {
            "visible": true,
            "fullscreen": true
          }
        },
        "hid": {
          "session": {
            "activeStreams": 0
          },
          "window": {
            "visible": false
          }
        }
      }
    }
  }
}
```

### 12.6 `cast.statusChanged` 实测解释矩阵

2026-06-24 使用 3 分钟持续监听验证过 `cast.statusChanged`。监听客户端完成 hello、identify、`cast.subscribeEvents` 后，共收到 27 条 `cast.statusChanged`，覆盖以下状态变化：

| 测试动作 | 关键判断字段 | 实测结果 |
| --- | --- | --- |
| NT10/HID 开始投屏 | `activeSource=hid`，`sources.hid.session.sessionState=casting`，`activeStreams>0`，`window.visible=true` | 通过 |
| NT10/HID 停止投屏 | `activeSource=none`，`activeStreams=0`，`window.visible=false` | 通过 |
| NA20 拔出 | `sources.hid.backend.connected=false`，`sources.hid.backend.state=device-waiting` | 通过 |
| NA20 插回 | `transport-connecting -> session-ready -> source-waiting`，最终 `connected=true` | 通过 |
| AirPlay 弹出密码 | `sources.airplay.session.sessionState=waitingForPassword`，`pinCode.visible=true`，`activeSource=none` | 通过，密码阶段不会提前抢占 HID |
| AirPlay 密码成功后开始投屏 | `activeSource=airplay`，`sessionState=casting`，`receiverPhase=rendering`，`sourceName=Mosaic` | 通过 |
| AirPlay 新投屏默认静音 | `sources.airplay.audio.muted=true`，`effectivePlayback=false` | 通过 |
| AirPlay 结束 | `activeSource=none`，`sources.airplay.session.sessionState=ended` | 通过 |

客户端解释事件时，建议以 `status.activeSource` 判断当前前台投屏源，以 `status.sources.<source>.session` 判断各接收端会话状态，以 `status.sources.<source>.backend` 判断接收端可用性。`changedSections` 当前是粗粒度列表，不保证只包含真实发生变化的字段。

## 13. 测试脚本最小示例

下面的 PowerShell 片段可用于人工验证握手、请求和事件。

```powershell
$ct = [Threading.CancellationToken]::None
$ws = [System.Net.WebSockets.ClientWebSocket]::new()
$ws.ConnectAsync([Uri]"ws://127.0.0.1:7020/", $ct).GetAwaiter().GetResult()

function Receive-Text {
  $buffer = New-Object byte[] 65536
  $seg = [ArraySegment[byte]]::new($buffer)
  $ms = [System.IO.MemoryStream]::new()
  do {
    $r = $ws.ReceiveAsync($seg, $ct).GetAwaiter().GetResult()
    if ($r.Count -gt 0) { $ms.Write($buffer, 0, $r.Count) }
  } while (-not $r.EndOfMessage)
  [Text.Encoding]::UTF8.GetString($ms.ToArray())
}

function Send-Text($obj) {
  $json = $obj | ConvertTo-Json -Depth 50 -Compress
  $bytes = [Text.Encoding]::UTF8.GetBytes($json)
  $ws.SendAsync(
    [ArraySegment[byte]]::new($bytes),
    [Net.WebSockets.WebSocketMessageType]::Text,
    $true,
    $ct
  ).GetAwaiter().GetResult()
}

$hello = Receive-Text | ConvertFrom-Json
$hello

Send-Text @{ sid=""; op=2; d=@{ randomSeed=1; eventMasks="cast.*" } }
$identified = Receive-Text | ConvertFrom-Json
$sid = $identified.sid

$script:rid = 0
function Invoke-Cast($method, $params=@{}) {
  $script:rid++
  Send-Text @{ sid=$sid; op=7; d=@{ id=$script:rid; method=$method; params=$params } }
  do {
    $msg = Receive-Text | ConvertFrom-Json
    if ($msg.op -eq 6) {
      "EVENT: " + ($msg | ConvertTo-Json -Depth 50 -Compress)
    }
  } while ($msg.op -ne 8 -or $msg.d.id -ne $script:rid)
  $msg.d
}

Invoke-Cast "cast.subscribeEvents" @{} | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getStatus" @{} | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getPinCodeConfig" @{ includeSensitive=$true } | ConvertTo-Json -Depth 50
Invoke-Cast "cast.getFlowControlState" @{} | ConvertTo-Json -Depth 50
```

## 14. 当前限制与后续补充项

- ControlPlane 当前只监听本机 `127.0.0.1`，未实现鉴权。
- `cast.statusChanged` 当前是统一状态变化事件，尚未拆成 `cast.pinCodeRequired`、`cast.sessionStarted`、`cast.deviceChanged` 等细粒度事件。
- `cast.statusChanged` 当前可能在短时间内出现重复快照，尤其是 HID/NA20 状态快速切换时；客户端应按快照字段幂等处理，后续可在服务端增加 debounce 或 changed-section diff。
- `cast.getStatus.sources.airplay.backend.discoverable` 只表示 AirPlay runtime 正在运行，尚未完整表达 DNSSD/Bonjour 注册健康度。
- `axtp-cpp-runtime` 包版本当前未通过 `cast.getStatus` 暴露；hello 里只有 AXTP spec version。
- `cast.setRenderFps`、`cast.setFlowPolicy` 当前只注册并返回 unsupported。
- AirPlay flow control 当前返回 `uxplay-native-window-flow-control-not-wired`。
- UVC 当前未接入默认 `--source all`，ControlPlane 的主要 active source 为 HID/AirPlay。
