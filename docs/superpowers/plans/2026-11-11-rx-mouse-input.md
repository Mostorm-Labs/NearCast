# RX Touch + Mouse input

## Completed behavior

RX software capability is `["touch", "mouse"]`. Native Windows capture now handles
Mouse Move, five Buttons (including negotiated chords), absolute-position drag,
detent horizontal/vertical Wheel and Cancel alongside real Touch. Promoted
Touch/Pen mouse copies and local window controls are excluded. Actual input types
are the nonempty intersection accepted by the peer, exposed by both the receiver
and control-plane status. A Touch-only peer remains Touch-only; the NA20 legacy
capability fallback does not invent remote Mouse support.

The Windows producer advertises `buttonsMask=31`, `modifierMask=0`,
`allowChords=true`, `wheelUnits=["detent120"]`, `continuousScroll=false`.
Keyboard modifiers and precision continuous scrolling need separate capture
support and are not advertised.

R2 `input-sample-v1` remains unchanged: Touch discriminator 1, Mouse discriminator 2,
one Mouse event per STREAM packet. The local pending queue has a soft limit of 64
samples and merges adjacent same-target Mouse Moves before sequence assignment.
It never merges across Buttons, Wheel, Touch, modifier, target or lifecycle edges.
A poll drains multiple ordered standard frames; overload fences the owner and
closes/releases input rather than dropping a button edge or replaying old input.
Touch and Mouse share the stream sequence and nondecreasing timestamp cursor,
with independent held-contact/button state.

Background/minimize releases held input while retaining stream/requested intent.
Foreground resumes capture without re-enabling; buttons held before re-arming are
not replayed. Coordinate mapping excludes letterboxing and clamps an owned drag.

Production ownership remains NearCast capture/policy -> Axent input contracts and
adapters -> cpp-runtime. WebCast and same-session AXTP routes support either type
or both. TX, protocol registry, cpp-runtime and generated bindings were unchanged.
The previously uncommitted NA20 work is included in this delivery. Validation
before delivery preserved its staging; the user then authorized commit/push.

## Validation

- Full Windows `nearcast` build succeeded in `build-touchback-msvc`.
- Windows affected tests: 11/11 passed (codec, router, peer, owner, Touch/Mouse
  sampling, controls, native message capture, same-session simulated device,
  minimize/resume and monitor switching). The sampling test includes 10,000
  Moves, queue overload, button edges and mixed Touch/Mouse history.
- Standalone Axent tests: 3/3 passed (input route, stream and AXTP adapter).
- Control-plane view check, NearCast/Axent dependency boundaries and diff checks passed.
- Clean recursive validation snapshot built the full receiver and affected targets;
  five key tests passed. All 46 changed source/document files matched that snapshot
  after normalizing checkout line endings, before this completion record was added.
- Validation-only RX snapshot: `5bf3f856d40394258d086c2245eb9e9b0f12ba01`;
  Axent snapshot: `74ff6d7e90f12ebf80388296bbda3534f4c4d634`.
  These are disposable validation commits, not task-branch commits.

Delivery branch: `codex/touchback-rx-joint-debug`, based on
`870848362f1dab1fe5b7efe036db84f9a8e3a770`. Axent input integration is published on
`codex/na20-input-touch-mouse` at `1be4eb527107eb2ddf122525f06448a67976c036`;
NearCast pins that exact dependency commit. Runtime remains unchanged.

Built executable: `build-touchback-msvc/Release/nearcast.exe`.
SHA256: `9078006C3D8257D6879FBF3A438EF082F95ACE1860BD3334E0849CB53783C5A3`.
Evidence: `build-touchback-msvc/na20-debug-20261110/mouse-build.json` and the
referenced build/test/source-comparison logs.

The running receiver was preserved during implementation/validation. The user
then authorized commit/push and switching to this version for Windows/macOS tests;
launch evidence is kept separately with the final executable hash. Automated native capture
and simulated consumer tests passed; physical Mouse end-to-end behavior on a
real NA20/TX consumer remains unverified. Previous physical NA20 Touch tap/drag/
release evidence belongs to the earlier binary and does not establish Mouse PASS.
