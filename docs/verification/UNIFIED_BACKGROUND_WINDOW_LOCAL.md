# Unified background window and WebView controls

User-authorized UI change, on top of the local P0/P1/defaults branch. This is
NearCast product presentation policy; Axent, cpp-runtime and wire IDs are unchanged.

## Window lifecycle

- Create the borrowed native video window hidden at startup; receive and control
  services remain available. No tray icon, tray menu, or tray registration.
- A new presented session/generation or a new pending AirPlay password challenge
  shows the window. Idle pairing-code availability alone does not show it.
- Last presentation/authentication withdrawal hides it. Private pairing codes
  remain current and can be viewed by explicitly raising the idle window.
- Close hides, without sealing interactions, destroying the media HWND, stopping
  a source, or exiting the process. Minimize also preserves receiving/media.
- Repeated updates of the same activity do not undo close/minimize. Closing while
  an admission update is queued consumes that projection before hiding it.
- A later new activity or explicit control-plane raise can show/restore it.
  Final receiver shutdown still uses explicit lifecycle management; Windows
  session ending and the native exit command retain ordered interaction seal,
  media stop and borrowed-window destruction. No implicit settings save.

## Window surface

Remove the actual native caption style after creation, since Windows adds it to
non-popup overlapped windows. Keep resizing/minimize/maximize system styles, but
use the full client area and explicit resize hit testing. Maximize uses monitor
work area; F11 uses monitor bounds and restores the prior maximized/normal state.
The media HWND remains the same. Existing process-wide PerMonitorV2 remains.

The inline transparent WebView page supplies a top bar with right-aligned
minimize, maximize/restore and close controls. Mouse movement/click and touch
reveal it; hover/focus holds it; idle fades it after 3 seconds. Native clip regions
include it only while visible/fading. Hidden DOM controls are inert and late
clicks cannot become media commands. Buttons activate once through click, not
through both pointerup and click. Window actions use an allowlisted private
bridge independent of exact per-route audio/stop commands.

Reserve 56 DIP above the persistent code banner. Banner lifetime is independent
of either toolbar's fade, and real passwords/codes never enter ordinary evidence.
Incoming request wake identities contain candidate/challenge identity, not codes.

## Control plane

Existing `cast.setWindowState`, `{ "alwaysOnTop": true }`, shows a hidden window,
restores minimization, and requests foreground/one-time front placement. It
retains maximized/fullscreen state and does not restart media. It ends non-topmost,
matching the existing NearCast raise-once behavior. Foreground keyboard focus is
subject to Windows rules. False is a no-op; mode/fullscreen/bounds mutations are
not supported by this implementation and are explicitly rejected.

`CastWindowState.mode` retains the adopted normal/fullscreen enum; fullscreen is
an explicit UI state, not inferred from absent native caption. All APIs go through
Axent's existing routes and schema validation. No dependency or protocol changes.

## Verification

Affected targets: nearcast, AirPlayUnifiedReceiver, PresentationControlsTest,
PresentationControlsWebViewTest, PresentationNativeViewportTest,
UnifiedControlServiceTest, UnifiedControlHostIntegrationTest and
UnifiedReceiverUntilClosedFlowTest. The owned-process App smoke exits via the
explicit native lifetime command; WM_CLOSE is intentionally no longer shutdown.

Native/WebView tests cover background startup, incoming password/media wake,
queued admission versus close, repeated-update suppression, minimize/restore,
last-source hide, idle control raise, native caption removal, maximize/fullscreen,
fade hit regions, independent persistent banner, touch/click bridge, no duplicate
window commands, stale actions and ordered teardown. Host integration calls the
actual AXTP WebSocket endpoint and verifies no media/runtime restart.

Detailed command/results and synthetic WebView-only preview are retained under
`C:/Users/NearHub/.codex/local-dev/nearcast-background-ui-20261020/evidence`.
Existing intermittent WebView/banner evidence and physical AV concerns are not
erased by these tests. Physical touch and actual AirPlay/WebCast/HID user acceptance
remain distinct from synthetic input/native rendering checks. No desktop capture,
user receiver operation, private identity copy, or automatic observation restart.
