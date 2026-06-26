# HID Transport and Rendering Capability Notes

This document records the current NearCast HID/AXTP transport and rendering guarantees.
It is meant to answer whether the current main repository and submodules can adapt to
different HID report sizes, different source frame rates, and production diagnostics.

Last reviewed: 2026-06-27.

## Current Submodule Baseline

- `third_party/axtp-cpp-runtime`: `d75703fff73c1952750f5c499ecf25a3eda34b1b`
- `third_party/uxplay`: `5adbd94883c3256b77d8e250d356e3eefc7a13b3`

## 1. HID Report Size Adaptation

Status: **satisfied for current HID/AXTP transport design**.

NearCast passes `inputReportSize=0` and `outputReportSize=0` by default, which means
auto mode. The HID transport reads the HID descriptor through `HidD_GetPreparsedData`
and `HidP_GetCaps`, then fills:

- `inputReportSize`
- `outputReportSize`
- `featureReportSize`

When the device opens successfully, `HidTransport::open()` copies the probed input and
output report sizes into active transport options and grows `readBufferSize` when needed.
NearCast logs the negotiated values:

```text
HID AXTP report size negotiated reason=initial inputReportSize=4097 outputReportSize=256 readBufferSize=4097 preferredFrameSize=255
```

The HID receive path strips the report ID and passes the remaining payload bytes into
AXTP as a byte stream. The AXTP `FrameDecoder` buffers arbitrary incoming bytes and
parses complete frames, so AXTP frame boundaries do not need to match HID report
boundaries. One HID report can contain partial frame data, exactly one frame, or bytes
that contribute to multiple frames over time.

The AXTP message layer also supports message fragmentation/reassembly:

- outbound `MessageFragmenter` uses the transport `preferredFrameSize`
- inbound `MessageReassembler` reassembles multi-frame AXTP messages
- `AxtpCore::configure()` applies `TransportProfile::preferredFrameSize`

Important boundary:

- AXTP frame count is currently `uint8_t`, so one AXTP message can span at most 255 AXTP frames.
- This is enough for current media/control paths because video is sent as stream chunks/access units, not as one unbounded monolithic RPC object.

Practical conclusion:

- 1024-byte, 4096-byte, and other descriptor-advertised HID input report sizes are supported.
- The receiver does not need fixed 1024 assumptions for HID reads.
- If a future sender changes the HID descriptor, NearCast should adapt at the next HID open/reopen.

## 2. Source Frame Rate and Render Frame Rate Adaptation

Status: **mostly satisfied for current HID video receive/render path**.

NearCast accepts video stream chunks using the stream cursor carried by AXTP media
payloads. The source frame cadence is not hardcoded to 25fps or 30fps in the receive
path. MediaCore maps the first video cursor to a local clock and schedules delivery
based on subsequent cursor deltas.

Current behavior:

- MediaCore receives and queues all incoming video frames within queue limits.
- H264 access units are inspected for SPS/PPS/IDR and keyframe state.
- The renderer decodes incoming H264 access units.
- Actual presentation is capped by `maxVideoPresentFps`, defaulting to `25` for HID.
- The presentation limiter runs after decode, before present.
- The limiter uses decoded output sample time, not the original lambda-captured input cursor.
- Keyframes/IDR frames are tracked by media cursor and are allowed through the present limiter.

This means the source can upload at 25fps, 30fps, or another cadence and NearCast can
still decode the incoming frames while choosing a lower render cadence, defaulting to 25fps.
Recent real-device measurements showed:

```text
input/access-unit fps ~= 30.95
decoded fps          ~= 30.95
present fps          ~= 24.999
```

I-frame protection:

- MediaCore queue overflow and late-drop prefer dropping non-keyframes.
- If MediaCore reaches a keyframe when no non-keyframe can be dropped, it rebases timing instead of blindly dropping that keyframe.
- The renderer present limiter treats keyframes as presentable even when normal non-keyframes would be skipped by the FPS cap.

Runtime control:

- The HID render cap defaults to `maxVideoPresentFps = 25`.
- `--fps-cap <0..240>` or `--hid-fps-cap <0..240>` can set the startup cap.
- `cast.setRenderFps` can change the cap dynamically at runtime for HID.
- `fps=0` means uncapped; accepted range is `0..240`.
- Changing the cap updates the active renderer and resets the present limiter, without reopening the HID session, decoder, or window.
- The receiver estimates/display input FPS in the stats overlay, but does not yet expose a production control-plane field with a computed `inputFps` / `renderFps`.

Practical conclusion:

- Receiving mixed source frame rates is supported.
- Rendering at a product-defined cap is supported.
- The default cap is 25fps for HID, can be set at startup through `--fps-cap`, and can be changed through `cast.setRenderFps`.
- I-frames are protected in both queue scheduling and render FPS limiting paths.

## 3. Product Diagnostics for Slow or Abnormal Stages

Status: **partially satisfied**.

The current product build writes useful diagnostics for several stages without requiring
debug mode.

Covered in product logs:

- HID open options and negotiated report sizes.
- HID read throughput:
  - `hidReadRps`
  - `hidReadBps`
  - `hidAcceptedRps`
  - `hidQueued`
  - dropped report-id rate
  - read/write error rate
  - timeout rate
- AXTP media stream throughput:
  - `axtpVideoChunks/s`
  - `axtpVideoBps`
  - `axtpAudioChunks/s`
  - `seqGaps/s`
  - `unknownChunks/s`
- MediaCore queue and timing state:
  - received/delivered video/audio counts
  - queue and late drops
  - H264 resync count
  - late keyframe rebase count
  - keyframe count
  - last/max keyframe interval
  - last/max keyframe bytes
  - slow delivery count
  - last/max video delivery time
  - queue frames/bytes
  - max queue frames/bytes
  - last video/audio age
  - optional A/V cursor delta
- Auto keyframe request result counters.

The same MediaCore diagnostics are exposed through `cast.getFlowControlState`, including
queue drops, late drops, resyncs, keyframe stats, delivery timings, stream chunk counts,
sequence gaps, and unknown chunks.

Covered visually:

- HID render window has a lightweight stats overlay.
- Debug mode shows it by default.
- Product mode hides it by default.
- Product/debug can toggle it with 8 clicks in the top-left hot zone.
- It displays present/input/decode FPS, frame count, skipped-present count, resolution,
  keyframe count, keyframe size, and keyframe interval.

Current gaps:

- Renderer decode FPS / present FPS / present skipped count are not written to product logs unless the visual stats overlay is enabled by hot corner.
- Renderer-level present stalls are not currently logged as product periodic diagnostics.
- `cast.getFlowControlState` currently returns `targetRenderFps`, but still returns `inputFps` and `renderFps` as `null`, even though the renderer can compute visual overlay FPS values.
- Product logs do not yet include a single unified low-frequency line that separates:
  - HID transport slow
  - AXTP stream/sequence abnormal
  - MediaCore queue/late scheduling slow
  - decoder slow
  - present/render slow

Recommended next implementation:

1. Add a renderer stats snapshot API on `MediaRenderHost`, covering:
   - input access-unit FPS
   - decoded FPS
   - presented FPS
   - present skipped by FPS cap
   - target render FPS
   - first/last present timestamps
   - optional max present call duration
2. Store these counters independently from the visual stats overlay so product logs and
   control-plane snapshots do not depend on the overlay being visible.
3. Extend `HID runtime stats:` with renderer stats at low frequency.
4. Populate the remaining `cast.getFlowControlState` renderer FPS fields:
   - `inputFps`
   - `renderFps`
   - possibly `presentSkippedFrames`
5. Add threshold logs for renderer/decoder anomalies:
   - decode output unavailable for too long while input continues
   - present call exceeds threshold
   - present FPS below target for a sustained window while input FPS is healthy

## Summary

The current version already satisfies HID report-size adaptation, AXTP byte/frame/message
reassembly, receive-side frame-rate flexibility, runtime HID render FPS capping, and
I-frame protection in the main queue/present paths.

The main remaining work is **production-grade renderer-stage observability**: moving the
new renderer FPS/present statistics from visual-only overlay state into product logs and
the control plane.
