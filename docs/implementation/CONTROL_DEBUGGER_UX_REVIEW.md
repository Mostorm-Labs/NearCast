# ControlPlane debugger interaction review and implementation

Authority: user's 2026-10-26 request to review the whole debugger and implement
the reorganization. Repository: github.com/Mostorm-Labs/NearCast. Task anchor:
f6e0cbc3c57ae19f110f6cf7001eaec4e9e53fcb (ancestor). Local execution branch:
codex/debugger-workspace-redesign. No push, release or receiver manipulation.

## Findings

1. Connection occupies three stacked headers. Marketing titles duplicate the
   application title and displace useful controls below the initial viewport.
2. `.debug-window:has(.operator-console)` scrolls the whole application, including
   the custom minimize/maximize/close controls. The Tauri window has no native
   decorations, so scrolling removes the only window controls.
3. Method/Params, raw frames, templates and logs still exist, but are all hidden
   in one collapsed Advanced section beneath a tall receiver console.
4. Template navigation competes with the editor for one scroll column. Selection
   may send queries without a separate Send action. Structured and Identify
   preview functions overwrite the independent Raw draft.
5. Every incoming event replaces the selected log. A user cannot hold a response
   still while new events arrive. Requests lack their own filter and neither
   templates nor traffic have search. Errors are mainly discoverable in logs.
6. Receiver settings, startup-only configuration and source operations must remain
   available, but visual repetition and nested fixed-height scrollers obscure
   their relationship. README still describes old persistence/defaults.

## Agreed implementation interpretation

- Restore native Windows decorations for the debugger. Window controls must not
  depend on HTML scroll position. This does not change receiver window chrome.
- Keep one compact connection strip and a fixed workspace header with Receiver
  and Protocol Lab tabs. Event masks/seed remain accessible in connection options
  and take effect on the next connection. Never reconnect or replay writes
  automatically. Preserve the nonsecret endpoint-only preference.
- Receiver retains all twelve typed settings, live/startup distinctions, source
  controls, AirPlay name/auth state and WebCast backend state. Sources counts
  occupied sharing targets, not NA20 device/control sessions.
- Protocol Lab exposes searchable templates, a Method/Params editor, independent
  Raw editor, explicit Send, format/copy-to-Raw, exact-target/setting preparation,
  outgoing request preview, traffic and full payload/state inspection. Selecting
  any template prepares only. Arbitrary methods and Raw negative probes remain
  possible; no protocol policy or wire contract is added.
- Structured and Raw drafts survive tab changes, connection changes and events.
  Copying a generated frame into Raw is explicit. Ctrl+Enter sends only from the
  focused editor and never when disconnected. Invalid JSON has an inline error.
  Raw syntax checking must not normalize the sent text. Preserve oversized numeric
  tokens, duplicate keys and whitespace for negative probes; inspection/copy use
  the same original wire text rather than a parsed/re-serialized approximation.
- Traffic provides request/response/event/error/raw filters, search and an
  explicit Follow latest option. Selecting a message pauses following; events do
  not replace that selection. Keep the bounded 600-entry history and explicit
  copy/clear. Do not persist payloads, passwords or session tokens.
- Use one bounded application viewport. Only workspace content/panels scroll;
  headers and sending controls stay reachable at 900x600, 1280x800 and 1920x1080.

## EXECUTION_CLOSURE_CONTRACT

Required changes: the above frontend/native-window changes, current documentation,
regression tests and a runnable local Windows debugger executable. Preserve all
existing current control methods, typed settings, exact fences, operation queries,
stale barriers and no-replay behavior. Source-count fix stays intact.

Forbidden: receiver restarts, real casting mutations, Launcher edits, wire/spec or
media/audio changes, private identity access, desktop screenshots, push/release,
automation restart. Visual evidence uses synthetic browser fixtures only.

Blocking checks: existing template/model/protocol/browser tests; new real DOM
tests for compact fixed headers, workspace navigation, manual/raw editing and
explicit sends, retained drafts, malformed JSON, search/filter/held inspection,
bounded layouts at the three sizes; isolated synthetic native host integration;
TypeScript/Vite and Windows Tauri build; own new debugger native caption/min/max
style check; boundary and diff checks; clean exact recursive checkout and frontend
build/browser validation using the same dependency pins. Hosted CI is optional
and is not dispatched. Physical casting quality is not inferred from these tests.

Evidence is local in `.codex/local-dev/nearcast-debugger-ux-20261026`; exact
checkpoint commits and local-object recursive reproduction are allowed. Terminal
success requires implemented scope and passing blocking checks. Terminal blockers
are missing authority/input, incompatible scope, environment failure or unresolved
verification failure. No formal Gate/release verdict. Continue until terminal
state: true.
