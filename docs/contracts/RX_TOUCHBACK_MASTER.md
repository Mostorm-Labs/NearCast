# Receiver master policy and sender permission

The receiver master switch defaults to enabled for the current process. It does
not grant any route control. Turning it off immediately disarms local Touch and
Mouse sampling, discards queued input and closes all route owners. Re-enabling
it requires a new route request; no held contact or previous enable is replayed.
An outstanding native open is retained only to close a late successful owner.

## Control API

These are NearCast private product routes registered through Axent, outside the
frozen R2 schema. Query them through the receiver's existing AXTP control endpoint.
Discover their availability using `cast.getControlCapabilities.methods`.

| Method | Private ID | Parameters | Result |
| --- | --- | --- | --- |
| `nearcast.getTouchbackMaster` | `0x7F32` | `{}` | `{enabled,revision}` |
| `nearcast.setTouchbackMaster` | `0x7F33` | `{enabled:boolean,commandId:string}` | `{enabled,revision}` |

Revision is an unsigned decimal string. Commands are bounded and idempotent;
reusing a command ID with different content fails. The master is process-local,
and querying it works without an active share. Query again after reconnecting.
Existing `cast.getTouchbackState` and `cast.setTouchbackEnabled` retain their
target/generation fences and describe each route independently.

## Supported sources and presentation

Only desktop sharing by the NearHub Cast client and authenticated NA20 HID
sources with a usable typed input binding can enable control. Browser window
sharing and other protocols show a desktop-only explanation. NA20 eligibility
is derived from the authenticated device inventory, never from input bytes.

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
