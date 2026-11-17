# Unified overlay interaction

The product UI owns these rules. They do not change AXTP, source admission,
media/layout ownership, audio policy or protocol retry behavior.

- The top strip is a flat, rectangular 56-DIP band. WebCast information is
  centered in the complete client width, with symmetric 116-DIP gutters that
  reserve room for the minimize and fullscreen/restore buttons on the right.
  The window close button remains absent.
- The strip, source buttons and WebCast waiting guide use English copy only.
  The AirPlay label is exactly `AirPlay` in both the strip and the independent
  password popup. Pending credentials still replace WebCast content; they
  never enter ordinary state, telemetry or HWND titles.
- The WebCast waiting guide has square corners in both full and compact forms.
  Its HTML rectangle now matches its native clipping rectangle, avoiding a
  dark backing exposed through rounded cutouts. It tells the sender to choose
  a screen or window to share.
- Four seconds of inactivity hides the WebCast/title strip; source controls
  retain their three-second idle interval. A new valid AirPlay password request
  has an independent eight-second title-strip lease, withdrawn immediately on
  authentication completion/cancel. Repeating the same frame does not renew it.
  Hover and focus
  events are activity pulses, not indefinite holds. Pointer/focus release
  does not renew a deadline, including focusout caused by hiding an inert DOM
  subtree. Repeated notifications at the same pointer position do not count as
  motion. Keyboard input, a fresh press or genuine movement can renew display.
- A media or pre-share admission opens the background receiver but does not
  reveal WebCast information. Before showing the HWND, the host baselines the
  physical cursor to avoid treating a synthesized mouse event as user input.
  Explicit control-plane raise and a new authentication request can reveal the
  strip for their respective bounded intervals. The separate password popup follows the
  private authentication lifetime while the main window is hidden/minimized.
- Pressing and moving in the title area immediately drags the window. There
  is no hold duration or distance threshold. The code area participates too;
  the rightmost window buttons and normal resize borders are excluded.
  The first movement restores fullscreen/maximized bounds under the physical
  pointer anchor; a stationary tap only reveals controls without restoring.

The visible chrome uses an owned, non-activating WebView popup with separate,
physically bounded native backdrops for the title, settings panel and toast.
These compositor surfaces blur live native video without blurring the rest of
the picture. They do not capture the desktop or duplicate the media path.
See [the compositor contract](../implementation/RX_CHROME_COMPOSITOR_20261117.md).

UI-thread native caption inputs cover the visible chrome and, independently,
the video when the chrome fades. Their layered alpha is 1/255 (zero alpha would
disable hit testing), so they add no opaque rectangle. Both use the same native
drag handler. The WebView clip is removed after its existing fade; gestures do not depend on a
DOM timer, cross-process pointer capture or GStreamer's internal child input.
Mouse capture and native pointer capture use the same physical-pixel move
path. Only the primary touch/pen contact starts a gesture; capture loss,
cancellation, hide, deactivation and shutdown end it. No AXTP/media operation
is emitted by dragging. The two window buttons remain owned by WebView.

Native refresh is serialized against Win32 reentry. Showing a window may
synchronously dispatch activation messages; a nested refresh is deferred so
an older outer snapshot cannot overwrite a newly committed auth deadline or
hit region.

Verification retains the fast-drag failure against the previous 500-ms build.
The serial native integration test uses an actual D3D11 sink under its own
foreground fixture. Real Windows mouse and touch injection moves normal,
maximized and fullscreen windows within 80 ms of pressing, including the first
press on a fully faded title. It also checks stationary taps, input ownership,
no opaque WebView backing, shutdown and no media commands. Existing DOM,
authentication duration, controls/fade and host integration checks remain.
The test restores cursor/foreground state and does not operate a receiver or
sender. Physical touch hardware remains a human acceptance check.
