# Isolated GStreamer forward-audio alignment guard

This directory preserves the source patch used by the October 2026 Unified
audio diagnostic builds. It does **not** replace the installed SDK, add a binary
dependency to the ordinary NearCast build, or qualify a dependency release.

## Provenance

- Upstream: <https://github.com/GStreamer/gstreamer>, tag `1.28.4`.
- Revision: `b46f881eaa8126eddfd21b5ae5512f8d4ff36255`.
- File: `subprojects/gst-plugins-base/gst-libs/gst/audio/gstaudiobasesink.c`.
- Unmodified file SHA256:
  `C424864A2E804C0292DCC6F6ABF0C68688285042C14511CB2E2A0B56DF7F48DB`.
- The patch changes upstream LGPL-licensed source; the patched library remains
  subject to upstream's license and source-distribution requirements.

Apply the patch from a separate checkout of that exact upstream revision using
`git apply --check` followed by `git apply`. Build the matching `gstaudio` library
with the upstream Windows/MSVC build, preserving the SDK's architecture, ABI and
configuration. Do not copy it over an installed SDK or an active application.
The existing diagnostic DLL's SHA256 is
`5783AB9A06FE22D6632A82C945B1A49A17842F2E1B42FA09E64A0F800F58D9BE`;
this identifies the historical artifact, not a reproducible-build hash promise.

## Defect and deliberately narrow correction

In slaved `RESAMPLE` forward playback, the native alignment correction moves the
start of an output interval, not its stop. A positive correction consuming the
entire interval can therefore produce zero or negative output samples. A negative
count means reverse playback to the ringbuffer, rather than a source gap.

The guard resynchronizes only that invalid forward interval. Ordinary positive
and negative resample corrections and genuine reverse playback remain intact.
It does not change the master clock, playback lead, alignment thresholds or
NearCast's audio focus policy. It does **not** establish what first disturbed the
physical device-clock calibration, nor eliminate all brief audible speed changes.
Those remain open; this is not a complete audio-fix qualification.

## Standalone native regression

`tests/native_audio_alignment` uses the actual `GstAudioBaseSink` render,
slaving and alignment implementation. Only its documented virtual ringbuffer
device boundary is substituted. It needs no audio hardware and is intentionally
separate from default CTest: the unpatched library is expected to fail.

From the NearCast repository root, for example:

```powershell
cmake -S tests/native_audio_alignment -B artifacts/native-alignment-build `
  -DGSTREAMER_ROOT=D:/GitDeps/gstreamer/1.0/msvc_x86_64
cmake --build artifacts/native-alignment-build --config Release
```

Create two fresh staging directories. Copy the built fixture executable into
both, then copy the unpatched and patched `gstaudio-1.0-0.dll` respectively beside
the executable. Keep the matching SDK `bin` on the child process's `PATH` for its
other dependencies. Run each staged executable and retain its exit code, printed
`loadedAudioLibrary` path and the library SHA256. Do not point the patched run at
the unpatched SDK by accident.

Expected oracle:

- Unpatched: exit `1`; forward corrections `481/960/1872` for a 480-frame
  interval produce `-1/-480/-1392`; correction `480` produces no commit.
- Patched: exit `0`; invalid forward intervals commit 480 positive samples.
- Both: valid corrections retain their exact native sample counts, and a true
  reverse segment still commits `-480`.
- A second case uses continuous source PTS and public clock recalibration to
  reproduce the forward sign reversal without a pause, mixer or source PTS gap.

Neither this fixture nor output counters prove continuous audible playback.
Shipping the patch requires a separately reviewed dependency build/package and
real-device regression; ordinary SDK builds do not automatically contain it.
