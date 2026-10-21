# Meeting Presentation implementation

Accepted input: [meeting analysis r5](MEETING_PRESENTATION_MODE_ANALYSIS.md), user approval on 2026-10-21. This is local engineering work, not a release or physical source qualification.

## Product behavior

Presentation is independent of `layoutMode`. Fresh defaults are enabled, manual entry, right rail and Follow main audio enabled. Existing saved preferences take precedence. A manual installation initially uses Fixed/Auto; double-clicking a source makes it primary, double-clicking a preview swaps it with primary, and double-clicking primary returns to split. Single-click only reveals per-source controls. The title strip continues to drag immediately.

Automatic entry immediately uses the most recently committed admission, including when sources were already present. Returning to split suspends automatic entry until another successful admission or explicit focus. Polls, rotation, recovery and departures do not resume it. A same-session new slot admission counts; stale generations/bindings do not regain focus. All departure clears transient focus/suspension, not preferences.

The primary uses 84% of logical width; the left/right rail uses 16%. Content keeps its aspect ratio. Up to four previews are visible per page; additional pages hide only compositor visibility, preserving admission, decoding and clocks. Page controls are in the Presentation menu. There is no top rail, free divider or ratio preset.

The top-left Presentation button opens enabled, entry, side, Follow main audio, Back to split and page controls. This menu shares the fading top strip. Native source mouse/touch taps target the current projected geometry; double taps carry full identity and meeting revision. A single product service handles UI and remote mutations. Disabled Presentation does not keep an active native source hit region; shutdown seals it before media teardown.

While primary sharing has at least two sources, revealing controls also shows a chevron at the opposite window edge. Clicking it explicitly moves the preview list to that side through the same persisted P1 `presentationSidebar` setting used by the menu. Double-clicking/tapping the narrow left or right content edge is an equivalent shortcut; repeating the current side is a no-op. The hit zones include outer canvas letterboxing, exclude the title strip, and do not interpret the whole main half as navigation. A changed settings/meeting revision or edge geometry cancels a pending edge double tap. The chevron fades and becomes inert with the title controls; source-body double-click still selects primary or returns to split.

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

Four additive live P1 keys are `presentationEnabled`, `presentationMode`, `presentationSidebar` and `presentationAudioFollow`. Each update remains exactly one field with explicit `persist` and `expectedSettingsRevision`. UI preference changes request persistence when the store exists; failed saves do not alter configured/applied values. Only the boolean preference is remembered, never a session or temporary gain list.

Settings storage reads version 1 and 2; storing meeting overrides writes version 2. Older programs reject/preserve that unsupported version rather than overwrite it. Use an independent settings path when deliberately downgrading. Runtime-only remote writes remain explicitly unsaved.

## Development protocol binding

The original AXTP workspace remains untouched. The isolated AXTP branch is `codex/meeting-presentation`; its adopted contract is `specs/48-cast-meeting-presentation.md`. Runtime generated facts are produced by its own generator from an exact, fingerprinted snapshot under `AXTP_SPEC_SOURCE_MODE=local-development` and `AXTP_SPEC_PATH`. The release lock remains unchanged; the development version must never be labeled released v0.18.0 or old v0.15.0.

The new focus method declares JSON encoding only. Its enum has no adopted TLV mapping, so the runtime deliberately rejects that unbound TLV representation. Existing exact target and boolean setting TLV projections remain tested; no enum width is guessed.

The local evidence bundle records the final source/pin identities, snapshot manifest/archive, commands and results. Before official release, replace development bindings with the adopted published protocol lock, publish dependency pins, and complete physical HID/AirPlay/WebCast pointer/touch, layout and listening acceptance. Compiling, schema validation and synthetic graph pixels do not substitute for that acceptance.

## Verification oracles

`MeetingPresentationPolicyTest` covers defaults, manual/automatic entry, suspension, same-value requests, identity and paging. `PresentationWinGstExecutionFoundationTest` checks actual synthetic compositor pixels, final 84/16 graph gains, recovery and unchanged clocks/bindings. `PresentationControlsWebViewTest` exercises production HTML and native double-click/shutdown behavior. `UnifiedControlServiceTest` and `UnifiedControlHostIntegrationTest` exercise CAS/dedup/failures and actual AXTP WebSocket/native providers/file-store reload. Runtime/Axent codec tests check generated routes, exact decimal identities and unknown optional fields; debugger tests prepare explicit fenced requests.

Actual commands, return codes and exclusions belong to the verification record. Historical failed attempts are retained in that bundle; this document is not a Gate verdict.
