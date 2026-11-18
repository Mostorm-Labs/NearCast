# Unified per-view controls

The public top-left entry switches Grid Mode / Presentation Mode. The original
settings panel is available only with `--internal-debug`; WS controls remain
available independently. See [the layout selector and WS audit](../implementation/RX_LAYOUT_SELECTOR_AND_WS_CONTROLS.md).

Remote control has a separate tab in the internal receiver settings. It shares its typed
input state cards with the ControlPlane debugger; local permission, requested
control and actual input remain separate. See the
[RX control contract](../contracts/RX_TOUCHBACK_CONTROL.md) for all lifecycle,
cleanup, acknowledgement and capability rules.

First version: NearCast-owned WebView2 UI over native D3D11 video. It does not
decode, copy or render video in HTML, nor own audio policy or protocol sessions.

- Each applied presentation region has a right-side, vertically centered toolbar:
  expand/restore, remote control, audio enable/mute, then stop casting. It follows the applied layout, not a
  second geometry strategy. Window letterboxing and DPI are accounted for.
- Mouse movement into a region and a touch/pen tap reveal its toolbar. A reveal
  tap is consumed and never becomes mute/stop. Controls fade after inactivity;
  interaction/focus holds them open. Empty regions have no controls.
- The speaker shows backend enable intent; selected but not ready audio is
  distinguished from a playing input. Selection is not proof of audible sound.
  Exclusive/mix and automatic/manual remain independent existing policies.
- Actions carry exact session generation, slot binding generation and runtime
  lifecycle. Stale, unknown and malformed commands fail closed. HTML sends an
  explicit desired enable value, never a blind global toggle. The backend owns
  acknowledgement and state; repeated pending clicks are disabled.
- Stop removes only the targeted presentation and requests its actual owner to
  disconnect using the existing HID/AirPlay retention dispatcher. It never closes
  the shared output, hides only a rectangle, or disconnects a newly reused slot.

## HID sender restart after withdrawal

For the mixed host, HID withdrawal closes the semantic presentation and both
decode/output branches, but retains a bounded Axent lifecycle subscription on
the existing receiver lease. This parked observer has no presentation slot;
frames are dropped before bridge/decode submission. This is intentional: releasing
the last lease would close the NA20 transport and hide NT10 unplug/replug events.
AirPlay still disconnects the exact sending session at its protocol owner.

A matching video `SourceRecovery` Closed followed by a fresh Opened is required
to create a new presentation generation. Normal polling, old frames, audio-only
events, parameter/session recovery and same-generation replay do not re-admit.
The existing MediaReady/keyframe admission, shared FIFO, layout and audio policy
then apply normally. Receiver removal, ambiguity/eligibility loss or host shutdown
releases the parked lease. Standalone providers retain release-on-retire by default.

This replaces the mixed host's former receiver-online-generation-only suppression:
NT10 can be unplugged/replugged while NA20 remains online. Diagnostics distinguish
active/parked projections, accepted UI actions and UI-stop versus capacity retention.

The explicit Unified receiver enables WebView controls on product output by
default; `--controls none` preserves sink-owned-window operation. Synthetic tests
default to none. `--controls webview` explicitly exercises the host. This is not
ordinary App/ControlPlane migration or a product-default profile promotion.
WebView failure is reported explicitly, not silently replaced with a fake UI.

## Withdrawal and shutdown ordering

Each frame removes controls for absent exact bindings, including held/pending
controls. Detached browser nodes cannot issue commands or holds, and late
acknowledgements cannot recreate them. The native host checks the latest frame
binding before queuing a command and prunes queued commands on withdrawal;
the runtime still atomically validates generation/lifecycle before mutation.
A surviving view keeps its own controls and follows its applied layout.

Before blocking protocol/provider/media teardown, call `BeginShutdown()`.
This is a synchronous, one-way interaction seal: discard pending commands and
acknowledgements, clear native hit regions, hide the WebView and presentation
window, and reject later frame/reveal updates. It is idempotent and is also
used on window close and WebView failure. It does **not** destroy the video
HWND; stop the media graph before `Stop()` destroys that borrowed window.
The bounded receiver emits `presentation-stopping` before owner teardown so
the planned test boundary can be distinguished from a user stop or failure.

Static video, missing audio, or a long interval without media is not a source
disconnect signal. Withdrawal follows actual runtime/protocol lifecycle only.

First-version non-goals: per-source gain sliders, policy selectors/persistence,
remote HTML, WebCast and modification of the old UxPlay global native window.
Physical touch, DPI/fullscreen and mixed-device experience need user validation
after engineering tests; synthetic signal progress is not listening acceptance.

Implementation references: [GstVideoOverlay host window contract](https://gstreamer.freedesktop.org/documentation/video/gstvideooverlay.html)
and [WebView2 local content](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/working-with-local-content).
The tested WebView runtime presents the first NavigateToString request as a data
URI; only that first non-user, non-redirect inline navigation is allowed. The
resulting page-message origin must still be `about:blank`. The host explicitly
enables controller visibility; a loaded/running DOM alone is not display proof.

See [audio policies](PRESENTATION_AUDIO_POLICIES.md) and
[layout modes](PRESENTATION_LAYOUT_MODES.md).
