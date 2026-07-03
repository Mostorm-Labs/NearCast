# NearCast Axent Real HID Media Replacement Design

Date: 2026-07-04

Project: NearCast

Status: Supersedes the replacement strategy in
`docs/superpowers/specs/2026-07-03-nearcast-axent-phased-integration-design.md`
for the HID path. The earlier phased integration document remains useful for
background and source-provider terminology, but this document is the governing
spec for removing legacy HID from the `nearcast` target.

## 1. Goal

NearCast should use Axent as the agent foundation for AXTP HID devices. The
production HID path should move from NearCast-owned concrete runtime transport
to Axent-owned transport, session, stream, and media lease management.

The replacement is not complete until a real media data-plane is proven:

```text
AXTP HID stream -> axent::MediaFrame -> NearCast MediaCore
```

Until that path works with automated fixtures and real hardware, the legacy HID
source files may remain in the repository, but the `nearcast` target must not
claim the replacement is complete.

## 2. Repository and Branch Boundaries

The execution repository is `/Users/qing/Desktop/sources/gitee/NearCast` on the
current `codex/nearcast-clean-axtp-runtime-deps` branch. Existing dependency
boundary work on this branch is treated as prerequisite work and remains in
place.

Axent is consumed from `/Users/qing/Desktop/sources/gitee/Axent` using latest
`main` as the baseline. If Axent needs code changes for real HID media relay,
create an Axent branch such as `codex/axent-hid-media-relay`, implement the
changes there, then update NearCast's `third_party/axent` submodule pointer to
the resulting commit.

If `axtp-cpp-runtime` needs changes, make them on the runtime
`codex/clean-runtime-boundaries` branch. Runtime changes must preserve the
clean boundary: the runtime is a single-link, single-session protocol and
stream building block. It must not become a multi-device host, lease manager,
WebSocket server, or owner of production concrete transport dependencies.

## 3. Dependency Ownership

Axent owns concrete AXTP transport dependencies for the HID replacement path:
HID, WebSocket transport integration, real AXTP adapter sessions, media stream
relay, and device/session diagnostics.

NearCast no longer directly links these concrete transport targets in the
production `nearcast` target:

- `axtp_transport_hidapi`
- `axtp_transport_websocket_ix`

NearCast also stops compiling the legacy HID runtime host into the production
target. `src/hid/HidAxtpRuntimeHost.*` may stay in the repository as rollback
reference, but it is not part of the default build path once the replacement
gate is satisfied.

NearCast continues to own product-level behavior: `cast.*` control APIs,
`MediaCore`, rendering, UI, AirPlay, flow-policy presentation, and app state.
This spec does not migrate all `cast.*` control-plane responsibilities into
Axent.

## 4. Axent Media Data Plane

Axent must publish encoded media frames and metadata. It does not adapt frames
to NearCast internals.

The Axent AXTP HID adapter is responsible for:

- opening HID transport and AXTP device sessions;
- discovering real AXTP HID devices;
- opening, reading, and closing AXTP media streams;
- requesting keyframes or other stream control operations when supported;
- translating stream payloads into `axent::MediaFrame`;
- publishing frames into `AxentHost`'s per-device media relay;
- reporting disconnects, discontinuities, backpressure, and cleanup.

`axent::MediaFrame` should carry encoded payload and transport-neutral metadata:
device/session/stream ids, media kind, codec, sequence, timestamp, payload
bytes, frame flags such as keyframe/config/discontinuity/end-of-frame, and
diagnostic metadata needed for source status.

`AxentHost` remains the ownership boundary. It enforces per-device media lease
rules, owns bounded relays, and cleans up media consumers when sessions close.
The same device may have only one media consumer. Different devices may stream
concurrently.

## 5. Runtime Boundary

`axtp-cpp-runtime` may expose the minimal callback or parser surface needed for
Axent to receive stream payloads from a single AXTP session. That callback is a
protocol/session primitive, not an application source provider.

The runtime must not:

- know about `AxentHost`;
- know about NearCast `MediaCore`;
- manage multiple devices or leases;
- own daemon/client routing;
- become the production HID/WebSocket dependency owner.

Optional runtime transport targets may remain for tooling, debug, compatibility,
or transitional tests, but NearCast's production target does not link them
directly.

## 6. NearCast Source Replacement

NearCast's default HID source becomes the Axent provider once the real media
gate passes. The provider starts an embedded `axent::AxentHost` with the real
AXTP adapter enabled, acquires a media lease for the selected device, creates an
Axent media consumer, and feeds frames into NearCast.

`AxentMediaBridge` converts `axent::MediaFrame` to the input expected by
NearCast `MediaCore`. Its responsibilities are intentionally narrow:

- map media kind, codec, stream id, sequence, timestamp, and payload;
- preserve keyframe, config, discontinuity, and end-of-frame information where
  NearCast has an equivalent signal;
- translate Axent stream/session errors into NearCast source status;
- report dropped unsupported codecs or malformed frames.

`AxentMediaBridge` does not decode, render, schedule UI, or own product policy.
Those responsibilities stay in `MediaCore` and the existing NearCast app layer.

## 7. Legacy HID Removal Rule

The production `nearcast` target removes legacy HID compilation and direct
transport linking only when the full replacement gate passes:

- Axent real HID stream publishes `axent::MediaFrame` values.
- NearCast consumes those frames and feeds `MediaCore`.
- Automated fixture tests pass.
- Real hardware smoke is recorded.
- Dependency boundary tests prove NearCast no longer directly owns concrete AXTP
  transport targets.

After the gate passes, legacy HID source remains in the repository as rollback
reference but is not compiled into the default target. Rollback should happen
through git revert or an explicit restoration branch, not by keeping two HID
owners active in the same production build.

## 8. Testing and Verification

Automated tests must cover:

- Axent scripted or fixture transport: AXTP stream payloads become correct
  `axent::MediaFrame` values, including codec, sequence, timestamp, flags, and
  cleanup behavior.
- AxentHost media behavior: per-device lease exclusivity, concurrent different
  devices, relay backpressure, close behavior, and disconnect/discontinuity
  events.
- NearCast bridge behavior: `axent::MediaFrame` values enter `MediaCore` with
  correct metadata, unsupported codecs are counted/dropped, and stream errors
  update source status.
- Dependency boundaries: the production NearCast target does not compile
  `HidAxtpRuntimeHost.*`, include runtime concrete transport headers from
  production source, or link `axtp_transport_hidapi` /
  `axtp_transport_websocket_ix` directly.

Hardware smoke is also required. The smoke record must include the system,
device identity, command used, provider selection, key log lines, evidence that
frames reached `MediaCore`, and the visible casting result or media input
statistics. If local macOS cannot build the Windows app target, the plan must
separate local automated checks from Windows or hardware-machine validation.

## 9. Out of Scope

This design does not migrate the full NearCast `cast.*` protocol to Axent.
It does not remove NearCast `MediaCore`, AirPlay, UI rendering, or product
control behavior. It does not require Axent daemon media IPC; this replacement
uses embedded Axent first. It does not make `axtp-cpp-runtime` responsible for
multi-device agent behavior.
