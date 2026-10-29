# Meeting Presentation implementation

> 2026-10-24 启动配置更新：正式 Unified 接收端不再读取或保存投屏配置。
> 启动值仅来自参数与 EXE 默认值，Launcher 负责记忆。实时控制保持可用，
> capability `supportsPersistence=false`，`persist=true` 明确拒绝。下文的保存流程
> 属于历史设计／通用存储合同验证，不能当作当前产品能力；见
> [当前启动合同](../../scripts/STARTUP_CONTRACT.md)。


Accepted input: [meeting analysis r5](MEETING_PRESENTATION_MODE_ANALYSIS.md), user approval on 2026-10-21. This is local engineering work, not a release or physical source qualification.

## Current UI model (2026-10-24)

[Accepted UI execution scope](LAYOUT_UI_CONCEPTS_EXECUTION.md) supersedes the
older entry/layout terminology below. Layout is Grid or Presentation; Content
adaptation is independent Fixed/Auto-fit. Presentation has Sidebar and Focus
views. Grid is the startup layout; Automatic primary selection is the new
preference default and never auto-enters Presentation while Grid is selected.
Within Presentation, one shared Automatic/Manual preference applies to both
Sidebar and Focus. Focus only fills the current canvas, never toggles native
window fullscreen. Sidebar retains its compact centered 84/16 geometry.

The title menu has a Layout selector, independent Content adaptation selector,
and Presentation preferences. It restores a live prior primary, otherwise the
latest committed admission. Preferences, content adaptation and audio policy
survive view changes within the current run. Double-click transitions match the
four combinations in the execution scope. The toast uses a heavier Layout line
and a lighter View line; Grid has no Split view label. Top-strip background is
translucent without changing text/button opacity or fade/drag behavior.

No public AXTP schema or new control method is introduced here. Existing
`layoutMode`, `presentationEnabled`, `presentationSplitOnDoubleClick`, and
`split` wire labels remain legacy projections. Their naming/compatibility
migration and debugger support belong to the next protocol/control iteration.
The paragraphs below preserve historical implementation detail; references to
manual startup, automatic entry or Split UI are superseded by this section.

## Product behavior

Presentation is independent of `layoutMode`. Fresh defaults are enabled, manual entry, right rail and Follow main audio enabled. Existing saved preferences take precedence. A manual installation initially uses Fixed/Auto; double-clicking a source makes it primary, double-clicking a preview swaps it with primary, and double-clicking primary in Sidebar enters Focus by default; double-clicking Focus restores Sidebar. Returning by double-click to Split is independently controlled by Double-click includes Split, which defaults off. Single-click only reveals per-source controls. The title strip continues to drag immediately.

Automatic entry immediately uses the most recently committed admission, including when sources were already present. Returning to split suspends automatic entry until another successful admission or explicit focus. Polls, rotation, recovery and departures do not resume it. A same-session new slot admission counts; stale generations/bindings do not regain focus. All departure clears transient focus/suspension, not preferences.

The primary uses 84% of logical width; the left/right rail uses 16%. Content keeps its aspect ratio. Up to four previews are visible per page; additional pages hide only compositor visibility, preserving admission, decoding and clocks. Page controls are in the Presentation menu. There is no top rail or persistent free ratio. There is no draggable layout divider.

Preview cards form a compact, vertically centered stack on either side. Their
heights follow the decoded display aspect ratio (including pixel aspect ratio),
with a 16:9 fallback until it is known. The gap is 24 logical pixels at a
1920-pixel canvas width and scales with the canvas. If the current page cannot
fit, its cards shrink proportionally within the available height. Each page,
including a partial last page, centers independently; controls and hit regions
use the same final rectangles. This replaces full-height equal cells whose
letterboxing left large gaps between landscape previews. Main width, order,
paging, session identity, media clocks and audio policy are unchanged.

Short preview cards use a horizontal audio/stop pair when that permits larger
buttons than a vertical stack. Main and taller cards retain vertical controls.
The complete toolbar scales as one visual (including SVGs, borders and corner
radii); the native clipping region uses the same scale. Each toolbar stays
within its own card, leaving the inter-card gap free of action buttons.

The top-left Presentation button opens enabled, entry, Focus/Split gesture preferences, Follow main audio, Back to split and page controls. This menu shares the fading top strip. Native source mouse/touch taps target the current projected geometry; double taps carry full identity and meeting revision. A single product service handles UI and remote mutations. Disabled Presentation does not keep an active native source hit region; shutdown seals it before media teardown.

While Sidebar sharing has at least two sources, double-clicking/tapping the narrow left or right content edge explicitly moves the preview list to that side through persisted P1 `presentationSidebar`. Repeating the current side is a no-op. The hit zones include outer canvas letterboxing, exclude the title strip, and do not interpret the whole main half as navigation. A changed settings/meeting revision or edge geometry cancels a pending edge double tap. Visible left/right arrows and the side-placement menu button have been removed; remote side configuration remains supported. Source-body double-click still follows the independent view preferences.

Changing a projected rectangle between clicks cancels the pending double-click. If a body click reveals a mute/stop button directly under its point, that button stays unarmed for the native double-click interval, so the second click cannot accidentally stop a source. Invalid focus/page combinations reject before either change commits.

## Audio

Follow main audio is independent of visual manual/automatic and global audio automatic/manual. When active, exclusive routes primary; mix assigns primary .84 and other allowed ready inputs together .16, divided equally. Only ready primary uses 1.0. Manual+mix does not automatically enable every preview. Explicit per-source mute is retained; missing/muted primary does not donate its .84 budget to peers. Exclusive non-primary audio buttons explain that follow must first be turned off.

Turning follow off or returning to split preserves current selection and returns to ordinary mixing weights. Future genuine admissions still follow global automatic/manual. No inverse-mode switching, stale pre-entry selection restore or device-volume change is used. Audio graph weights validate before mutation, reduce before increases, and survive shared audio recovery. Selected intent, applied participants/gains and physical listening are separate facts.

## Ownership and control

- `MeetingPresentationPolicy` resolves roles and bounded pages from committed coordinator admissions.
- `HidConcurrentPresentationRuntime` serializes role/config changes, exact fencing, geometry and audio intent with lifecycle. Existing graph owners apply final rectangles and gains.
- `UnifiedControlService` provides queues, dedup, result query, settings CAS/store transactions and P0/P1 publication barriers. Axent Core contains no presentation policy.
- `cast.setPresentationFocus` is additive and capability-gated. It accepts the existing exact `target`, canonical decimal `expectedMeetingRevision`, explicit `display: primary|split`, and optional in-range `sidebarPage` for primary. It returns the existing asynchronous operation record. A retry with the same identity returns the same result, even after the revision advances.
- `cast.getControlCapabilities` advertises `meetingPresentation`. `cast.getStatus` with `include: [unifiedControl, presentationSettings]` and existing `cast.presentationChanged` / `cast.audioPolicyChanged` events include meeting state and applied gains at their existing commit barriers. No new unsequenced event channel is added.

Six additive live P1 keys are `presentationEnabled`, `presentationMode`, `presentationSidebar`, `presentationAudioFollow`, `presentationFocusOnDoubleClick` and `presentationSplitOnDoubleClick`. Each update remains exactly one field with explicit `persist` and `expectedSettingsRevision`. UI preference changes request persistence when the store exists; failed saves do not alter configured/applied values. Only the boolean preference is remembered, never a session or temporary gain list.

Settings storage reads version 1 and 2; storing meeting overrides writes version 2. Older programs reject/preserve that unsupported version rather than overwrite it. Use an independent settings path when deliberately downgrading. Runtime-only remote writes remain explicitly unsaved.

## Development protocol binding

The original AXTP workspace remains untouched. The isolated AXTP branch is `codex/meeting-presentation`; its adopted contract is `specs/48-cast-meeting-presentation.md`. Runtime generated facts are produced by its own generator from an exact, fingerprinted snapshot under `AXTP_SPEC_SOURCE_MODE=local-development` and `AXTP_SPEC_PATH`. The release lock remains unchanged; the development version must never be labeled released v0.18.0 or old v0.15.0.

The new focus method declares JSON encoding only. Its enum has no adopted TLV mapping, so the runtime deliberately rejects that unbound TLV representation. Existing exact target and boolean setting TLV projections remain tested; no enum width is guessed.

The local evidence bundle records the final source/pin identities, snapshot manifest/archive, commands and results. Before official release, replace development bindings with the adopted published protocol lock, publish dependency pins, and complete physical HID/AirPlay/WebCast pointer/touch, layout and listening acceptance. Compiling, schema validation and synthetic graph pixels do not substitute for that acceptance.

## Verification oracles

`MeetingPresentationPolicyTest` covers defaults, manual/automatic entry, suspension, same-value requests, identity and paging. `PresentationWinGstExecutionFoundationTest` checks actual synthetic compositor pixels, final 84/16 graph gains, recovery and unchanged clocks/bindings. `PresentationControlsWebViewTest` exercises production HTML and native double-click/shutdown behavior. `UnifiedControlServiceTest` and `UnifiedControlHostIntegrationTest` exercise CAS/dedup/failures and actual AXTP WebSocket/native providers/file-store reload. Runtime/Axent codec tests check generated routes, exact decimal identities and unknown optional fields; debugger tests prepare explicit fenced requests.

Actual commands, return codes and exclusions belong to the verification record. Historical failed attempts are retained in that bundle; this document is not a Gate verdict.

## Split / Sidebar / Focus (2026-10-22)

User-approved display interaction is independent of `layoutMode` (Fixed Ratio / Auto Fit Content) and meeting preferences. The serialized runtime policy owns transient Focus. Focus keeps the exact primary and all admitted slots/decoders/clocks; only compositor visibility of previews changes. It fills the existing logical canvas, preserving source aspect ratio. Window fullscreen is separate. Manual/automatic admission policy and Follow main audio keep their existing meaning; double-click view changes do not write settings or reset audio selection/gains. New sources do not expand a collapsed sidebar, although automatic mode can select a new primary. Empty presentations clear Focus; losing a manual primary returns to Split.

Source-body double-click/double-tap uses explicit fenced operations. Split selects the clicked source into Sidebar; a Sidebar preview double-click selects that source as primary. The default-on **Double-click for Focus** and default-off **Double-click includes Split** preferences independently determine primary-body double-click behavior:

| Focus entry | Include Split | Sidebar primary | Focus primary |
| --- | --- | --- | --- |
| On | Off | Focus | Sidebar |
| Off | On | Split | Sidebar |
| On | On | Focus | Split |
| Off | Off | No view mutation | Sidebar |

Both on means Split → Sidebar → Focus → Split, with no hidden previous-step phase. Both off still allows selection from Split and preview swaps; primary-body double-click only reveals controls and sends no operation. Explicit **Back to split** remains available. Both preferences persist through the same single-field P1 store. Disabling Focus entry while focused restores Sidebar, while changing only Include Split leaves current view unchanged. The title strip still immediately drags the window; window fullscreen is separate.

Divider dragging, capture, preview lines, snap thresholds and collapsed edge handles have been removed. Native input no longer intercepts that boundary. A committed view change retains the noninteractive two-second English toast. Native mouse/touch/pen source taps still carry exact session/binding/lifecycle and meeting revision; a changed settings revision between taps cancels the pending double-click. Source controls, sidebar relocation and their expiry are preserved.

The isolated adopted AXTP spec amendment extends `cast.setPresentationFocus.display` with capability-gated `focus` (exact current primary, no page); existing `primary` always restores Sidebar and `split` remains explicit. Optional `meeting.view` and `meetingPresentation.supportsFocusView` expose the view through existing P0 snapshots/event commit groups. The development snapshot is versioned and verified separately from unchanged formal release locks. Runtime schema facts are regenerated; Axent remains policy-free. The debugger offers Focus / Show sidebar only when advertised. Transient view and preview positions are never persisted.

Verification obligations: policy/topology/admission and idempotence tests; both-side/DPI/letterbox double-click and preference tests; real native mouse message routing/cancellation plus production WebView DOM; synthetic compositor pixels for hidden/restored previews and unchanged clocks/audio/bindings; actual isolated AXTP transport/service/runtime command + query roundtrip; affected regression/boundary/drift/version checks and clean recursive reconstruction. Physical mouse/touch/pen and real sender picture/audio acceptance remain separate from these engineering checks. Current operator receiver is not restarted by this task.

The optional P1 key `presentationFocusOnDoubleClick` uses the same configured/applied/persisted/unsaved observations, exact revision CAS, explicit persist and save-before-configure transaction as other preferences. `meeting.focusOnDoubleClick` exposes it; older snapshots without it mean true. The debugger presents the capability-advertised setting. Explicit remote Focus commands remain separate from this gesture preference. There are no new methods or event streams; all changed schema facts come from the isolated adopted spec and a new fingerprinted development snapshot.

## Compact view toast

All three layout labels share a square 240×52 DIP toast, 18 DIP semibold white text, a visible light border and a 94%-opaque dark background. It remains bottom-centered with a 28 DIP inset for two seconds, and never captures source input. Native clipping and WebView bounds now consume the same projected rectangle at current DPI, avoiding rounded artwork against a rectangular backing. No other glass panels or button corner styles are changed.

The new optional `presentationSplitOnDoubleClick` boolean defaults false and is exposed as optional `meeting.splitOnDoubleClick`, where absence means false. It is advertised in settings fields/liveFields, uses explicit persistence and exact settings revision, and does not imply a Focus or audio change. This replaces the earlier behavior in which turning Focus off implicitly enabled return to Split. The stored format remains supported and preserves unknown/invalid-file failure behavior. No new method/event channel or enum TLV mapping is introduced.

## Hidden Focus admissions and operator control workspace (2026-10-22)

When Focus was already active, a newly committed admission hidden behind the
primary produces the user-approved English message: **{protocol} joined.
Double-click to show all.** User-facing labels are NearCast, AirPlay and WebCast. The NearCast label maps
to the unchanged internal `hid` protocol, covering NT10 and future products.
Admission sequence, protocol and presentation slots come from the same runtime
snapshot. The UI maintains a monotonic admission watermark within a lifecycle;
initial snapshots, entering Focus with existing sources, polling, geometry
changes, and lifecycle recovery do not invent joins. A source selected visibly
by automatic primary policy is not described as hidden.

The noninteractive square notice is bottom-centered, up to 520x64 DIP, with
the same DPI projection for native clipping and WebView geometry. It lasts
five seconds; rapid admissions coalesce at most three protocol labels and
renew only on a new committed admission. Leaving Focus clears it. This UI
notice never changes admission, view, audio or settings and creates no new
unsequenced wire event.

The WebSocket control debugger now groups explicit Split/Sidebar/Focus and
preview-page controls with current meeting state and a bounded 32-entry event
inspector. It exposes all six meeting preferences in the existing typed settings
workspace and templates. Operations still use capability gating, exact target
fences, meeting/settings revision CAS, asynchronous query and no automatic
write replay. Existing `cast.presentationChanged`,
`cast.presentationSettingsChanged`, `cast.audioPolicyChanged` and
`cast.controlOperationChanged` are observed with their separate control/settings
cursors. Their payloads never partially replace the displayed state: controls
disable until a complete P0/P1 snapshot reaches both barriers. Event history
is connection-scoped, carries only method/context facts, and contains no codes
or private media/session payloads. The existing adopted AXTP snapshot remains
the wire authority; no additional method, ID or event stream is invented.

The larger toast dimensions and stronger contrast incorporate the user's follow-up that the smaller label was hard to distinguish over moving media. All toasts remain square; only fresh admissions renew the five-second notice.

### AirPlay authentication surface visibility

A pending AirPlay challenge uses the in-window strip only when the presentation
is foreground, visible, not minimized or DWM-cloaked, and its strip intersects a
display. Otherwise it uses the independent non-activating topmost password
surface. WS_VISIBLE alone cannot establish that the user sees the presentation.
Returning from the popup to the strip renews its eight-second reading lease for
the same pending challenge; repeated ordinary refreshes do not renew the lease.
Expiry, cancellation and shutdown still withdraw private credentials. This does
not restore/activate the presentation or alter AirPlay admission/password rules.
Native regression covers background, offscreen, first minimized request and
popup-to-strip transfer after the earlier strip lease expired. Real sender
acceptance remains separate from these owned-window tests.
