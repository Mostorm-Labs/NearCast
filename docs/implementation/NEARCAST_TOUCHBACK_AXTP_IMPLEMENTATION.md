# NearCast Touchback AXTP 实现手册

本文把 NearCast WebCast 接收端、Tauri sender、NA20 relay 和 NT10 HID endpoint
需要共同实现的链路固定下来。协议事实以 AXTP 子模块 commit `473f0ec`
及其 generated registry 为准；NearCast 主仓库通过 commit `27c5626` 引用该版本。

相关协议文档：

- [AXTP business brief](../../third_party/axent/third_party/axtp/workspace/business/nearcast-touchback.md)
- [WebCast/NA20/NT10 flow](../../third_party/axent/third_party/axtp/workspace/flows/nearcast-touchback-na20-nt10.md)
- [input.stream](../../third_party/axent/third_party/axtp/workspace/protocol/input/input.stream.md)
- [cast.touchback](../../third_party/axent/third_party/axtp/workspace/protocol/cast/cast.touchback.md)
- [cast.presentation](../../third_party/axent/third_party/axtp/workspace/protocol/cast/cast.presentation.md)

## 1. AXTP registry facts

| Fact | Value |
|---|---|
| Stream capability | `input.stream` (`0x0A01`) |
| Open | `input.openStream` (`0x0A01`) |
| Close | `input.closeStream` (`0x0A02`) |
| Stream kind | `touchback` |
| Format | `touch-batch-v1` |
| Direction | `receiver_to_source` |
| Control capability | `cast.touchback` (`0x1609`) |
| Presentation capability | `cast.presentation` (`0x1608`) |
| Control methods | `cast.get/setTouchback*`, `cast.getControlCapabilities` |
| Resolution preference | `inherit` or `prefer1080p` |

The generated registry is the implementation contract. Do not allocate local IDs,
rename methods, or hand-edit generated JSON/Markdown.

## 2. End-to-end ownership

```text
NearCast receiver
  ├─ ControlPlane owner: target gates, canvas/geometry, mode and lifecycle
  ├─ WebCast adapter: collect input and emit canonical binary frames
  └─ HID adapter: write the same stream semantics to AXTP
       → NA20: opaque ordered relay
       → NT10: validate, map normalized coordinates, emit HID reports

Tauri sender/source
  └─ receive WebCast frames, validate binding, inject into the selected Windows source
```

The target fence is `sessionId + sessionGeneration + slotId + bindingGeneration +
lifecycleGeneration`. A slot index, code, IP, MAC, HWND, or display name alone is
never sufficient. AirPlay does not advertise `cast.touchback` and never opens this
stream.

## 3. Control-plane sequence

1. Sender discovers the single NearCast mDNS service, establishes authenticated
   control, and completes first-use certificate fingerprint confirmation. Discovery
   is only a candidate list; it is not authorization.
2. Sender calls `cast.getControlCapabilities` and selects one WebCast target. It
   may request code display through the existing product control message.
3. Sender calls `cast.setTouchbackEnabled(target, true)` for that target. The receiver
   local UI gate (`receiverOptIn`) must also be on.
4. The owner computes
   `effectiveEnabled = receiverOptIn && controllerRequested && targetIsPresented &&
   capability && protocol != airplay` and publishes `cast.touchbackChanged`.
5. Once the state is `active`, the owner opens `input.openStream` with
   `streamKind=touchback`, `format=touch-batch-v1`, `preferredMode=touch`,
   `supportedModes=[touch, mouse]`, target generations, canvas/geometry revisions and
   tokens. `accepted=true` is not the same as `active=true`.
6. The result supplies `streamId`, `epoch`, `acceptedMode`, limits, revisions and
   tokens. Both sides cache the complete binding before sending events.

For disable, route change, mode switch, geometry change, disconnect or timeout:
fence new events → emit idempotent reset/release → `input.closeStream` → publish
state → open a new epoch if the gates are enabled again. Closing touchback must not
restart audio/video streams.

## 4. Canonical WebCast/HID binary frame

Every WebCast DataChannel binary message and HID touch stream payload has the same
layout. All integers are network byte order (big-endian):

```text
AXTP STREAM header (16 bytes)
  streamId:uint32, seqId:uint32, cursor:uint64

touch-batch-v1 header (28 bytes)
  magic:uint16=0x5442, version:uint8=1, kind:uint8,
  flags:uint16, headerLen:uint16=28, epoch:uint32,
  canvasToken:uint32, geometryToken:uint32, eventCount:uint16,
  payloadLen:uint16, crc32:uint32

event (16 bytes, repeated eventCount times)
  contactId:uint16, phase:uint8, buttons:uint8, x:uint16, y:uint16,
  modifiers:uint16, wheel:int16, dtMs:uint16, recordFlags:uint16
```

`x/y` are normalized `0..65535` content-viewport coordinates. `crc32` covers the
28-byte batch header with its CRC field zeroed plus the event payload; it does not
cover the 16-byte STREAM header. `seqId` increases once per packet in an epoch.

Use ordered + reliable transport and no per-frame application ACK. `down`, `up` and
`cancel` are ordered and reliable; obsolete `move` records may be coalesced. A gap,
duplicate, CRC/length error, stale token, timeout or queue overflow fences input,
releases all contacts/buttons, and starts a new epoch.

## 5. NA20 and NT10 implementation contract

### NA20

- Accept the `input.openStream` binding and relay the opaque frame bytes in order.
- Preserve streamId, seqId/cursor, epoch, canvasToken, geometryToken, phase, buttons,
  wheel, reset and close semantics.
- Do not map coordinates, identify long press, convert touch to mouse, reorder records,
  or add a touch-specific ACK/capability.
- On transport error, queue overflow, generation change or disconnect, stop forwarding
  and ensure the endpoint receives reset/release before closing.
- Expose transport-open/close/error, last sequence, reset count and queue diagnostics.

### NT10

- Validate length, magic/version, CRC, stream/epoch/sequence/generation and tokens.
- Map normalized coordinates through the negotiated canvas/geometry to local desktop
  or touch resolution.
- In `touch` mode emit contact HID; in `mouse` mode emit primary/secondary/middle,
  drag, wheel and modifier reports already selected by NearCast policy.
- On reset, timeout, disconnect, sequence gap, generation change or injection error,
  emit release/cancel and never retain pressed state.
- Expose accepted sequence, gap/reset counters and HID injection errors.

## 6. WebCast sender checklist

The Tauri sender must configure the stream binding from the binary `bind` control,
accept the canonical `reset`/`close` lifecycle, fence duplicate/gap epochs, and map
frames only to the bound Windows source. The current sender test/build baseline is
`cargo check --locked` plus its Node test suite; any old little-endian 28/16 fixture
must be replaced with the big-endian vectors above.

## 7. Conformance and bring-up

Run these checks before sharing a build:

```text
AXTP: generator build, test, validate:sources, validate:protocol
NearCast: affected WebCast codec/router/native tests, boundary check, git diff --check
Tauri sender: cargo check --locked and full Node test suite
```

Hardware bring-up order is: one WebCast target (touch down/move/up) → disable and
re-enable (new epoch) → mouse long-press/right-button and drag selection → two targets
with independent gates → canvas/geometry rebuild → sequence/CRC/timeout failures →
NA20 byte-preserving relay → NT10 HID report and release verification.
