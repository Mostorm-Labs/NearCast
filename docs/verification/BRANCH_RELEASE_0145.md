# v0.1.145 branch release verification

Scope: `codex/local-cast-control-p0-p1`, Windows x64, Unified receiver,
ControlPlane WS Debugger and Tools Manager. This is a branch alpha, not a main
promotion. Latest codex-develop was merged rather than rewriting published
feature history. No user receiver was restarted and automatic observation
remained disabled.

## Reproducible inputs

Run `scripts/Set-UnifiedBuildInputs.ps1` before configuring. It restores and
verifies the tracked development protocol archive, exports `AXTP_SPEC_PATH`
and pins the dependency archive from
`resources/dependencies/windows-unified.lock.json`. Configure with
`-DAXENT_AXTP_SPEC_ROOT="$env:AXTP_SPEC_PATH"` and both
`NEARCAST_ENABLE_AIRPLAY_UXPLAY` / `NEARCAST_ENABLE_HID_GSTREAMER` enabled.
The formal runtime release lock is unchanged; the development snapshot is
explicitly unpublished. Restore checks the exact patched audio library and
Unified/WebRTC factories, including on a cache hit.

All recursive dependency commits are published. UxPlay's pinned commit is on
both the Gitee origin and GitHub mirror; CI can use the mirror when Gitee is
unavailable. A fresh recursive checkout must reproduce these pointers without
copying local Git objects, identities, WebView profiles or receiver settings.

## Local evidence and executable checks

Evidence root on the development machine:
`C:/Users/NearHub/.codex/local-dev/nearcast-branch-release-20261022/evidence`.
Failures and subsequent diagnoses are retained alongside successful logs.

- `cmake --build <build> --config Release --parallel`: full native build.
- `ctest --test-dir <build> -C Release --output-on-failure`: 86/86 passed
  before final package-path fixes. The eight affected App/WebView/drag/password
  tests passed after those fixes (`native-portable-affected-ctest.log`). Final
  source also requires the clean-checkout and hosted full-suite gates below.
- Corrected the HID test fixture's exact hotplug-window owner and asynchronous
  observation predicate, without changing product retry semantics. Five
  consecutive targeted runs passed (`hotplug-fixture-ctest.log`). Earlier
  scheduler-dependent failures remain in the evidence.
- `scripts/Test-AxtpDependencyBoundary.ps1`, `git diff --check`,
  `scripts/Test-NearCastScriptTools.ps1` and install-prerequisite checks passed.
- Runtime version/source-mode checks and generated-artifact drift checks
  passed against the frozen development input. Formal release-lock regression
  is distinct from development-snapshot validation.
- `tests/native_audio_alignment` builds against the pinned SDK and passes its
  native regression. The dependency policy's wrong-patch rejection also passes.
- Debugger: `npm test`, `npm run build`, `npm run test:browser`,
  `npm run test:native`, `npm audit --audit-level=high`, and the locked Tauri
  Release build passed. The audit reports zero vulnerabilities. Desktop smoke
  exercises only the new tool, without connecting to the user's receiver.
- Tools Manager: `--self-test-launch-options`, `--self-test-run-args` and
  `--self-test-ui` passed. Persistence uses isolated test directories.
- The actual packaged App passes control/settings-save/reconnect integration
  with developer SDK paths removed (`packaged-native-final.log`). Each fixture
  uses its own settings, WebView profile and loopback port, with all receiver
  protocols disabled. Initial missing DLL and WebView loader failures led to
  explicit owned-runtime bootstrap fixes; compiling alone did not detect them.

## Clean and hosted gates

The release procedure requires an independent clean recursive checkout/build,
the full hosted Windows Build workflow, then an immutable tag on that exact
validated remote branch tip. Windows Build rehearses receiver ZIP, script-tools
ZIP and MSI creation, native audio and full CTest, frontend/desktop tools,
provenance and SDK-free packaged-runtime control integration before the tag is pushed.
Windows Release repeats these checks and publishes alpha assets plus matching
backend upload metadata. CI run URLs and final source SHA are recorded in the
delivery evidence after execution; this document does not predeclare those
gates successful.

The first hosted preflight (run `39668677982`) stopped at VS 2022 error C2026:
the presentation WebView page exceeded that compiler's wide-literal limit.
The page is now concatenated from smaller runtime strings. A byte-equivalence
check confirmed identical HTML/JS; the native WebView regression and script /
boundary checks passed locally. The failed run remains evidence, and the
corrected source must pass a new hosted preflight before tagging.

Run `39671882701` subsequently passed the full hosted native suite, but the
product-output App integration could not start on that VM. The independent
read-only Windows Host Facts run `39675830751` confirmed no sound devices and
`GetDefaultAudioEndpoint` result `0x80070490`. Hosted console tests therefore
use the explicit `UnifiedControlHostIntegrationTest --console-fixture` mode:
the real shared host, store, control service and Axent endpoint, with synthetic
media sinks. The packaged-runtime check copies only public runtime files into
an isolated fixture directory and uses those files without SDK paths. The
fixture is not shipped, and no synthetic switch is added to the product App.
Actual product-output App/packaged-App integration remains separately verified
on the development machine with a real output device. Hosted synthetic results
do not assert product WASAPI output or physical display quality.

The same run also exposed exhausted GitHub Actions attachment storage. Temporary
Actions ZIP/evidence uploads are best effort with an explicit job-summary
warning and shorter retention. Native/test/package commands, mandatory Release
asset uploads and backend uploads stay fatal on failure. Text workflow logs
retain the results when optional attachments cannot be stored. Existing
artifacts are not deleted by this release task.

## Limits

### Publication blocked at the immutable v0.1.145 tag

Release run `39681898043` passed 85/86 tests and stopped before creating a
GitHub Release. `PresentationControlsWebViewTest` found a real visibility race:
native z-order repair can synchronously reenter the UI with WM_CLOSE while an
older Refresh is still running; that older refresh then displays an admission
which the operator already hid. A second deterministic case closes the window
inside ShowWindow itself, before the outer native show commits. Both original
failures are retained in `reentrant-close-red.log` and `reentrant-show-test.log`.

The correction keeps operator-consumed admission identities separate from the
refresh snapshot, and fences native visibility work with an operator revision.
Closing/minimizing captures current published and committed identities; a stale
outer refresh reasserts the newer hide/minimize request. Automatic idle hiding
does not consume later admissions, and a genuinely new session generation can
still wake the receiver. Tests deliver both reentrant message orders on owned
native windows without sleeps or product-only test hooks. The v0.1.145 tag is
retained unchanged and unpublished; a replacement version requires the user's
choice under the repository release policy.

Synthetic media, test doubles and isolated control integration do not establish
physical four-source audio/video quality or eight-hour coverage. Existing
real-device observations keep their original scope. No firewall installer was
executed against the user's system; MSI rules are built and structurally
verified for application-owned Domain/Private TCP and UDP traffic only.

### Repair preflight: HID test synchronization

Run `39685777572` passed the corrected native visibility regression, but stopped
at 85/86 because `EmbeddedAxentSourceTest` asserted an acquired media lease as
soon as `hidReconnects` increased. That field counts attempts: the reconnect
worker records it before acquiring and committing the lease. An existing
lease-acquire barrier reproduces the same failure deterministically with
unchanged product code (`recovery-race-red.log`).

The test now waits for both the attempt count and acquired lease in one flow
snapshot within the original three-second bound. The same readiness predicate
is used by the idle-arrival and arrival-before-cleanup fixtures. The recovery
case explicitly holds the existing barrier, proves that an attempt without a
lease is not ready, releases it, and still verifies a new media generation and
key-frame latch reset. No production HID, retry, wire or timeout policy changes.
Original cloud failures remain retained; they are not erased by a rerun.
The corrected test passed five consecutive runs in 119.51 seconds
(`recovery-race-green.log`); the dependency boundary and whitespace checks passed.

The user has selected v0.1.147 as the replacement branch test version. No tag
will be created until the corrected source passes the required release gates.

### Clean W4 fixture: admission order

The clean `a1dbd2c` full run passed 85/86; its W4 retention assertion assumed
that the first submitted branch would also be first to complete MediaReady.
Independent native branch readiness can reorder those commits. Forcing the
initial order to 1,0,2,3 reproduced the exact assertion: expected `w4-0`, oldest
slot occupant `w4-1`, retention request `w4-1` (`w4-readiness-red.log`). The
product retained the actual FIFO victim correctly.

W4/W9/W16 FIFO fixtures now wait for each expected slot admission before
submitting the next initial receiver. W4 also waits for all four audio branches
before checking its complete initial grid. Existing shared-pipeline identity,
survivor fences, concurrent feeder progress, audio cutover, retention and
recovery assertions remain intact. No production admission or media behavior
changes. The superseded cloud run `39689484738` was canceled before tagging;
the clean failure and controlled-order reproduction remain evidence.
The corrected native test passed five consecutive runs in 93.26 seconds
(`w4-readiness-green.log`); boundary and whitespace checks also passed.

### Hosted caption input investigation

The clean `3dccf8a` full run passed 86/86 in 361.43 seconds. Hosted run
`39690873712` passed 85/86, including the visibility, HID and FIFO corrections,
but the normal touch drag case reported no native movement after successful
injection. Mouse normal/fullscreen/maximized cases passed in that same process.
This is retained as unresolved evidence, not classified as an environment-only
failure or hidden by rerunning the release.

Test-only window-procedure and message-queue observers record pointer delivery,
flags, cancellation and target classes solely for the fixture's own native
windows. `Windows Caption Input Diagnostics` builds and repeats only that
fixture on the hosted Windows image; it cannot qualify or publish a release.
A local controlled UI-queue delay did not reproduce the hosted failure, so no
product change is justified from that hypothesis. The existing full release
gates remain unchanged; at that checkpoint v0.1.147 remained untagged.
Local window-procedure observation passed ten consecutive complete drag runs
in 196.52 seconds (`drag-observer-repeat.log`); the additional queue observer
build and drag run passed separately (`drag-queue-observer-test.log`). These
passes do not erase or explain the hosted failure.

Hosted diagnostic `39694334579` passed ten consecutive complete drag runs.
The original hosted cause still cannot be inferred from those passes. A
separate deterministic test-harness defect was demonstrated by pausing only
the owned fixture's UI queue until 400ms after touch UP injection. The old
100ms sleep then asserted unchanged bounds while `native touch-up processed
at position assertion=0` (`drag-delivery-red-2.log`). The first attempt instead
failed the foreground-ownership precondition and was not counted as this
reproduction (`drag-delivery-red.log`).

The harness now waits for the same fixture's window procedure to complete UP
before inspecting native bounds. The injected gesture, immediate-drag policy,
normal/fullscreen/maximized and faded-strip assertions are retained, and a
400ms queued-input case guards the missing-delivery-fence regression. Failed
delivery still fails with the owned-window pointer trace; there is no skip or
retry to turn a missing input event into a pass. Production dragging is
unchanged, and no claim is made that this proves the original hosted cause.
The completion-fenced test, including its controlled delayed queue, passed
three consecutive runs in 56.92 seconds (`drag-delivery-green.log`); dependency
boundaries and whitespace checks passed.
