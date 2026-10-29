# NC-UI-01: per-presentation WebView controls

Current Authority is the human request of 2026-10-19: implement the agreed first
version, with two corrections: vertically stacked controls at the RIGHT SIDE
(vertically centered, like the prior AirPlay overlay), and a touch tap as well
as mouse movement reveals controls. First tap only reveals, not an action.

Repository: github Mostorm-Labs/NearCast. Anchor
cbe13ea024d7fb1add3348cc1de3170867f103ea (ancestor). Preserve all existing
uncommitted work, including audio-policy snapshot
b8cb9edeab54b2766ff27351c5a7d8b6dc112ea4 and native
a681cc90fc7ea6a48e96609eddead3bdade85a8e. Execute in nc-msp-08-w9,
not the earlier 50c4 checkout. No commit to user branch or remote publication.

Design preflight: a NearCast-owned Win32 presentation host embeds the existing
native video sink and ONE shared WebView2 controls page. Only toolbar areas are
hit-testable; the video window receives reveal input. A UI snapshot projects
applied canvas geometry through the actual letterboxed client viewport and DPI.
Commands carry session/generation, slot/binding generation and runtime lifecycle;
runtime validates under its lifecycle lock. Stop retires that exact presentation
and queues the existing protocol-owner disconnect route. Audio uses existing
two-axis policy, not HTML-local state. No graph work in WebView callbacks.

No unresolved semantic decisions or Authority/scope conflicts. Ordinary App /
ControlPlane migration, sliders, settings UI, protocols, clocks, playback
thresholds and physical listening acceptance remain outside this implementation.
