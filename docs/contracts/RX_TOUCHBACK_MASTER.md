# Receiver master policy and sender permission

NA20/NT10 firmware requirements and interoperability examples:
[NA20_NT10_TOUCHBACK_INTEGRATION.md](NA20_NT10_TOUCHBACK_INTEGRATION.md).

The receiver loads the saved master switch at startup and defaults to off when
the preference is absent. The receiver settings page and `cast.setTouchbackMaster`
over a loopback-only control listener save the setting. Requests on a LAN
listener set the switch for the current process.

Turning it on allows eligible routes to request control for the current run.
Turning it off immediately disarms local Touch and Mouse sampling, discards
queued input and closes all route owners. Each route requires a fresh request
after startup or re-enabling the master switch. If a local save fails, the command
reports a storage error. Turning the switch off still disarms input immediately.
An outstanding native open is retained only to close a late successful owner.

The saved `presentationAutoTouchback` preference defaults to on. With the
master enabled the switch is available from Grid and Presentation. When both
switches are on the receiver stays in Presentation with automatic entry and
manual primary selection. The first share or a double-clicked sidebar preview
can request control after rendering and input readiness. Demoting a share
disarms it and closes its stream. Enabling either switch never replays an old
selection. See [the selection and consent rules](RX_TOUCHBACK_CONTROL.md).

## Control API

These are AXTP draft standard product routes registered through Axent. The
input-sample-v1 binary layout is unchanged. Discover each method/event using
`cast.getControlCapabilities`; this is an unpublished development contract.

| Method | Standard ID | Parameters | Result |
| --- | --- | --- | --- |
| `cast.getTouchbackMaster` | `0x1622` | `{}` | `{enabled,revision,runtimeInstanceId}` |
| `cast.setTouchbackMaster` | `0x1623` | `{enabled,commandId,controlVersion:1,runtimeInstanceId}` | Same complete state |

`cast.touchbackMasterChanged` (event `0x1616`) carries `{state:<complete state>}`.
Revision is a canonical unsigned decimal string, scoped to runtimeInstanceId.
Query after connect/reconnect or an unknown result. Mutations reject stale runtime
identities before side effects. Nonempty commandId is bounded to 128 bytes and
deduplicated across touchback methods for five minutes (1024 entries); changed
method/content conflicts. Retrying never repeats cleanup or opens an input owner.
Success confirms gate intent; per-target lifecycle proves cleanup completion.

The old `nearcast.*` private method names/IDs are removed. Standard
`cast.getInputMode` / `cast.setInputMode` use `0x1620` / `0x1621`. setInputMode
requires the same controlVersion/runtimeInstanceId fence and at least one of
inputMode / gestureSettings. The retired wire-mode method `0x161E` stays retired.
See the [source draft](../../third_party/axent/third_party/axtp/docs/TOUCHBACK_CONTROL_DRAFT.md).

## Supported sources and presentation

WebCast sender/platform/capture classification uses the independently replayed
[`nearcast-source` product message](WEBCAST_SOURCE_METADATA.md). Only an explicit
Windows/macOS `nearhub-cast` desktop client or Android `nearhub-cast` mobile
native client sharing `monitor` is eligible. Android declares `clientKind=mobile`;
this reserves receiver protocol support, not an implemented Android input
provider or hardware acceptance. Web,
window/tab, missing and unknown declarations remain video-only. The declaration
does not grant input permission; capability, source binding and open remain
mandatory. RX and the console show the current platform/client/capture together.
NA20 + NT10 captures a desktop display by product definition, including extended
monitors. RX sends source-relative normalized coordinates. NT10/the computer
input endpoint owns mapping into the actually captured display, never an assumed
primary monitor. VID/PID does not establish the upstream OS or physical mapping;
successful input open is still required.

Only full-screen sharing by these NearHub Cast native clients and authenticated NA20 HID
sources with a usable typed input binding can enable control. Browser window
sharing and other protocols show a desktop-only explanation. NA20 eligibility
is derived from the authenticated device inventory, never from input bytes.
NA20 eligibility uses physical USB `VID=0x0581`, `PID=0x2582` from Axent's
canonical HID inventory ID, with an online, eligible, unambiguous binding to
the presented session. USB product strings (including `Wireless transceiver
NX20`) do not determine support, and matching names cannot authorize other IDs.
Source eligibility is shown separately from input readiness: a supported NA20
awaiting its typed source must show its readiness reason, rather than the
unsupported-protocol explanation. Native capture still requires a proven input
source and successful stream open.
The default NA20 compatibility source offers native Touch only. Gesture Control
requires an explicit Mouse capability with left/right buttons and wheel; it is
disabled until those capabilities are available. A previous physical session's
blocked input owner remains visible after presentation replacement as
`INPUT_PREVIOUS_CONTEXT_CLEANUP_PENDING`, without exposing its stream ID as a
controllable context for the replacement target. AXTP adapter open failures
retain their canonical numeric status in diagnostics.

The receiver settings contain the master switch; each picture has its own
control toggle. Active control is green, preparing is yellow. Failure briefly
flashes red/yellow and shows a bounded toast, then restores the normal switch
color. Failed enables and transport loss release input. While a route is active,
body clicks do not reveal the top bar; the per-picture stop toggle remains
available. Once control ends normal top-bar interaction resumes.

## Consent flow

RX enables a route whose client advertises `LOCAL_INPUT_DISABLED` by sending an
optional `controlRequest` on the existing authenticated `nearcast-input-target`
message: `{requestId,timeoutMs:8000,cancel:false}`. No input RPC waits on the UI.
TX shows a modal confirmation and restores its minimized window. Its independent
8-second deadline rejects by default. Source advertisements include optional
`displaySurface` and `controlConsent:{requestId,status}` (`pending`, `accepted`,
`denied`, `timeout`). The normal source remains unavailable until permission and
proven desktop geometry are ready. RX correlates the exact request/target and
reports rejection/timeout. An unanswered legacy client request expires at RX.

RX withdrawal uses `cancel:true` with the same request ID. Stop sharing, target
replacement or channel loss aborts a pending TX prompt; late acceptance cannot
restore its old source. IDs are bounded and deduplicated per target/session.

TX may initiate `cast.setTouchbackEnabled` over the paired typed control session.
RX validates the authenticated peer and exact current target, grants that route
without another local dialog and opens the input stream from RX. This does not
override the receiver master switch, source restrictions or native cleanup.
TX exposes an explicit Start control action. Enabling its Allow input checkbox
while a proven desktop is already shared also requests that route on RX.

## Validation

`TouchbackControlTest`, native sampling/gesture tests, `WebCastInputPeerTest`,
`UnifiedHidTouchbackTest`, `UnifiedTouchbackMasterTest`, and
`UnifiedTouchbackMasterPeerTest` cover model and actual local AXTP/WebRTC paths.
`tests/presentation_touchback_switches.browser.mjs` uses an exported production
page (`PresentationControlsWebViewTest --dump-page <path>`) for headless DOM
validation. It does not operate the user's desktop. Physical NA20 and multi-device
interaction remain hardware acceptance work.
