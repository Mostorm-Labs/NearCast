# Bounded audio pipeline diagnostics

This branch collects bounded diagnostic evidence and defaults shared product
audio output to clock slaving NONE following the three-protocol comparison.
Mixer behavior, the shared master clock, sample-format/rate normalization, queue
limits, gains and source recovery stay unchanged. The existing GStreamer 1.28.4
forward-interval alignment correction remains required.

## Buffer ownership and the hypotheses under investigation

```text
protocol/provider queue -> product ingress -> appsrc internal queue
  -> GstQueue -> decoder -> convert/resample -> normalized PCM
  -> audiomixer / GstAudioAggregator -> convert/resample -> sink input
  -> GstAudioBaseSink clock slaving -> ringbuffer rate conversion -> device
```

Product audio ingress defaults to 16 buffers / 2 MiB per branch. The feeder
removes admitted buffers round-robin and pushes them into `appsrc`. `appsrc`
uses explicit product PTS, `is-live=true`, `do-timestamp=false`, `block=false`.
NearCast currently has no `enough-data` consumer and does not set a leaky policy.
The appsrc byte threshold is therefore advisory, not an enforced memory/latency
bound. The native fixture demonstrates a 4096-byte threshold with 16384 bytes
queued. This establishes a possible accumulation mechanism, not that it caused
the reported recording defect.

The next GstQueue is separately bounded at 16 buffers / 2 MiB, time limit zero
(disabled), non-leaky. Its backpressure can stop the appsrc streaming task while
the product feeder continues adding to appsrc. A bound at product ingress does
not transfer to this intermediate queue. Audio packet duration and encoded byte
size vary by codec, so neither 16 buffers nor 2 MiB is a fixed latency in ms.

Each decoded branch normalizes to F32LE / 48 kHz / stereo. The shared live mixer
aligns inputs on their running-time segments, with inactive pads ignored. Its
actual output block duration, alignment threshold, discontinuity wait and
latency are recorded rather than inferred. `samples-selected` records each
input's current position/size/output offset using the public aggregator API.
Silence/GAP insertion and late input placement must be checked with these PTS
and segment records, not inferred from increasing output counters.

There is no explicit queue between mixer and WASAPI. Conversion/resampling and
the audio sink's ringbuffer follow it. Product policy selects GstSystemClock as
the shared master, with `provide-clock=false` and `slave-method=NONE` on the
sink by default. The prior RESAMPLE policy can change the ringbuffer output
frame count even when mixer output and sink-input PCM match. This was observed
during the first HID capture. The short three-protocol NONE comparison below
tests this output-slaving hypothesis separately from mixing.

WebCast additionally has a leaky RTP queue (64 buffers / 2 MiB), Opus decoding,
conversion to S16LE / 48 kHz / stereo and an appsink (8 buffers, dropping).
Its helper/provider handoff queues precede product ingress. Extra taps capture
the actual Opus decoder output and normalized handoff PCM. Their PTS belongs to
the WebRTC helper clock domain, not the shared product pipeline.

## Explicit activation

Set these variables **only for a newly launched diagnostic receiver**:

```powershell
$env:NEARCAST_AUDIO_CAPTURE_DIR = 'C:/Users/NearHub/.codex/local-dev/audio-captures/webcast-single'
$env:NEARCAST_AUDIO_CAPTURE_SECONDS = '60' # 1..120; default 60
# Launch the prepared diagnostic receiver using the normal source/capacity options.
# Restore/clear these variables in this shell after launching it.
```

An absent or empty capture-directory variable means no recording/probes. An
empty seconds variable uses the default limit. `--hid-media-diagnostics`
alone does not record PCM. One shared recorder/budget is used by the product
graph and WebRTC helpers. Each run creates a fresh directory protected for the
current user and SYSTEM. There are no source names, passwords, pairing codes,
tokens, SDP/ICE or identity/key files in these records. Actual PCM is sensitive
local data and must not be committed or uploaded automatically.

The writer has a 512-block / 8 MiB PCM queue (plus bounded metadata), a 256 KiB per-block limit, a default
256 MiB total admission budget including metadata allowance, and a wall-clock
deadline that also expires while idle. Streaming callbacks use nonblocking
admission; disk I/O runs on a separate thread. Rejected capture blocks are
counted as evidence loss, with separate invalid-record, byte-capacity,
slot-capacity and exception counters. Stop joins the writer and fences late callbacks.
Rejoining a source does not rearm the existing capture deadline.

## Recorded points

### Explicit clock-slaving comparison

An absent or empty `NEARCAST_AUDIO_CLOCK_TRIAL` defaults to
`GST_AUDIO_BASE_SINK_SLAVE_NONE` on the shared product audio output.
`none` explicitly selects the same default; `resample` opts into the prior
RESAMPLE policy for comparison. Other values reject audio graph construction.
No installed settings are saved. The selection applies to a newly launched
receiver and is independent of PCM capture activation.
The same policy covers NearCast/HID, WebCast and AirPlay after their product
audio branches converge. The shared system master, `sync=true`,
`provide-clock=false`, normalization, mixer gains and buffer limits stay fixed.
This disables output clock-rate compensation, not format/rate normalization.
Capture expiry does not revert the policy or stop the receiver.

`sink-config` reads back the effective slave method, sync and clock ownership
for every pipeline epoch. Verify this record rather than just the launch
environment. Use separate bounded captures and a single audible source for
each protocol. Compare native input/output frame counts and actual PCM, and
record human listening feedback. The short-term NONE audio improvement does
not establish long-term device drift or AV synchronization.

| Stage | Meaning |
| --- | --- |
| `webcast-opus-decoded` | Actual Opus decoder output; helper clock domain |
| `webcast-handoff` | Normalized PCM before appsink handoff; helper clock domain |
| `decoded` | Product decoder output (or PCM identity for WebCast) |
| `before-mixer` | Normalized per-branch PCM, before mixer gain |
| `mixer-selection` | Input position/size/output offset selected by the aggregator |
| `after-mixer` | Shared PCM output including mix gain/GAP/silence |
| `sink-input` | PCM entering WASAPI sink, **before** internal clock slaving |
| `device-request` / `device-return` | Native ringbuffer requested input/output frames and consumed frames |
| `device-ringbuffer` | Actual post-rate-conversion PCM written to native ring memory, or explicit skipped region |
| `buffer-levels` | 100 ms product-ingress, appsrc and GstQueue occupancy, including stalled periods |
| `device-clock` | 100 ms device progress, delay and calibration numerator/denominator |

Records carry host monotonic time, integer PTS/DTS/duration/running time, buffer
flags, segment changes, format/rate/channels/layout, frame count, pipeline and
branch generations. Source branches use opaque numeric IDs. Shared output has
no single source identity. Never subtract cumulative counts from different
units, sessions or generations to claim loss.

`audio.pcm` contains original captured bytes. `records.jsonl` gives exact byte
offsets, lengths and format for each block; planar decoded PCM is stored plane
by plane. `capture.json` marks activation. `summary.json` appears when the
writer finishes; absence indicates an interrupted/unclosed capture. A summary
with rejected blocks or I/O failure is incomplete evidence.

```powershell
python tools/analyze_audio_capture.py '<capture-directory>' --output '<report.json>'
```

The analyzer validates byte ranges, separates epochs/branches/segments, reports
PTS/sample-duration disagreements, queue peaks and device frame ratios. It
does not concatenate missing data into supposed continuous audio or claim an
audible-quality result. Signal alignment/frequency comparisons use original
PCM and must respect each clock domain.

## Isolated native diagnostic library

The ordinary patched SDK has no post-slave PCM hook. With that library, records
explicitly say `device-hook-unavailable`; sink-input data is never called device
output. For all four boundaries, use the separately staged diagnostic library.

Extract the pinned `gst-plugins-base-1.28.4.tar.xz` documented in
`third_party/patches/gstreamer/README.md`. Apply the existing forward-interval
patch first (`git apply -p3` against the standalone archive), then
`0002-opt-in-audio-diagnostic-hook.patch` (`git apply -p1`). Copy
`audio-diagnostic-hook-v1.h` beside `gstaudioringbuffer.c` and build gstaudio with
the same MSVC/SDK/Meson options documented there. Both patches retain upstream
LGPL licensing. This optional hook adds no exports or class-layout changes.

The native callback observes real commit requests and the existing copied
output bytes. It does not replace ringbuffer commit, resample or skip logic.
The callback context stays attached for the ringbuffer lifetime; its recorder
rejects data after the deadline/stop. The fixture compares captured bytes with
actual native ring memory at 480→480, 480→432 and 480→528 frames, using a virtual
device. Device-ring PCM is still scheduled output, **not hardware loopback**.

Keep this library in a separate diagnostic package/runtime. Do not replace an
installed SDK, dependency lock/release asset, or the running receiver's DLL.
The SDK library pin remains
`2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B`.

## First real session

After an explicit receiver switch, use one audible source and repeat the same
short music segment for NearCast/HID, WebCast and AirPlay in separate captures.
Record which source was audible and any perceived defect time. Compare the
first point where PCM/time changes, queue occupancy, discontinuities and native
device frame ratios. Synthetic tests, build success and the independent
appsrc experiment do not close the user's real audio-quality report.

## Local three-protocol comparison, 2026-10-23

The diagnostic receiver was built on the current UI baseline (`34327af`) with
the existing GStreamer 1.28.4 forward-interval patch and the optional native
capture hook. Each protocol was tested in a separate bounded capture with one
audible branch at unity gain. Read-back confirmed `slave=NONE`, `sync=true`,
`provide-clock=false`, and the unchanged shared GstSystemClock. The user
reported natural playback for NearCast/HID, WebCast and AirPlay.

| Protocol | Fully comparable non-silent native commits | Changed frame counts / PCM |
| --- | ---: | ---: |
| NearCast/HID | 4242 | 0 |
| WebCast | 2869 | 0 |
| AirPlay | 3438 | 0 |

Every comparable commit retained 480 input and 480 output frames, with identical
PCM. In the earlier HID RESAMPLE capture, 379 of 1541 non-silent commits changed
frame count (observed output range 417..537). These are per-run comparisons of
the sink input with its scheduled native output, not waveform comparisons of
different recordings. Mixer output and sink-input PCM also matched within all
three NONE captures. All capture writers closed without rejected records or
I/O failures; they reached the shared byte budget after approximately 61..65
seconds, rather than recording the full 120-second maximum.

Three WebCast transactions (four skipped regions) and four AirPlay transactions
(four skipped regions) contained explicit native skipped-output records and
were excluded from the full-PCM comparison. AirPlay segment changes were kept
separate. Neither this exclusion nor the natural-listening reports establish
uninterrupted or long-term correct playback. The capture observes scheduled
ring memory, not hardware loopback.

The result strongly implicates output RESAMPLE clock slaving in the reported
modulation. Following this comparison, NONE is now the shared product output
default; downstream launches need no environment override to use it. Set
`NEARCAST_AUDIO_CLOCK_TRIAL=resample` only to reproduce the prior policy.
Long-duration device/master drift and AV sync, pause/resume, reconnect,
output-device changes and the retained skipped-output evidence still require
qualification. Changing the default does not expand the listening verdict to
those untested cases. Private PCM, machine-specific runs and raw recordings
are not repository artifacts.
