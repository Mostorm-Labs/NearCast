# NearCast LAN discovery local verification — 2026-10-30

Branch: `codex/touchback-webcast`, implementation based on `dfba148`.
Only `_nearcast._tcp` with domain `local.` is registered. WebCast, code-display
and touchback are capabilities of this service. Existing AirPlay discovery
keeps its standard protocol registrations.

## Verified locally

- Windows Release `nearcast`, discovery, local fallback, WebView UI and Unified
  control/host integration targets build with Visual Studio 18 2026 BuildTools.
- Codec, per-peer router, AirPlay capability exclusion and discovery policy tests
  pass. A regression reproduces and fixes integer-version narrowing; empty
  capabilities, malformed typed fields and unexpected credential fields reject.
- Real Bonjour browse, resolve, registration acknowledgement and removal pass.
  HTTPS checks cover normal acknowledgement without secrets, source limits,
  malformed/oversized bodies, foreign Origin and disabled capability rejection.
- Native generated H.264/Opus WebRTC media and cloud/local fallback pass. One
  discovery listener exists with cloud healthy and is reused by local fallback;
  nested receivers do not recursively publish or start further backends.
- Native WebCast prompt tests pass with the media window hidden, generic window
  title, code retirement and shutdown fencing.
- Unified product integration passes the actual HTTPS -> bounded owner queue ->
  UI prompt path, including missing code and in-flight shutdown cancellation.
- AXTP dependency boundary and `git diff --check` pass.

Logs in the implementation worktree's ignored `build-touchback-msvc/`:
`final-build.log`, `final-suite.log` (eight passes before the new owner fixture's
test-configuration failure), `owner-test.log` (corrected fixture passes),
`full-sdk-media-test.log`, `restore-sdk.log`. The owner fixture originally set
`visible=false`, which intentionally disables private display in the existing
UI contract; it now allows prompts while asserting the idle media window stays
hidden. A stopped listener can cancel the last request before an HTTP response;
the fixture accepts that transport cancellation and still requires prompt removal.

## Dependency provenance

No runtime dependency was added. The existing private release tag
`airplay-deps-windows-x64-20260916-nc-msp-02` provides
`nearcast-unified-deps-1.28.4-20261022-r3.zip`. `gh release download` succeeds;
SHA256 `6caa839a231c4a7e686fd517dd386acac42bedaf360626fd1e2128308300aa70`
matches the repository lock. `Restore-AirPlayDependencies.ps1 -RequireSha256`
restored an isolated development SDK in `build-touchback-sdk`.
The old local SDK lacked WebRTC and sender test plugins; the verified archive
contains working `webrtcbin`, `videotestsrc` and `x264enc`, resolving those
environment failures without changing dependency pins.

## Open acceptance boundaries

- Sender session reports 44 JS and 2 Rust tests and a native build; its
  multi-interface endpoint selection and DNS-SD renewal corrections are ongoing.
- Local HTTPS uses an existing self-signed installation identity. Sender retains
  certificate validation; the first untrusted connection fails explicitly.
  An explicit first-device trust journey remains a product decision.
- Computer Use native pipe was unavailable after retry and session reset.
  No sender picker/capture UI or physical two-end casting/touchback pass is
  claimed. Local fixtures and generated media cannot replace that acceptance.
- AXTP formal registry/codec/Axent adoption and later HID rollout remain open;
  branch touchback bytes are not a published AXTP compatibility promise.

Clean recursive checkout/build verification is recorded after reconstructing
the implementation commit with all existing submodule pins unchanged.
