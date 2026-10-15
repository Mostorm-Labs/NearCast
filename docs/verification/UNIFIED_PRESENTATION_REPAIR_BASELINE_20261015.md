# Unified presentation repair baseline 2026-10-15

Scope: local source/test preservation before the separately planned AirPlay
integration. Parent revision: `eb7b4475de483a0f023480c9da76557437271d19`.
No default-profile promotion, dependency release or hardware Gate verdict.

## Preserved changes

- Track-local discontinuity/segment recovery, retaining shared mixer time and
  unaffected track mappings; force-live shared aggregators survive idle inputs.
- Explicit video-close presentation withdrawal, first-free slot reuse,
  remaining-view full-canvas placement and fixed two-view 50/50 regions.
- Fixed canvas negotiation and contain/center sizing; opt-in bounded timing and
  read-only decode/mixer/sink/clock diagnostics.
- Receiver, mapper, topology, segment-recovery, reconnect and compositor-pixel
  regressions. See the [size adaptation note](../implementation/UNIFIED_PRESENTATION_SIZE_ADAPTATION.md)
  for the separate dynamic PAR-only limitation.
- The isolated native [forward-alignment patch and fixture](../../third_party/patches/gstreamer/README.md).
  Only source and reproduction are tracked, not DLLs, SDKs or captured media.

## Fresh Windows verification

Run on 2026-10-15 with MSVC 19.51, CMake/CTest, Release, and the local Windows
GStreamer MSVC x86-64 SDK. Commands retain existing test timeouts:

```powershell
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
./scripts/Test-AxtpDependencyBoundary.ps1 -RepoRoot .
git diff --cached --check
```

- Main build succeeded; full CTest **39/39**, 99.89 seconds.
- The final Windows foundation fixture additionally passed three consecutive
  runs (`ctest --repeat until-fail:3`), 50.64 seconds total.
- Independent recursive checkout at the same parent, pinned nested submodules,
  candidate file SHA256 equality and rebuilt Windows targets: **5/5** affected
  tests, 52.39 seconds; boundary and whitespace checks succeeded there too.
- Native standalone fixture was freshly built from its tracked source:
  unpatched source-built DLL exit `1`, isolated patched DLL exit `0`.
  Forward invalid intervals become positive; ordinary corrections and genuine
  reverse output remain intact. Patch applies to the recorded upstream source
  SHA256; its text is normalized to LF for `git apply`.

The first full run had one failure in
`PresentationWinGstExecutionFoundationTest` at the W2 topology assertion.
The test waited for two video sessions and one audible session, then immediately
required two active audio branches. A deliberately delayed B audio input
reproduced that premature assertion with `audioActive=1`. The final fixture
keeps that late-audio order, checks the intermediate state, submits B audio and
waits for both branches before the unchanged topology assertions. The existing
5-second condition timeout is unchanged; no product code or playback threshold
was changed for this test synchronization repair. Initial failure and diagnostic
runs are retained, not substituted by the final green run.

Local raw evidence: `artifacts/airplay-unified-plan-20261015-1754/`, including
initial/final CTest, independent-checkout identities/builds, native red/green,
patch source and boundary checks. These local logs are not a published review
bundle. The running isolated test application was neither restarted nor replaced.

## Remaining limits

The native audio guard remains an **isolated dependency patch**, not something
ordinary SDK builds automatically acquire. Packaging/promotion is separate work.
Brief audible acceleration/distortion and its initial clock trigger remain open;
counter progress or this synthetic native fixture does not prove continuous
audible output. Dynamic PAR-only converter pixels are also not qualified.
Prior manual two-device observations do not qualify all 4/9/16 capacities.
AirPlay Shared output and same-name concurrent senders are planned, not yet
implemented by this repair commit.
