# NC-MSP-02 Implementation Context

## Current trusted position

- Repository: `Mostorm-Labs/NearCast`
- Task anchor: `3b3286e5aff8126c46413ae2242bded2f055963f`
- NC-MSP-00 Verification Foundation: P34 PASS.
- NC-MSP-01 Presentation Semantic Kernel: P34 PASS at the task anchor.
- `src/presentation/` now contains the trusted framework-neutral semantic kernel and is read-only for this task.
- The current product HID path is still `LegacySplitSingleSession`; it remains the default/fallback and comparison oracle.

## Current execution reality to preserve

The existing HID GStreamer path already demonstrates these platform behaviors that NC-MSP-02 must generalize rather than replace:

- video and audio use separate GstPipeline instances;
- both can use one shared GstSystemClock while retaining independent base-times;
- HID maps an absolute target first and subtracts the active pipeline's own base-time;
- appsrc is live/TIME/non-blocking and NearCast owns timestamps;
- the normal video path uses D3D11Memory and validates adapter identity;
- audio normalizes to F32LE/48000Hz/stereo/interleaved;
- WASAPI follows the presentation clock (`sync=true`, `provide-clock=false`, resample slave);
- Gst structural work is owned by private execution contexts rather than receiver callbacks.

Do not move these existing Legacy implementations into the new profile by editing the monolithic Legacy backend. Build additive seams under `src/media/gstreamer/presentation/`.

## Target owner flow

`PresentationClockDomainWinGst`
-> one shared presentation `GstSystemClock`

`VideoPresentationPipeline`
-> one product GstPipeline
-> independent video base-time / video pipeline epoch
-> `d3d11compositor`
-> selected D3D11 execution domain
-> one product video output

`AudioPresentationPipeline`
-> one product GstPipeline
-> independent audio base-time / audio pipeline epoch
-> `audiomixer`
-> normalized mix boundary
-> one clock-following WASAPI output

`SessionVideoBin` / `SessionAudioBin`
-> branch-local build/prime/Ready/Active/detach state inside the shared product pipelines

`VideoGraphControl` / `AudioGraphControl`
-> exclusive serialized structural mutation authority for their pipeline

bounded feeder/ingress seams
-> non-blocking appsrc submission
-> no structural graph mutation
-> fence validation before submission

## Known incomplete boundary

The final Windows Unified execution topology does not yet exist as an additive product-pipeline foundation. This task creates and proves that foundation only. Real HID product ownership migration belongs to NC-MSP-03 and later slices.

## First incomplete action

Before edits, run the frozen `ImplementationDesignPreflight`: inspect the existing GStreamer bootstrap, CMake feature guards, semantic kernel APIs, runtime smoke test, and Legacy split timing seams; record exact new files/types and branch prepare/activate/detach/abort flows. If any semantic or scope decision cannot be resolved from the package/repository, fail closed rather than editing upstream authority.

## Critical non-goals

- no normal HID routing into Unified;
- no LegacySplit removal/rewrite;
- no multi-view enablement or product-capacity promotion;
- no Fresh W0/W1 qualification claim;
- no duplicate generic 300 ms lead;
- no raw Gst/Win32/D3D11/COM types in `src/presentation`;
- no one-complete-product-pipeline-per-session architecture.
