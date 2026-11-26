# NearHub Cast Debugger

Windows Tauri debugger and browser frontend for AXTP WebSocket JSON. This is
the AXTP hello/identify/request/event profile, not JSON-RPC 2.0.

## Workspaces

The fixed header contains **Receiver**, **Protocol Lab**, **Tools**, and **Diagnostics**. One compact row
holds Endpoint, Connect, Disconnect and Options. Enter in Endpoint connects.
Options exposes event masks and Identify seed; they take effect on the next
connection. Only the plain endpoint is remembered, without credentials/query
parameters/fragments. Reconnection is explicit and never replays writes.

The desktop application uses the native Windows title bar, resize borders and
minimize/maximize/close buttons. Scrolling the page cannot hide window controls.
Workspace tabs support arrow keys, Home/End and Ctrl+1 through Ctrl+4.
The header shows the desktop Debugger's four-part build version. To build a
matched pair locally, build RX first to allocate the number in
`build-version.json`, then build the Debugger from the same checkout.

### Tools

- **Local receiver** shows the installed version and the version, PID, and path
  of each running receiver. Start uses
  the version-matched launch files. Current receivers read saved preferences
  from RX. Launch options include compatible presets for older receivers and
  a one-time WS endpoint override for current receivers.
- **Versions & installation** queries Mosapi by channel and shows each release's
  state, publish date, package and SHA256 availability, and local status. Select
  a row to inspect the release and use that exact record for download or install.
  A local file's presence and a successful hash check are shown separately.

### Diagnostics

- **GStreamer** checks plugin registration, H.264, H.265, and D3D11. Repair backs
  up the registry cache before clearing it.
- **Log bundle** saves a local diagnostic ZIP or submits feedback after
  confirmation. The ZIP includes saved receiver preferences when available.

Tools and Diagnostics run locally in the Windows desktop application without
requiring a WS connection.

### Receiver

- Read current sharing sources, capacity, Layout, content adaptation and audio.
  Source counts use occupied presentation targets. A USB/HID control session to
  an attached NA20 receiver is not itself an active NT10 casting source.
- Show the receiver, apply independent master mute or confirm Stop all. Stopping
  all includes existing waiting-for-password/share connections, not listeners.
- Inspect/select/stop exact source targets. Global mute preserves source intent.
- Configure advertised fields. Presentation includes primary selection, preview position, audio follow and
  double-click Grid/Focus preferences. Entire withdrawal returns to Grid.
- On receivers that own their settings, save capacity and enabled protocols for
  the next launch. Older receivers offer a startup command preview.
- **Receiver settings → Next startup → Control endpoint** saves the WS port
  and LAN listening preference. Restart from the desktop debugger to reconnect
  at the new port. When LAN listening is on, **Restart with local control**
  enables local editing for one run. With older receivers the panel shows the
  defaults and explains why saving is unavailable. **Protocol Lab → Receiver
  startup** has the matching read and save templates.
- Inspect AirPlay name, discovery and authentication and WebCast cloud and local state.
  The local control connection can save the AirPlay name and the random-password
  policy for the next launch. Use the pairing section for current codes.
- In **Remote control**, read/change the receiver input master switch and each
  target's input interpretation. Gesture mode exposes right-click gestures,
  hold time, scroll direction/speed and feedback. Controls follow the connected
  receiver's advertised methods; standard `cast.*` methods take precedence, with
  the corresponding `nearcast.*` methods supported for historical receivers
  only when explicitly advertised. Writes keep each contract's exact fields.
  Read failures and missing capabilities are shown beside the controls, with
  **重新读取反控设置** for an explicit retry. A failed source-policy query is not
  treated as proof that the shared source is unsupported.
- The settings panel shows configured, applied, startup and saved values.
  **Save each change** remembers your choice across debugger launches. With it
  selected, **Apply & save** writes live edits to RX. **Save for next launch**
  saves startup settings, including the window mode. Restore defaults and Restore backup update
  the saved preferences for the next launch. Persistent writes use the local
  control connection.

### Protocol Lab

Three panes keep templates, manual editing and traffic visible together.

1. Search templates by method, name, group or description. Selection only fills
   the editor, including read/query templates. No command is sent on selection.
2. Enter any Method and Params JSON object. Format is local. Exact target and
   settings helpers prepare current identities/revisions; review before Send.
   The outgoing frame preview shows the request ID and current session.
3. Press Send request or Ctrl+Enter inside the editor. Responses/errors remain
   visible in Traffic with request IDs. Queued acceptance is not completion;
   query the original operation after a timeout/unknown outcome.
4. Raw AXTP has its own retained draft. It sends the whole JSON value exactly as
   entered, including sid, IDs and op, for custom frames/negative tests. Use
   Copy to Raw explicitly to load a structured frame. Ordinary edits, Identify
   options, incoming events and workspace changes never overwrite a Raw draft.
   Choose nonconflicting IDs when constructing manual Raw request envelopes.
5. Traffic filters All/Requests/Responses/Events/Errors/Raw combine with search
   by title, method, event or request ID. Selecting a row pauses Follow latest;
   re-enable it to follow incoming traffic. The full selected JSON and atomic
   receiver state have separate inspector tabs and copy actions. History is
   bounded to 600 entries and is not persisted. Clear removes local history.

The manual workspace remains usable when an older endpoint does not support
the new capability probe. Typed controls remain unavailable until synchronized.
There is no automatic receiver mutation on connection, resize or navigation.

## Run a receiver

Use the version-matching script shipped with the receiver:

```bat
Run-NearCast.bat -r
Run-NearCast.bat -r --capacity 4 --protocols "hid,airplay,webcast" --airplay-password
Run-NearCast.bat -r -path C:\path\to\package --capacity 4 --protocols "airplay,webcast"
```

Initial defaults are Unified, HID+AirPlay, capacity 1, Presentation, Auto-fit content,
manual audio selection and exclusive output. Startup uses explicit arguments,
then saved device preferences, then built-in defaults. Refer to the matching
[startup contract](../scripts/STARTUP_CONTRACT.md).

Default control endpoint is `ws://127.0.0.1:7020/`. LAN binding requires explicit
`--control-lan` or `--control-bind 0.0.0.0`; clients use the actual host IP rather
than `0.0.0.0`. Direct EXE startup accepts the same current public receiver options.

## Develop and verify

```powershell
npm ci
npm run dev
npm run build
npm test
npm run test:browser
npm run test:workspaces
npm run tauri:build
```

After building on Windows, check the actual isolated desktop WebView, work-area
sizing and native minimize/maximize/restore/close (no desktop capture):

```powershell
pwsh -NoProfile -File scripts/check-native-window.ps1 -Executable C:\path\to\nearhub-cast-debugger.exe -EvidenceDirectory C:\temp\debugger-evidence
```

The driver creates its own debugger process, private WebView profile and temporary
loopback diagnostic port. It never connects to a receiver. It closes only that
owned test process and fails the test if native Close does not exit normally.

The workspace browser tests use a synthetic AXTP peer and render their own app,
not a desktop screenshot. Native host integration is separately invoked with
`NEARCAST_ISOLATED_EXE` and `NEARCAST_SYNTHETIC_HOST_FIXTURE` pointing at independent
test builds. Never point the driver at the active production receiver. Physical
casting, audio and video acceptance are separate from debugger UI validation.

Protocol references: [current control implementation](../docs/implementation/CONTROL_PLANE_REFRESH_EXECUTION.md),
[debugger UX review](../docs/implementation/CONTROL_DEBUGGER_UX_REVIEW.md),
[legacy protocol reference](../docs/CONTROL_PLANE_PROTOCOL.md).
