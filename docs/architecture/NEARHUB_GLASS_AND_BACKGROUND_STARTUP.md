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

The model library containing `AirPlay 投屏密码` is also explicitly compiled with
MSVC `/utf-8`. Previously only the Win32 WebView target used that option; the
model's UTF-8 literals were misread through the system code page. The regression
oracle now uses explicit UTF-8 bytes (not an identical source literal), and the
DOM test displays the product-generated label rather than a hard-coded fixture
label. Both the native popup and the strip consume that same product copy.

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
placeholder is displayed: authentication temporarily replaces the WebCast
content. The window strip has minimize and fullscreen/restore only. Per-source
stop remains independent. Native/control-plane hide behavior is preserved.

CSS backdrop filtering does not blur a separate native video sibling. The
standalone password popup uses one rounded native surface with alpha 220/255,
white code text and the same 56 DIP height, 20 DIP radius and copy as the strip.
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
