# RX layout selector and WS settings audit

This records the receiver UI and actual product control routes. It does not
introduce new AXTP messages or relax input authorization. The public native
window and the WS control endpoint use the same `UnifiedControlService` and
serialized product owner. Hiding the internal panel never disables WS methods.

## Public entry and internal panel

The top-left layout button opens the two-card selector from
[Launcher 6790:1554](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6790-1554).
It uses the existing matte material and one-third design scale. The cards are
**Grid Mode** and **Presentation Mode**. Simplified Chinese uses 网格模式 / 演示模式;
Traditional Chinese uses 網格模式 / 簡報模式. English is the fallback.

Both cards mutate `layoutMode` through the same settings operation as WS.
Selection comes from `presentationSelected` in the native runtime snapshot,
including an empty startup selection. Focus remains part of Presentation Mode.
A pending click disables duplicate submissions without changing selection.
Rejection leaves the popup available and displays a retry message. A successful
acknowledgement dismisses the popup; the next authoritative frame supplies the
applied selection. Presentation Mode needs an admitted/presented source.
Before a source exists, the disabled Presentation card uses the normal cursor
and a start-sharing tooltip. Only a submitted, unacknowledged layout operation
sets `aria-busy` and the progress cursor; unavailability is not a loading state.

The original receiver settings entry and its Layout / Remote control tabs are
hidden by default. `nearcast.exe --internal-debug` or
`Run-NearCast.bat -r --internal-debug` explicitly enables this entry beside the
public layout button. It is an in-memory launch option, independent of HID
logging/debug options, and is reported by `--launch-check`. The native bridge
also rejects attempts to open that panel without the option. Per-source
expand, input, audio and disconnect controls remain available normally.

Popup bounds are calculated in the product geometry model, converted to DIP
for WebView, and included in native visual clipping. The native media gesture
and toast forwarding surfaces exclude the popup, so card clicks cannot become
source gestures. Resizing/DPI changes recompute the same bounds. The two menus
are mutually exclusive and close when the caption hides. Escape closes the
layout popup and returns keyboard focus to its button.

## Item-by-item WS mapping

Input mode defaults follow the bound sender platform: Windows/macOS/NA20 use
gesture control and Android uses native control. Explicit per-target selection
wins; gesture-only edits do not pin the mode. See [the platform defaults and
NA20 negotiation](RX_GESTURE_DEFAULT_NA20.md).

The endpoint is the AXTP WS ControlPlane, normally `ws://127.0.0.1:7020/`.
Discover `cast.getControlCapabilities` before enabling controls. Layout
preferences use `cast.setPresentationSettings` with a **single-field** patch.
They are live preferences, independent of a selected media target.

| UI item | Method and field | Allowed values / prerequisites |
| --- | --- | --- |
| Grid Mode / Presentation Mode | `cast.setPresentationSettings`, `patch.layoutMode` | `grid` / `presentation`; Presentation requires a presented source |
| Fixed / Auto-fit | same, `patch.contentAdaptation` | `fixed` / `auto-fit`; independent of grid/presentation role |
| Auto-enter Presentation | same, `patch.presentationAutoEnter` | boolean; controls automatic admission behavior, not a fabricated current source |
| Primary selection | same, `patch.presentationMode` | `automatic` / `manual` |
| Preview position | same, `patch.presentationSidebar` | `left` / `right` |
| Follow main audio | same, `patch.presentationAudioFollow` | boolean; can lock per-source audio controls while active |
| Double-click for Focus | same, `patch.presentationFocusOnDoubleClick` | boolean |
| Double-click cycle includes Grid | same, `patch.presentationGridOnDoubleClick` | boolean; independent of the previous preference |
| Previous / Next preview page | `cast.setPresentationFocus` | `display:"sidebar"`, current primary target, absolute `sidebarPage`, `expectedMeetingRevision`; no previous/next beyond bounds or while Focus hides previews |
| Select primary / Focus / return to Grid | `cast.setPresentationFocus` | `display:"sidebar"` / `"focus"` / `"grid"`, exact target and current meeting revision |
| Receiver input master | `cast.getTouchbackMaster` / `cast.setTouchbackMaster` | boolean `enabled`; does not itself authorize a source |
| Per-source remote-control request | `cast.getTouchbackState` / `cast.setTouchbackEnabled` | exact target, `enabled`, `commandId`; subject to receiver opt-in, master policy and source capability |
| Input mode | `cast.getInputMode` / `cast.setInputMode` | `inputMode:"native"` / `"touch-to-mouse"`; exact target, runtime identity and command identity |
| Right-click gesture / hold threshold / scroll gain / direction / feedback | `cast.setInputMode`, `gestureSettings` | `rightClick`, `rightHoldMs`, `scrollSpeed`, `reverseScroll`, `feedback`; validated as a complete gesture settings object |
| Per-source audio | `cast.setSessionAudioEnabled` | exact target, boolean `enabled`, operation identities; audio-follow can constrain selection |
| Disconnect source | `cast.stopPresentation` | exact target and operation identities; other slots remain active |

`cast.getStatus` with `include:["unifiedControl","presentationSettings","touchback"]`
provides the joint layout/input snapshot. Input mode and gesture settings are
read through `cast.getInputMode`. Observe `cast.presentationSettingsChanged`,
`cast.presentationChanged`, `cast.touchbackChanged` and
`cast.touchbackMasterChanged` as applicable. Always rediscover state after a
connection/runtime change; stale target generations and revisions are rejected.

## Values that are not independent writable settings

- **Receiver permission / controller request / input active** are distinct
  observations. The standalone WS controller can request input; it cannot set
  `receiverOptIn` or `effectiveEnabled` directly. Initial RX permission remains
  a local per-source control action. The authenticated sender's bound
  `cast.setTouchbackEnabled` path can establish its route's opt-in under the
  receiver master policy; this is a separate authenticated, target-bound path,
  not unrestricted access from the standalone WS endpoint.
- **Video quality: Follows the shared source** is read-only in the current
  receiver UI. The current host does not advertise resolution preference
  mutation. Do not show an editable quality option or invoke
  `cast.setTouchbackResolutionPreference` without the advertised capability.
- **Input readiness, source name/type, diagnostic reason and switching** are
  state readbacks; writing a displayed status cannot activate input or change
  an untrusted source classification.
- `capacity` and `enabledProtocols` have settings routes, but are restart-only.
  Changing the configured value over WS does not start another receiver or
  resize the live capacity. Launching with `--capacity 4` applies four-slot
  support; enabling WebCast requires `--protocols` to include `webcast`.
  The applied software capacity and occupied slots are separate from hardware
  validation: when `validationAvailable:false`, `effectiveCapacity:0` means
  there is no validated hardware capacity, not that the four configured and
  applied software slots have disappeared.

## Request and completion flow

1. Complete AXTP WS identify (hello op 0, identify op 2, identified op 3), then
   obtain capabilities and a joint snapshot. Copy `runtimeInstanceId` from
   capabilities and `settingsRevision` from `presentationSettings` as strings.
2. Use fresh UUIDs for `clientInstanceId` and `commandId`, with
   `controlVersion:1`. Each settings command includes its current
   `expectedSettingsRevision` and one patch field. Use `persist:false` for a
   temporary change or `persist:true` on a local control endpoint to save it.
   Check `presentationSettings.supportsPersistence` and the operation result.
   See the [receiver settings contract](../contracts/RX_RECEIVER_SETTINGS.md).
3. Send the method in op 7 with the identified `sid`. An op 8 success returning
   a queued operation acknowledges admission to the owner queue only.
4. Query `cast.getControlOperation` using the same runtime/client/command
   identities, or follow its event, until a terminal result. Only `applied`
   confirms success. A stale revision requires a fresh snapshot and a new
   command; reusing the old identity with different content is a conflict.
5. Read back `presentationSettings.applied` and `presentation`. A committed
   settings result does not imply all compositor transition animation has
   finished (`layoutSettling` remains an independent observation).

For example, the method payload after identify is:

```json
{
  "id": 1,
  "method": "cast.setPresentationSettings",
  "params": {
    "controlVersion": 1,
    "runtimeInstanceId": "<current runtime UUID>",
    "clientInstanceId": "<client UUID>",
    "commandId": "<new command UUID>",
    "expectedSettingsRevision": "<current decimal revision>",
    "persist": false,
    "patch": { "layoutMode": "grid" }
  }
}
```

The angle-bracket values are placeholders, not valid command identifiers.
Touchback master/mode/request methods return their own state synchronously and
have separate replay/authorization rules; do not assume every method returns a
queued presentation operation.

## Verification

- `PresentationLayoutSelectorTest` runs the compiled shipping page in isolated
  headless Edge: normal/debug visibility, exact settings fence, duplicate
  suppression, rejection, confirmed state, Focus classification, Escape and
  compact bounds. It never operates the user's desktop.
  The rendered layout glyph is also compared at 3× device scale with the
  complete visible Figma icon export; this catches displacement and contour
  errors that asset dimensions alone cannot detect.
- `UnifiedControlHostIntegrationTest --receiver-settings-ws-only` changes every
  layout preference through an actual WS socket with the debug panel disabled,
  reads state, checks the native runtime owner, and rejects Presentation with
  no source. The existing focused input/master/gesture suites verify their
  separate control routes.
- `Test-NearCastLaunchProfiles.ps1 -Executable <nearcast.exe>` validates the
  EXE and BAT paths with/without `--internal-debug`, WebCast and capacity four,
  without initializing any receiver service.
