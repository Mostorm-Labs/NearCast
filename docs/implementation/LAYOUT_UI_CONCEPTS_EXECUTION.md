# Layout and content adaptation UI

Authority: the user's eight accepted annotations and implementation request in
this chat (2026-10-24). Repository: github.com/Mostorm-Labs/NearCast. Trusted
anchor: c76f6ae5a5c01db6d1687fda2fd8660e97b3724f, ancestor of this work.
This supersedes the earlier UI vocabulary/automatic-entry behavior, not AXTP's
published schema. Work is local; no independent Gate result is claimed.

## EXECUTION_CLOSURE_CONTRACT

- Required: slightly translucent square title strip; independent Layout
  (Grid/Presentation), Content adaptation (Fixed/Auto-fit), and Presentation
  view (Sidebar/Focus); replace enabled/back-to-split UI with one selector.
- Required: default Grid with Automatic primary selection. Changing that
  preference or admitting a source while Grid is active never enters
  Presentation. Within Sidebar/Focus, Automatic follows new committed
  admissions; Manual retains primary. There is no separate Focus auto setting.
- Required: Grid double click selects the clicked source in Sidebar. Preview
  double click selects primary, remaining in Sidebar. Main double click uses
  the two existing switches: Focus on/Grid off => Sidebar/Focus; both on =>
  Sidebar/Focus/Grid; Focus off/Grid on => Sidebar/Grid; both off => no exit.
  Focus and native window fullscreen remain independent.
- Required: Layout menu selection takes effect immediately while sources
  exist, restoring a still-valid previous primary or latest admission when
  entering Sidebar. Use current full target/revision fences and the existing
  shared service, not a second mutation path. Empty-source selectors may be
  disabled; a hidden waiting receiver still starts in Grid.
- Required: retain left/right preference and edge double click, audio follow,
  compact centered 84/16 Sidebar geometry, paging, admission/privacy behavior,
  password UI, visibility/fade/drag, patched GStreamer/audio baseline. Content
  adaptation is editable independently; Sidebar rendering remains unchanged.
- Required: layout toast is two lines, heavier Layout and lighter View; Grid
  needs only its Layout line. Preserve the distinct new-source notice.
- Forbidden: new wire fields/enums/methods/events, protocol/generated/dependency
  edits, debugger protocol adaptation, receiver replacement/restart, sender
  manipulation, observation automation, secrets/recordings, push/tag/release.
  Existing wire names stay as legacy projections; full compatibility migration
  is explicitly deferred. Preserve the old explicit disabled capability gate.
- Required verification: policy regression proves default Grid, no automatic
  Grid exit, both primary modes in Sidebar/Focus, restore/target expiry; all
  four gesture combinations; real WebView DOM command/fence/label/selection/
  two-line toast/transparency assertions and native gesture/clip/fade/drag
  regression; layout and audio policy regression; native Release build,
  Unified control/host tests; startup defaults/manager self-tests if touched;
  boundary and diff checks; exact clean recursive checkout/build validation.
- RED oracle: on old policy, Automatic plus committed admissions incorrectly
  enters Presentation from Grid. Observe this failure before production edits.
- Evidence: commands/logs and synthetic UI renders in
  C:/Users/NearHub/.codex/local-dev/nearcast-layout-ui-20261024. A local checkpoint
  and clean recursive source establish reproducibility. Real-device appearance
  and listening remain separate pending human acceptance. Hosted CI optional.
- Terminal success: required implementation and local checks completed with
  accurate limitations. Blockers: authority conflict, missing required input,
  environment blocker, unresolved required regression or new high-impact defect.
- Return policy: continue_until_terminal_state: true.

## Implementation design preflight

The meeting policy remains the primary/admission owner. Grid is represented by
no active primary (legacy `split` projection). Add a remembered primary hint,
validated against current sessions, for the UI selector; never persist it.
UI sends the existing exact-target primary/split requests and P1 preferences.
Content adaptation keeps its existing `layoutMode` wire name and values.
The host passes the applied adaptation and preferred primary to the private UI
frame; no public schema is expanded. Menu/gesture operations serialize through
ControlService and existing runtime-owner fences. Failed/stale operations are
acknowledged, not replayed. New default Automatic must also be reflected in the
existing launch declaration and Launcher defaults, without adding a CLI option.

unresolved_semantic_decisions: []; authority_conflict: false;
verification_conflict: false; package_scope_conflict: false.
