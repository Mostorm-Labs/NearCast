# NearCast WebCast Touchback Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add the WebCast receiver-side touchback codec, per-peer fencing, and presentation-to-sender DataChannel path while preserving existing WebCast media and AirPlay behavior.

**Architecture:** AXTP owns the canonical touchback schema and codec contract; NearCast owns WebCast peer/session binding, coordinate mapping, lifecycle fencing, and the touchback sink. The existing authenticated per-peer `control` DataChannel carries JSON signaling and binary touchback frames.

**Tech Stack:** C++17, nlohmann::json, existing GStreamer/WebRTC helper, NearCast presentation runtime, existing WebCast test conventions.

**Spec:** `docs/superpowers/specs/2026-10-30-nearcast-webcast-touchback-design.md`

## Global Constraints

- Keep NearCast -> Axent -> cpp-runtime dependency direction; do not include cpp-runtime generated headers or invent AXTP wire IDs.
- Header is 28 bytes little-endian; base record is 16 bytes; record sequence is `header.sequence + record index`; CRC covers header with zeroed CRC plus payload.
- Capability/bind/reset/reset-ack/ack/batch share the authenticated per-peer `control` DataChannel; WebSocket remains existing WebCast signaling only.
- AirPlay never advertises or sends touchback; unsupported targets return `not_supported`.
- Each peer uses `PeerKey{id,generation}` and provider `SessionKey`; stale generations, slot reuse, channel close, layout settling, hidden window, and shutdown fence the owner and clear active contacts.
- Existing media timing, audio policy, retention, signaling authentication, reconnect, and capacity semantics remain unchanged.

## Review Focus

- Malformed/oversized frames are rejected before allocation or state mutation — codec tests cover declared lengths, CRC and batch limits.
- Duplicate, gap, and epoch-changing sequences never inject stale contacts — routing tests cover repeat/gap/reset and reset-ack gating.
- Slot reuse after retirement rejects late frames — isolation tests cover A retirement followed by B using the same slot.
- JSON signaling and binary frames never cross-parse — channel tests cover text/binary dispatch and unknown magic/version.
- AirPlay and unsupported capabilities never send or accept frames — capability tests cover `not_supported` and no outbound binary effect.

### Task 1: Touchback binary codec fixture

**Files:** Create `src/webcast/TouchbackCodec.h/.cpp` and `tests/webcast_touchback_codec_test.cpp`; modify `CMakeLists.txt` using existing WebCast test conventions.

**Interfaces:** `TouchbackFrameKind`, `TouchbackPhase`, `TouchbackRecord` with the 16-byte fields from the spec, `TouchbackFrame`, `EncodeTouchbackFrame(frame,maxBytes,maxRecords)`, and `DecodeTouchbackFrame(bytes,maxBytes,maxRecords)` returning an optional frame. Use the project’s C++17 span compatibility if needed.

- [ ] Write failing tests for exact 28/16 layout, little-endian fields, sequence interpretation, CRC, malformed lengths, unknown kind/version, and limits.
- [ ] Run the focused codec test and confirm failure.
- [ ] Implement checked arithmetic, no allocation from untrusted declared lengths, and CRC validation before records are constructed.
- [ ] Run codec tests and confirm pass.
- [ ] Commit `feat: add touchback binary codec fixture`.

### Task 2: WebRTC binary DataChannel seam

**Files:** Modify `src/webcast/GstWebRtcReceiver.h/.cpp`, `WebCastSignaling.h/.cpp`, and `WebCastUnifiedHost.h/.cpp`; add `tests/webcast_touchback_channel_test.cpp`.

**Interfaces:** Add `RtcEventKind::BinaryData` and binary payload storage, `GstWebRtcReceiver::SendData(const std::vector<uint8_t>&)` while retaining text, `EffectKind::BinaryDataSend`, and `WebCastUnifiedHost::SendTouchback(const PeerKey&,const TouchbackFrame&)`.

- [ ] Add failing tests for text/binary dispatch, unknown binary rejection, per-peer binary send, and channel-close fencing.
- [ ] Run focused channel tests and confirm failure.
- [ ] Extend callbacks to copy binary payloads into the poll queue; keep codec parsing outside callbacks; add binary send effect without changing JSON signaling.
- [ ] Route encoded frames only through the current authenticated peer channel.
- [ ] Run WebCast signaling/native tests and confirm pass.
- [ ] Commit `feat: add webcast touchback datachannel seam`.

### Task 3: Per-peer bind, sequence, reset, and coordinate routing

**Files:** Create `src/webcast/WebCastTouchbackRouter.h/.cpp`; modify `WebCastUnifiedHost.h/.cpp` and the existing presentation input seam; add `tests/webcast_touchback_router_test.cpp`.

**Interfaces:** `TouchbackBinding`, `WebCastTouchbackRouter::Bind`, `Fence`, `Accept`, `BuildReset`, and result values `accepted/applied/stale/busy/not_supported/invalid_state`. The host owns one router and maps every presented WebCast provider session to exactly one binding.

- [ ] Add failing tests for exact generation/token checks, duplicate/gap sequence, reset-ack gating, active-contact clear, coordinate clamp/transform, and A/B slot isolation.
- [ ] Run focused router tests and confirm failure.
- [ ] Implement the serial owner-lane router; authenticated peer and current binding are the only identity authorities.
- [ ] Add coordinate transform from presentation client coordinates to normalized content coordinates with orientation/mirror and layout/visibility gating.
- [ ] Fence/reset on provider close, retention stop, channel close, reconnect, and host shutdown.
- [ ] Run router and existing WebCast tests and confirm pass.
- [ ] Commit `feat: fence webcast touchback per presentation`.

### Task 4: AXTP/Axent boundary fixture and capability policy

**Files:** Create `src/webcast/TouchbackCapabilities.h/.cpp`; modify `src/control/UnifiedControlService.*` only if existing contracts permit an explicit unsupported/fixture projection; add `tests/webcast_touchback_capability_test.cpp`.

**Interfaces:** `TouchbackCapabilitySnapshot` reports version/profile/limits and `supportsProtocol("webcast")`; AirPlay returns no capability; no numeric AXTP IDs are added in NearCast.

- [ ] Add failing tests for WebCast support, AirPlay rejection, unknown version/profile, and bounded limits.
- [ ] Run focused capability tests and confirm failure.
- [ ] Implement product-level policy without exposing runtime-generated IDs or moving policy into Axent Core.
- [ ] Run capability and control-plane tests and confirm pass.
- [ ] Commit `feat: expose webcast touchback capability policy`.

### Task 5: Verification and handoff

**Files:** Update `docs/implementation/WEBCAST_UNIFIED_INTEGRATION.md` with implementation status and test entry points after code passes.

- [ ] Run affected Windows WebCast target/tests.
- [ ] Run AXTP boundary check.
- [ ] Run `git diff --check`.
- [ ] Run clean recursive checkout validation.
- [ ] Review `git diff` for accidental product-policy or runtime-header leakage.
- [ ] Send receiver contract, changed files, and test commands to the Tauri sender session.
