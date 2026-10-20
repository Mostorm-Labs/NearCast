# Unified AXTP debugger and startup selection

Follow-up startup policy: the BAT now defaults explicitly to Unified; `-legacy`
selects the old host. Canonical EXE flags drop `presentation-` (`--profile`,
`--settings-file`, `--capacity`, `--layout`, `--audio-control`, `--audio-mix`,
`--protocols`), while all seven old names remain compatibility aliases. Fresh
Unified defaults are capacity 1, auto-fit-content, manual/exclusive; saved fields
and explicit overrides retain precedence. Direct EXE profile fallback remains
saved profile, then legacy. The historical validation below describes the
earlier checkpoint; current checks are in `UNIFIED_STARTUP_DEFAULTS_LOCAL.md`.

This follow-up consumes the same verified P0/P1 development snapshot as
`AXTP_P0_P1_LOCAL.md`. It adds no wire contract or media retry/audio policy.
The initial NearCast 840736d / Axent abf98b4 / runtime feb297d checkpoints were
pushed, in dependency order, to `codex/local-cast-control-p0-p1` under the user's
subsequent push authorization. This is a development branch, not a release.

The Tauri debugger now probes capabilities, reads combined P0/P1 snapshots,
selects exact occupied targets, prepares stop/audio and all six single-field
settings patches with explicit persistence, and queries the original asynchronous
operation identity. Counter strings never pass through Number. Feature events
invalidate the cached snapshot; both observed sequence barriers must be covered
before it becomes current again. It does not reconstruct partial feature groups
or replay writes after reconnect, timeout, or a changed runtime.

Only selecting a read template can send immediately. Mutations require an explicit
send. Selecting another/replaced target or refreshing state never rewrites an
already prepared command. New preparation creates a new command ID; unchanged
manual resend retains the same ID for deliberate dedup tests. Raw JSON remains
available for protocol-negative tests and old receivers retain legacy templates.

NearCast already accepts `--presentation-profile unified --presentation-protocols
hid,airplay,webcast`; omitted receivers do not start and `none` keeps only the
presentation/control host. The launcher now provides `-unified` / `-protocols`,
omits incompatible legacy capture defaults, preserves explicit extra arguments,
and rejects Unified with `-d` legacy diagnostics. Both quoted and unquoted comma
lists work despite cmd's batch argument splitting. No startup override is saved
implicitly and no receiver restart is automatic.
The BAT's default explicitly selects legacy to match its capture defaults. Unified
selects the shared native dependency-path setup even for HID/WebCast-only/none;
this prepares loader paths and does not activate disabled AirPlay service.
Optional launcher overrides are empty by default: selecting protocols preserves
saved capacity/layout/audio, and -unified alone preserves saved protocol choices.

The fresh nearcast-only build initially failed Unified UI startup because its
target omitted WebView2Loader.dll. The full build had masked this by copying the
loader from other probe/UI-test targets. A diagnostic copy of that one public DLL
made the same formal App smoke pass. The nearcast target now copies its own
loader after linking. Automatic review rejected cleanup of the diagnostic copy,
so it was retained. Final verification instead starts with a new, absent runtime
output directory, builds only the nearcast target, verifies that it supplies the
loader itself, and reruns the App smoke before building the affected test targets.

Validation on Windows x64:

- `npm test`: existing template/UI checks and new exact-fence, uint64, six-field,
  lock/persistence, independent-barrier, epoch/reconnect and terminal-result cases.
- `npm run build`: TypeScript and Vite production assets.
- `npm run tauri:build -- --no-bundle -- --locked`: Windows release EXE using the
  existing npm/Cargo locks; no package publication or installer invocation.
- `scripts/Test-NearCastLaunchProfiles.ps1`: six protocol sets, direct flag path,
  legacy last-argument override, missing list and incompatible debug mode. Uses a
  placeholder executable and mock launcher; never launches a receiver.
- `UnifiedControlHostIntegrationTest`: real shared host plus AXTP endpoint and
  existing synthetic/native-media integration, extended with six actual startup
  combinations. Disabled provider objects/services remain stopped, and actual
  receiver state agrees with activeStartup. Uses loopback ephemeral ports, fake
  WebCast signaling, non-advertised AirPlay and fixture-only HID projection.
- Browser UI against an independent all-disabled formal App: persisted/live
  layout, persisted/pendingRestart capacity, query, disconnect/reconnect and
  original result recovery. Exactly two writes remained two after reconnect;
  two field overrides persisted and no startup profile/protocol override was saved.
- Dependency boundary, committed diff whitespace and clean recursive checkout.

Local build/evidence root:
`C:/Users/NearHub/.codex/local-dev/nearcast-debugger-20261020`.
The debugger uses an isolated Cargo target/toolchain; no global PATH or toolchain
configuration was changed. Its local artifact and hashes are recorded there.
Native integration and UI peer verify the actual public patched GStreamer audio
library SHA256
`2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B`.

The UI peer received guarded WM_CLOSE after PID/path/birth verification and was
observed exited. Its cross-process cleanup helper did not retain an exit-code
handle; exit code is recorded as unknown, not fabricated as zero. The helper's
DateTime deserialization guard failure and corrected cleanup are separate from
product failures. Existing formal App same-process shutdown and native host
teardown coverage remain in the original local report.

No current user receiver, identity or casting source was operated. The stopped
automatic observer was not resumed. Physical per-route audio/video acceptance
and the existing intermittent test/media issues remain as recorded in the P0/P1
report. Final clean-checkout result and commit identities are in the local
follow-up evidence index; a passing software test is not actual AV acceptance.
