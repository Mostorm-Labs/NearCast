# NC-MSP-02 Implementation Context - P31 Repair / P33 Resume

## Current trusted position

- Repository: `Mostorm-Labs/NearCast`
- Task anchor: `3b3286e5aff8126c46413ae2242bded2f055963f`
- Original P31 package: `1b596fc4576e4299b198432a0dcb33848777a3a5`
- Accepted implementation revision: `32cce9435c3d330281c13a1d515b30a62608e552`
- NC-MSP-01 remains P34 PASS.
- P14-P20 and P30 remain trusted; this repair does not change Authority or Verification Design.

## Why P31 was repaired

The original package froze `audiomixer` as a required Unified runtime capability but did not bind or authorize repair of the external AirPlay/GStreamer dependency artifact that supplies runtime factories. Hosted run `35006669399` restored the official dependency ZIP successfully, built the Windows Release target successfully, then failed `PresentationWinGstExecutionFoundationTest` and `GStreamerRuntimeSmokeTest` because the packaged runtime could not satisfy the Unified capability profile.

This is classified as `TASK_PACKAGE_DEFECT` owned by P31, with operational blocker `MISSING_REQUIRED_INPUT`. It is not a P20 defect and does not invalidate the implementation already materialized at `32cce943...`.

## Accepted resume cursor

Preserve the implementation revision `32cce9435c3d330281c13a1d515b30a62608e552`. Do not replay NC-MSP-02 from the task anchor. Inspect only descendants after this cursor.

Completed through the cursor:

- additive Unified Windows/GStreamer foundation implementation is committed;
- source delta is inside the original authorized production scope;
- local Windows Release build was reported PASS;
- local CTest was reported 33/33 PASS;
- local presentation verification was reported 72 assertions PASS;
- hosted Windows Release build completed before hosted CTest reached the dependency capability failure.

## First incomplete action

Provision a new exact NearCast AirPlay/GStreamer dependency release asset without mutating the old 2026-08-14 asset in place. Keep GStreamer 1.28.4 and preserve existing payload contents except additions/supporting files required for the frozen capability profile. The restored runtime must make `gst-inspect-1.0.exe` succeed for `aacparse`, `d3d11compositor`, and `audiomixer`.

Then update the repository Actions variables `NEARCAST_AIRPLAY_DEPS_URL` and `NEARCAST_AIRPLAY_DEPS_SHA256` to the exact new asset identity and rerun hosted Windows verification.

## Existing hosted observation

The same hosted run also saw `EmbeddedAxentSourceTest` fail physical-session recovery even though local execution reportedly passed. Do not weaken or skip it. The frozen full-CTest requirement already covers it. Rerun after dependency repair; if it is reproducible, return a distinct frozen-verification blocker for classification.

## Critical non-goals

- no change to P14-P20/P30 Authority;
- no lowering of the `audiomixer` requirement;
- no direct-audio-sink workaround;
- no normal HID routing into Unified;
- no LegacySplit removal/rewrite;
- no multi-view or product-capacity promotion;
- no Fresh W0/W1 qualification claim;
- no edit of `EmbeddedAxentSource.cpp` under this repaired package.
