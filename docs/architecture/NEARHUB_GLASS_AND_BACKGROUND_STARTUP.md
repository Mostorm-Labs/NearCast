# NearHub glass surfaces and background startup

## Startup / authentication display boundary

The formal Unified App always starts with its presentation HWND hidden. WinMain
`SW_HIDE` (including `Start-Process -WindowStyle Hidden`) must not change the
host's permission to display a new admission or an AirPlay challenge. Previously
App translated that initial show command into `HostOptions::visible=false`,
silencing every later automatic display while direct-Host tests used `true`.
`MakeUnifiedAppOptions` now keeps automatic display enabled. Engineering callers
can still explicitly request a non-displaying host.

`UnifiedHiddenAppStartupTest` creates a separate process with
`STARTF_USESHOWWINDOW/SW_HIDE`, checks that actual startup flag, uses the formal
App option mapping, and sends an isolated real HTTP pairing request. Its red
run reproduced the missing password popup. Other tests cover RTSP PIN, Digest,
hidden/visible/minimized main windows, expiry and shutdown. These are protocol
and native-UI tests, not physical Apple-device acceptance.

The model library is explicitly compiled with MSVC `/utf-8`. Previously only
the Win32 WebView target used that option, and localized authentication labels
were misread through the system code page. The current private display label
is the ASCII-only `AirPlay` protocol name.

AirPlay password requests now always use the independent non-activating popup,
including when the receiver is foreground, normal, maximized, fullscreen,
minimized, hidden, covered or offscreen. No main-window visibility/foreground
predicate participates in password display. A request does not reveal the
window top bar. If the operator manually reveals that bar within the shared
display lease, its content is the current `AirPlay` label and password,
replacing WebCast until that lease ends or the challenge is withdrawn.

The password popup is a screen-anchored island: centered at the selected
monitor's work-area top, with subtle 4 DIP shoulder curves narrowing into
the body and 8 DIP lower corners, rendered with fractional edge coverage. Its 56 DIP
height matches the top bar, and its width is at most 360 DIP. Maximize, restore,
fullscreen, hide and minimize do not choose another positioning strategy.
Changing monitor/DPI still projects it within that monitor's work area.
If the manually revealed top-bar text overlaps the island, the DOM retains
the matching AirPlay content but does not paint a second set of glyphs.
This avoids WebCast showing through or duplicate text blurring under the
translucent material. The popup and top-bar content use the same eight-second
display decision captured by the UI owner on each refresh. When that lease
ends, the popup hides and the top bar removes the AirPlay label/code from its
DOM and restores current WebCast content (or no code if unavailable). Manually
revealing the bar cannot revive expired private content, even if the protocol
still retains its challenge. A fresh display request starts a new shared lease.

Each display request retains its bounded eight-second lease. Unchanged frames
and main-window state transitions do not renew it. A fresh challenge identity
can reopen the popup even if its digits match. A verified sender that closes
its password dialog and reconnects can resume the same pending authentication
challenge: the protocol owner publishes a fresh local `displayRequestId` once
per control transport/challenge, while retaining the original code, challenge,
failure counter and fixed authentication deadline. The UI uses that occurrence
to reopen its popup even if the earlier eight seconds elapsed. Repeated SETUP
and failed Digest requests on the same transport do not renew the display lease.
The local observer replaces the matching candidate before choosing a free slot,
so redisplay cannot duplicate a pending password when another slot was freed.
Withdrawal, invalid credentials and shutdown clear it immediately.
Explicit engineering `allowDisplay=false`
remains a display suppression setting, independent of WinMain's startup flag.
These rules change only private UI display, not authentication lifetimes or
protocol retry behavior.

## Launcher design source

Read-only source: `Liar0320/Launcher` commit
`2bb918dd99c8532566f271d5885493416bda67fe`, specifically:

- `packages/renderer/src/assets/styles/ds-theme.scss`
- `packages/renderer/src/assets/styles/tailwind.scss`
- `packages/renderer/src/components/base/GlassCard.vue`
- `packages/renderer/src/views/Dashboard/FocusLayout.vue`

`FocusLayout` selects `surface-3` for its main panels. The active glass theme's
exact values, rather than the older CSS comments, are authoritative:

| Role | Value |
| --- | --- |
| Panel | `#0000008c` (black, 55% alpha), `blur(20px)` |
| Border | `2px solid #ffffff1a` (white, 10% alpha) |
| Button | `#ffffff12`, `1.5px solid #ffffff1a` |
| Accent / code | `#439bfc` |
| Active button | `#429bfc26` |
| Secondary / tertiary text | `#ffffffb2` / `#94a3b8` |
| Compact panel / full waiting card radius | `20px` / `40px` |
| Panel shadow | `none` (Launcher surface-3) |

`NearHubGlass.h` supplies shared tokens and code typography for the top strip,
source controls and waiting guide. Following user visual review, the receiver
adapts the reference: white code text, a 1px subtle border and a dark
`rgba(18,21,27,.86)` panel. This is intentionally not an exact Launcher copy. The strip and
popup remain 56 DIP tall; the popup is at most 360 DIP wide. No idle AirPlay
placeholder is displayed: authentication automatically shows only its popup;
the top bar changes content without being revealed. The window strip has
minimize and fullscreen/restore only. Per-source
stop remains independent. Native/control-plane hide behavior is preserved.

CSS backdrop filtering does not blur a separate native video sibling. The
standalone password popup uses one native island surface with alpha 220/255,
white code text, 56 DIP height, 16 DIP shoulders and 20 DIP lower-corner radius.
It has no DWM system backdrop, class drop shadow or child WebView backing that
could form an extra rectangular background. Its existing authentication owner,
focus policy, expiry and cleanup are unchanged. No desktop pixels are copied.

## Explicit local startup WebCast handoff

For an operator-requested first-source test only,
`NEARCAST_STARTUP_WEBCAST_CODE_STDOUT=1` enables a one-shot WebCast code handoff
to redirected stdout. It is disabled by default, excludes AirPlay secrets, and
is suppressed once a native WebCast peer exists. No public wire field or logging
API is added. A launcher using this switch must protect its output for the
current user and avoid archiving the credential in ordinary test evidence.
The host integration test checks exactly one handoff using a synthetic code.
