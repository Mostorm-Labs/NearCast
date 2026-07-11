# Axent Push Media Subscription Design

Date: 2026-07-06

Project: Axent / NearCast

Status: Governing design for replacing the current pull relay path with a
push subscription data plane. This extends the embedded Axent HID replacement
and defines the future `axentd` media data plane.

## 1. Goal

Axent should own device transport and AXTP demux, then push media frames to
registered consumers. NearCast should register as a media subscriber instead of
polling Axent for frames.

The target data path is:

```text
NA20 HID -> Axent AXTP adapter -> media subscription fanout -> NearCast MediaCore
```

The design goal is low latency and clear ownership, not literal zero buffering.
Axent should use bounded latest delivery: tiny per-subscriber buffers, explicit
drop policy, and keyframe-aware video recovery. Slow consumers must not block
the AXTP pump or other consumers.

## 2. Current Problem

The current embedded path is observable and can open the device, but it has more
handoff points than necessary:

```text
AxtpAdapter session_pump_
  -> pending_media_frames
  -> AxentHost publish_media_frame_for_device
  -> MediaStreamRelay queue
  -> EmbeddedAxentSource MediaLoop polling
  -> AxentMediaBridge
  -> MediaCore
```

This is safe for validation, but it adds:

- at least one temporary pending queue;
- a bounded relay queue that can become a latency pool;
- a NearCast polling loop;
- extra cross-thread wakeups before MediaCore sees the frame.

The replacement should preserve the useful ownership boundaries while removing
avoidable polling and queue depth.

## 3. Non-Goals

- Do not make Axent Windows-only. All subscription APIs must be platform
  neutral.
- Do not move NearCast `MediaCore`, renderer, overlay UI, or `cast.*` product
  control into Axent.
- Do not promise absolute zero copy or zero buffering.
- Do not allow a slow subscriber to backpressure HID reading or AXTP parsing.
- Do not silently switch NearCast to `axentd`; daemon mode remains explicit
  until the daemon media protocol is proven.

## 4. Ownership Model

Axent owns:

- HID/AXTP concrete transport;
- device discovery and selector matching;
- media lease ownership;
- AXTP stream demux;
- media subscription registration;
- subscriber fanout, drop policy, and diagnostics;
- daemon shared-device arbitration in future `axentd` mode.

NearCast owns:

- choosing embedded or daemon provider;
- source lifecycle and privacy arbitration;
- `cast.*` ControlPlane compatibility;
- MediaCore, render policy, window/overlay, and audio;
- product/debug log policy.

## 5. Subscription API

Embedded Axent should expose an in-process subscription API:

```cpp
namespace axent {

enum class MediaDeliveryMode {
    LatestDecodable,
    Realtime,
    LosslessBounded,
};

enum class MediaSubscriptionDispatch {
    Direct,
    AsyncQueued,
};

struct MediaSubscriptionOptions {
    MediaDeliveryMode delivery_mode = MediaDeliveryMode::LatestDecodable;
    MediaSubscriptionDispatch dispatch = MediaSubscriptionDispatch::Direct;
    std::size_t max_frames = 2;
    std::size_t max_bytes = 2 * 1024 * 1024;
};

struct MediaDeliveryStats {
    std::uint64_t received_frames = 0;
    std::uint64_t delivered_frames = 0;
    std::uint64_t dropped_frames = 0;
    std::uint64_t dropped_bytes = 0;
    std::uint64_t slow_callbacks = 0;
    std::size_t queued_frames = 0;
    std::size_t queued_bytes = 0;
};

class IMediaFrameSink {
public:
    virtual ~IMediaFrameSink() = default;
    virtual void on_media_frame(MediaFrame frame) = 0;
    virtual void on_media_event(MediaEvent event) = 0;
};

class MediaSubscription {
public:
    virtual ~MediaSubscription() = default;
    virtual void cancel() = 0;
    virtual MediaDeliveryStats stats() const = 0;
};

class AxentHost {
public:
    MediaSubscriptionPtr subscribe_media(const std::string& session_id,
                                         std::shared_ptr<IMediaFrameSink> sink,
                                         MediaSubscriptionOptions options = {});
};

}
```

`Direct` dispatch calls `on_media_frame` on the publisher path after Axent host
locks have been released. `AsyncQueued` preserves the per-subscription worker
and bounded queue behavior for compatibility and diagnostics. In both modes the
sink must not decode, render, block on UI, or perform long synchronous work.

NearCast should implement a sink that converts frames through `AxentMediaBridge`
and immediately pushes them into `MediaCore`, or into a tiny NearCast-side
mailbox if it needs to cross into a MediaCore-owned thread.

## 6. Delivery Semantics

Axent should support three delivery policies:

| Mode | Meaning | Intended Use |
|---|---|---|
| `LatestDecodable` | keep the newest decodable video boundary and tiny audio continuity window | NearCast live display |
| `Realtime` | drop old frames aggressively, tolerate decoder rebases | ultra-low-latency preview |
| `LosslessBounded` | preserve order until bounded limits force drop/disconnect | diagnostics or capture tools |

The default for NearCast should be `LatestDecodable`.

Video delivery must be keyframe-aware:

- do not treat an arbitrary latest P-frame as decodable;
- after dropping video deltas, mark discontinuity and wait for a keyframe or
  request one when supported;
- preserve codec/config frames needed to restart decode.

Audio delivery must be continuity-aware:

- keep only a tiny jitter/continuity window;
- drop old audio rather than delaying video indefinitely;
- emit discontinuity when audio gaps are introduced.

## 7. Threading Model

Target embedded threading:

```text
[T] HID read thread
  -> [T] Axent session_pump_ / AxtpClient::poll
  -> Axent subscription fanout
  -> NearCast sink tiny mailbox or direct MediaCore push
  -> [T] MediaCore worker
  -> [T] Renderer window thread
```

Rules:

- AXTP pump must never wait for NearCast rendering.
- Direct subscription callbacks must be short and only push into NearCast's
  media handoff.
- AsyncQueued per-subscriber buffering must be bounded and observable.
- Fanout should copy or move frame payloads according to subscriber count. A
  future shared buffer can reduce copies, but ownership clarity comes first.
- Disconnect, stop, and unplug events must cancel subscriptions and wake any
  waiting consumer.

## 8. Embedded Implementation Plan

Phase 1 keeps the current relay for fallback but adds push subscriptions:

```text
AxtpAdapter::handle_stream_payload
  -> AxentHost::publish_media_frame_for_device
  -> MediaSubscriptionFanout::publish
  -> NearCast IMediaFrameSink::on_media_frame
```

NearCast `EmbeddedAxentSource` should:

- acquire a media lease;
- create a direct push subscription with `LatestDecodable`;
- remove the normal dependency on `MediaConsumer::read` polling;
- keep existing relay stats visible during transition;
- expose subscription delivery stats and dispatch mode in `FlowControlState`
  and overlay.

After hardware validation, remove the polling relay from the product path or
leave it only as compatibility/test fallback.

## 9. Daemon Mode Design

`axentd` should expose equivalent subscription semantics over an explicit daemon
provider. A future `DaemonAxentSource` should not be a hidden fallback.

Protocol shape:

```text
nearcast -> axentd: acquireMediaLease(deviceId, clientId, policy)
nearcast -> axentd: subscribeMedia(sessionId, streams, deliveryMode)
axentd -> nearcast: media.streamOpened
axentd -> nearcast: media.frame
axentd -> nearcast: media.dropNotice
axentd -> nearcast: media.streamClosed
nearcast -> axentd: releaseMediaLease(sessionId)
```

For same-machine high-rate video, `axentd` should eventually support a local
shared-memory ring or equivalent binary data plane. WebSocket JSON is suitable
for control and diagnostics, not as the final high-rate media format.

Daemon delivery rules mirror embedded rules:

- daemon owns HID device;
- each subscriber has bounded state;
- slow subscribers do not block device read or other subscribers;
- latest-decoding policy is keyframe-aware;
- lease ownership and subscriber cleanup are explicit.

## 10. Diagnostics

Axent should report metrics by stage:

- transport: open, read/write reports, bytes, errors, timeouts, last event;
- AXTP stream: video/audio chunks, bytes, sequence gaps, unknown streams;
- fanout: subscribers, queued frames/bytes per subscriber, drops, keyframe
  rebases, slow callback count;
- NearCast sink: received, bridged, dropped unsupported kind/codec, MediaCore
  accepted;
- MediaCore/render: queue latency, drops, resyncs, last present age.

NearCast should continue exposing these through:

- `cast.getFlowControlState`;
- stats overlay;
- product/debug runtime logs.

## 11. Migration Gates

Gate 1: embedded push subscription compiles and passes tests.

- Completed on 2026-07-06.
- Mock/scripted Axent stream frames reach a test sink without polling.
- Slow sink causes bounded drops, not AXTP pump blockage.
- Existing relay/pull behavior remains available as fallback during transition.

Gate 2: NA20 connection smoke.

- Previous smoke reached `transportOpen=true` with no read/write errors.
- New push subscription diagnostics are visible in `FlowControlState` and the
  overlay/log path.
- Remaining check: rerun NA20 smoke after this change and confirm
  `deliveryMode="push"` while no sender is active.

Gate 3: real sender stream.

- `fanoutDeliveredFrames`, `bridgeVideoFrames`, `consumedFrames`, and
  `mediaCoreVideoReceived` increase.
- Healthy stream keeps fanout/relay queues near zero.
- Product/debug logs can attribute stalls to transport, fanout, bridge,
  MediaCore, or renderer.

Gate 4: daemon provider.

- `embedded` and `daemon` are selectable explicitly.
- NearCast and NearSync can both connect to `axentd` without competing for HID.
- Same-device multi-client behavior is documented and tested.

## 12. Design Decision

The project should move toward push subscriptions. The current relay/polling
path is acceptable as a validation bridge, but not as the final low-latency
architecture.

The final product direction is:

```text
Axent owns device and stream demux.
Consumers register subscriptions.
Axent pushes latest decodable media with bounded per-subscriber buffering.
NearCast remains responsible for render policy and user-facing control.
```
