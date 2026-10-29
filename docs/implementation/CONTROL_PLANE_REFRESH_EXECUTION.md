# Control plane contract refresh — execution contract

Authority: explicit user acceptance in this conversation, 2026-10-24.
Repository: github.com/Mostorm-Labs/NearCast. Anchor (ancestor):
ef9b2bbd00e400e240b31dc5619c89a69277d151. Execution branch:
codex/control-plane-contract-refresh. Local development only; no push/release.

## Accepted behavior

- Replace the unpublished Layout contract outright: layoutMode is grid/presentation;
  contentAdaptation is fixed/auto-fit. Remove presentationEnabled from the new
  public settings contract. Primary selection remains automatic/manual and never
  enters Presentation from Grid. Complete withdrawal returns to Grid. Focus and
  native window fullscreen remain independent. Preserve current UI gestures.
- Preserve non-Layout legacy method/event shapes. Untargeted stopSession ends
  all current source connections, including pending AirPlay authentication and
  WebCast share selection, without disabling receivers or rejecting later joins.
  Targeted operations never affect another source. Report acceptance separately
  from completed cleanup.
- Legacy untargeted setMuted is a master output gate, including future sources;
  unmuting restores per-session intent. Targeted audio changes retain exact-owner
  checks. Empty/no-audio input is not equivalent to explicit master mute.
- AirPlay name changes reconfigure discovery safely, without restarting media.
  Name getters return the adopted legacy schema and actual publication state.
  Authentication/lifecycle callbacks publish both truthful aggregate legacy
  notifications and source-specific state. Never infer cancellation from an
  ordinary socket close; secrets remain redacted in general status/logs.
- AirPlay random-password protection, capacity, protocol enablement and profile
  remain startup settings. Fixed PIN and dynamic protocol/capacity changes are
  excluded. Unsupported old setters must not return false success.
- Tauri provides connection/overview, source actions, Layout/content/audio,
  AirPlay and cloud/local backend status with advanced raw protocol inspection.
  Pending/failed/unknown operations are explicit, never automatically replayed.
- Do not modify Launcher. Keep the existing local WebCast implementation and
  cloud/local peer retention strategy. Do not operate the running receiver,
  resume observation, alter the audio clock pipeline or replace patched GST.

## Implementation design preflight

NearCast owns host commands, aggregate legacy projections, auth observations,
and media policy. Axent remains the bus and cpp-runtime the generated schema
mechanism. Change AXTP registry first, generate a frozen fingerprinted input,
then generate runtime artifacts. Do not hand-edit generated files or claim the
development snapshot is a published spec. Preserve existing dirty AXTP work.
Use the common runtime mutex/host command lane for prepare/commit/capture;
never perform native teardown or publication while holding a media callback
lock. Discovery metadata must outlive /info readers and registration callbacks.
Global stop captures a finite boundary; late old callbacks cannot re-admit its
connections, while genuinely new requests remain admissible.

Unresolved semantic decisions: none. Authority/scope conflicts: none.

## EXECUTION_CLOSURE_CONTRACT

Required changes: all accepted behavior above, generated contracts, updated
documentation, meaningful tests and a runnable local Tauri build.
Forbidden changes: Launcher, production receiver manipulation, automatic
restart/observation, dynamic capacity/protocols, audio timing redesign, pushes,
tags/releases, fabricated published versions or hand-written generated output.

Required blocking evidence:

1. AXTP contract generation/consistency, runtime generator drift and source
   fingerprint checks; runtime/Axent affected contract tests.
2. Windows NearCast build and owner tests for Layout transition/reset,
   master/per-session audio, aggregate legacy projections, global stop including
   pre-auth/data-only sources and later joins, mDNS rename during active media,
   auth notifications and prompt cancellation/retry fencing.
3. Affected native/WebView tests and isolated App control integration.
4. Tauri TypeScript/frontend tests, browser/native interaction checks and desktop
   build. Verify raw inspector remains usable alongside typed controls.
5. Dependency boundary, git diff --check, clean exact recursive checkout/build
   using local dependency object pins and the same frozen protocol input.

Hosted CI: optional, not required or dispatched. Real device visual/audio and
third-party client acceptance: corroborative/pending if unavailable, never
inferred from synthetic tests. Evidence stays in the task's local-dev directory;
checkpoint commits and an exact local source reproduction recipe are allowed.

Terminal success requires implemented scope and all executable blocking checks
passing, with exact source identities, commands and logs reported. Terminal
blockers: authority conflict, missing required input, environment blocker,
unresolved verification failure, or newly uncovered high-impact failure needing
a product decision. continue_until_terminal_state: true.
