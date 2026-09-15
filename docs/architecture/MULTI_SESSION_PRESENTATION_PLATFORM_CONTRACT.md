# NearCast Multi-Session Presentation Platform Contract

Status: P17 platform-contract authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-15
Consumes:
- `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md`
- `docs/architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md`
- `docs/architecture/MULTI_SESSION_PRESENTATION_RUNTIME_DATA_FLOW.md`
Repository baseline at P17 entry: `5d8973bf8d1af6e6f0ae0e0dfeaff8318fb26c58`

## 1. Purpose and P17 boundary

P17 binds the P14-P16 semantics to the initial Windows realization. It defines the ABI/seam, GStreamer ownership, thread/main-context ownership, D3D11 memory/device domain, dynamic graph mutation, surface lifecycle, audio endpoint behavior, capability probing, and migration/fallback boundaries.

P17 does **not** change product semantics. In particular it does not redefine:

- ingress/presentation capacity policy;
- FIFO replacement and stable-slot behavior;
- centered-grid layout semantics;
- `SingleFocus` / multi-input audio policy;
- same-session A/V relationship;
- protocol-local timing recovery;
- per-pipeline base-time ownership;
- branch-local failure/recovery semantics.

Exact queue depths, latency targets, GPU/CPU budgets, frame-rate limits, aggregator tuning values, and 1/2/4/9/16-session performance thresholds remain P18 authority.

## 2. Current Windows implementation reality that P17 preserves

The current HID GStreamer backend already establishes several valuable platform contracts:

1. video and audio are separate `GstPipeline` instances;
2. both pipelines use one shared `GstSystemClock` while retaining their own base-times;
3. `appsrc` is live, TIME-formatted, non-blocking, and does not auto-timestamp;
4. HID computes an absolute target first and subtracts the active pipeline's own base-time before assigning PTS;
5. video currently keeps decoded surfaces in `video/x-raw(memory:D3D11Memory)` through the D3D11 path;
6. current video startup verifies decoder adapter identity and aligns converter/sink to that adapter;
7. audio currently normalizes to `F32LE / 48000 Hz / stereo / interleaved` before the physical sink;
8. the WASAPI sink is clock-following: `sync=true`, `provide-clock=false`, resample slave mode;
9. video and audio each use a private worker thread and private `GMainContext`; receiver callers do not directly mutate Gst state;
10. the process-wide GStreamer bootstrap is initialized once and deliberately shared by HID and UxPlay/AirPlay.

P17 generalizes these contracts rather than replacing them.

## 3. Common semantic layer versus Windows platform layer

P14-P16 types remain free of GStreamer, Win32, COM, and Direct3D implementation types.

The following must **not** cross from the Windows execution layer into generic presentation ownership:

```text
GstElement*
GstPad*
GstClock*
GstContext*
GMainContext*
ID3D11Device*
ID3D11DeviceContext*
IDXGIAdapter*
HWND
IMMDevice*
```

Generic/product modules exchange plain NearCast values:

```text
SessionKey
TrackKey
RecoveredMediaUnit
PresentationClockTarget
PresentationSlot
SlotGeometry
AudioParticipationState
FenceSnapshot
SubmitResult
PresentationPlatformCapabilities
```

The Windows realization may expose opaque handles/tokens, never raw framework objects:

```text
VideoBranchHandle
AudioBranchHandle
PresentationSurfaceHandle
PlatformPipelineSnapshot
PlatformBranchEvent
```

The exact C++ spelling may change, but ownership must not.

## 4. Windows execution profiles

P17 defines two distinct execution profiles during migration.

### 4.1 `LegacySplitSingleSession`

Purpose:

- preserve the current known-good HID path as a regression oracle and emergency capacity-one fallback;
- permit P16 Slice A/B comparison without multiplying the old backend per session.

Properties:

```text
presentation capacity: 1
video: current split HID GstPipeline (or MF fallback where already supported)
audio: current split HID GstPipeline / current audio path
multi-view compositor: no
multi-input audio mix: no
```

This profile must never be instantiated once per session to emulate multi-view.

### 4.2 `UnifiedPresentation`

This is the target Windows execution profile.

```text
PresentationClockDomainWinGst
    `-- one shared GstSystemClock

VideoPresentationPipelineWinGst
    `-- one product GstPipeline / own base-time
        `-- d3d11compositor
            `-- d3d11videosink / product VideoOutput

AudioPresentationPipelineWinGst
    `-- one product GstPipeline / own base-time
        `-- audiomixer
            `-- normalized output caps
                `-- WASAPI AudioOutput
```

Every session contributes branch bins to these two product pipelines.

### 4.3 No live topology switch between direct and composed output

`UnifiedPresentation` keeps the final compositor/mixer topology even when only one session is currently presented.

P17 explicitly rejects this permanent runtime behavior:

```text
one session -> direct sink
second session arrives -> rebuild/swap graph to compositor/mixer
```

That shape would make the second-session join a product-pipeline topology migration and could interrupt the existing session.

During migration, `LegacySplitSingleSession` remains available for A/B and fallback. Once `UnifiedPresentation` passes P18 single-session regression gates, the product may make it the normal capacity-one path. The legacy profile is then removable; it is not a second long-term architecture.

## 5. GStreamer runtime and capability profile

### 5.1 Process-wide bootstrap

`ConfigureGStreamerRuntime()` remains process-wide and one-shot. NearCast does not call `gst_deinit()` during ordinary product shutdown because HID, product presentation, and UxPlay may share the same process runtime.

Runtime path/plugin/scanner configuration must complete before the first Gst object is created.

### 5.2 Version/capability split

The existing generic runtime minimum may remain compatible with GStreamer 1.22 for legacy/single-session operation.

The target multi-session video capability requires a stronger profile:

```text
MultiSessionVideoCompositor capability:
  GStreamer >= 1.24
  appsrc
  queue
  h264parse / h265parse as required
  d3d11h264dec / d3d11h265dec as required
  d3d11convert
  d3d11compositor
  d3d11videosink
  d3d11compositor.ignore-inactive-pads support
```

Reason: the D3D11 compositor's `ignore-inactive-pads` behavior is required so a newly requested live input that has not produced data cannot become an unbounded latency authority for already-active sessions.

The multi-input audio capability requires at least:

```text
appsrc
queue
audio parser/decoder appropriate to the source
audioconvert
audioresample
capsfilter
audiomixer
compatible WASAPI sink
```

and the aggregator must support inactive-pad isolation.

### 5.3 Capability publication

Windows startup publishes a platform capability snapshot before product admission enables multi-view:

```text
PresentationPlatformCapabilities {
    unifiedPresentationAvailable
    sharedClockAvailable
    maxConfiguredIngress
    validatedVideoPresentationCapacity
    validatedAudioMixCapacity
    d3d11CompositorAvailable
    d3d11MemoryPathAvailable
    audioMixerAvailable
    gstreamerVersion
    gpuAdapterIdentity
    legacySingleSessionAvailable
    failureReasons[]
}
```

`validatedVideoPresentationCapacity` and `validatedAudioMixCapacity` are platform evidence, not product policy. P18 may raise them as larger workloads are validated.

If the configured product capacity exceeds platform capability, NearCast must report the conflict explicitly. It must not silently create multiple independent product windows/pipelines as a substitute for the shared presentation architecture.

## 6. Presentation clock and pipeline base-time contract

### 6.1 Common clock object

Windows `PresentationClockDomain` owns a referenced `GstSystemClock` (or an explicitly approved equivalent monotonic Gst clock).

Both product media pipelines bind to that clock using pipeline clock selection.

The generic layer never receives `GstClock*`.

### 6.2 Base-time remains pipeline-local

The video and audio graph-control owners snapshot their own pipeline base-time after the pipeline reaches its valid running state.

NearCast does not manually force video and audio to the same base-time.

For a mapped media unit:

```text
pipelineRunningTimeTarget
    = PresentationClockTarget.targetClockTimeNs
      - currentPipelineBaseTimeNs
```

The platform `PipelineTimeAdapter` creates the Gst timestamp/segment representation that preserves this relation.

### 6.3 Pipeline epoch rule

A product pipeline rebuild performs this order:

```text
advance pipelineEpoch
  -> reject old execution callbacks
  -> tear down/rebuild pipeline
  -> bind shared PresentationClockDomain
  -> establish new pipeline base-time
  -> publish new PipelineTimeSnapshot
  -> permit current branches to map new targets
```

A video rebuild does not advance `audioPipelineEpoch`; an audio rebuild does not advance `videoPipelineEpoch`.

### 6.4 Segment invariant

A branch-local discontinuity may create a new TIME segment, but the segment mapping must preserve:

```text
gst_segment_to_running_time(buffer PTS)
    == targetClockTimeNs - currentPipelineBaseTimeNs
```

A branch recovery must not reset PTS to zero merely for convenience if that would destroy the absolute presentation relationship.

## 7. Windows thread and `GMainContext` ownership

P17 freezes one structural mutation authority per product media pipeline.

### 7.1 Video graph-control thread

`VideoGraphControl` owns one dedicated Windows thread with a private `GMainContext`.

Only this execution context may perform structural operations on `VideoPresentationPipeline`, including:

- pipeline build/destroy;
- element/bin add/remove;
- request-pad acquire/release;
- link/unlink;
- branch state changes;
- branch flush/segment graph operations;
- compositor pad geometry/alpha/z-order updates;
- video output sink binding/rebuild;
- bus message classification;
- base-time snapshot publication.

### 7.2 Audio graph-control thread

`AudioGraphControl` has the same ownership for the audio pipeline and additionally owns the COM apartment used for default render-endpoint notification/selection where required.

### 7.3 Media feeder execution

Receiver/Axent callbacks do not call `gst_app_src_push_buffer()` directly.

They perform bounded conversion/copy/reference work and enqueue into the session-local bounded ingress queue.

A media-type feeder executor drains current branches fairly and calls `gst_app_src_push_buffer()` with `block=false` semantics.

Required behavior:

- video feeding cannot block audio feeding;
- one Session A full queue cannot prevent Session B from being serviced;
- a feeder never performs `gst_bin_add/remove`, request-pad mutation, or a blocking Gst state transition;
- every push validates branch/session/pipeline fences before timestamping and again before handing the buffer to `appsrc`;
- `GST_FLOW_*` failures are converted into branch-scoped events and do not directly reset the whole product pipeline.

A capacity-one compatibility implementation may physically co-locate feed/control work while behavior remains non-blocking. The multi-session target must preserve fair per-session progress; P18 may choose the exact scheduler/worker-count implementation.

### 7.4 Gst streaming callbacks

Pad probes, sink callbacks, and Gst streaming-thread callbacks may only:

- update atomics/fixed-size rings;
- capture immutable identifiers/timestamps;
- enqueue a fenced platform event.

They may not call Axent, block on NearCast product locks, mutate slots, or synchronously perform product graph recovery.

### 7.5 UI thread

Win32 window creation/destruction, fullscreen/restore, DPI handling, and product overlay/UI remain UI-thread operations.

The UI thread does not perform Gst pipeline state transitions.

## 8. Product video-pipeline realization

Target graph:

```text
VideoPresentationPipeline : GstPipeline
  |
  +-- SessionVideoBin[A]
  +-- SessionVideoBin[B]
  +-- ...
  |
  `-- d3d11compositor
        -> output caps/convert if required
        -> d3d11videosink
```

### 8.1 SessionVideoBin contract

An encoded HID-style branch is realized approximately as:

```text
appsrc
  -> bounded queue
  -> h264parse / h265parse
  -> d3d11h264dec / d3d11h265dec
  -> D3D11Memory-preserving conversion/caps as required
  -> branch staging/block point
  -> ghost src pad
```

The exact internal conversion element placement is an optimization detail provided the branch output satisfies the selected video execution domain.

A decoded-input protocol may instead enter at a later branch point if it satisfies the memory, adapter, caps, timing, and fence contract.

### 8.2 `appsrc` contract

All product branch `appsrc` elements use the same semantic configuration:

```text
is-live = true
format = GST_FORMAT_TIME
block = false
do-timestamp = false
```

NearCast supplies PTS/DTS/duration from the mapper + pipeline-local time adapter.

Queue capacities are P18 values; their existence and bounded/non-blocking semantics are P17 requirements.

### 8.3 Compositor request-pad ownership

`VideoGraphControl` exclusively owns `d3d11compositor` request pads.

A branch never stores a raw request pad outside the Windows platform executor. Generic modules see only `VideoBranchHandle` and presentation-slot geometry.

Request pads are not reserved far in advance. They are acquired only when a prepared branch can begin producing/priming media promptly.

This rule combines with `ignore-inactive-pads=true` to ensure an unready candidate cannot become a latency authority for already-active sessions.

### 8.4 Priming and MediaReady

A branch may be added in a blocked/locked state and synchronized with the parent without making it visible.

The platform may use a downstream block probe/staging point so the first safe decoded/composable frame can reach the branch output without being exposed in the final composition.

A video branch reports `MediaReady` only when the current branch generation has a safe composable frame at the branch-output boundary.

At commit:

- slot/binding generation is revalidated;
- compositor pad geometry is applied from `GridLayoutEngine` output;
- alpha/visibility is committed;
- the branch block is released;
- old victim branch visibility is withdrawn in the same logical cutover transaction.

### 8.5 Geometry

Windows maps `SlotGeometry` to compositor-pad properties such as:

```text
xpos
ypos
width
height
alpha
zorder
sizing-policy
```

GStreamer executes the geometry; it does not choose layout policy.

### 8.6 Video branch detach

Detach order:

```text
invalidate/advance branch or slot fence
  -> stop accepting new media for that execution generation
  -> block branch output
  -> branch-local flush as required
  -> unlink from compositor request pad
  -> release request pad
  -> set SessionVideoBin to NULL
  -> remove bin from pipeline
```

NearCast does not send a branch EOS that is allowed to drain/terminate the product pipeline. Session completion is product control state, not whole-pipeline EOS.

## 9. D3D11 execution-domain contract

### 9.1 One selected GPU domain per video product pipeline

`VideoPresentationPipeline` selects one `D3D11ExecutionDomain`:

```text
D3D11ExecutionDomain {
    adapterIndex
    adapterLuid
    adapterName
    dedicatedVideoBytes
    budgetBytes
}
```

Every hardware-decoded/composited branch must operate on that execution domain or fail explicit capability negotiation.

### 9.2 Normal path remains GPU-resident

The preferred internal video boundary is:

```text
video/x-raw(memory:D3D11Memory)
```

from hardware decoder through compositor to video output wherever supported.

Normal operation must not silently insert a D3D11 download to system memory and re-upload before composition.

### 9.3 Context/device sharing

The Windows implementation uses GStreamer context propagation for shareable device/display context where available, together with explicit adapter/LUID validation.

Raw COM device pointers do not cross into generic presentation modules.

If an element creates its own D3D11 device, its adapter identity must be checked against the selected pipeline execution domain before the branch becomes active.

### 9.4 Input variants

Allowed video branch ingress forms are:

1. encoded H.264/H.265 -> selected-domain D3D11 decoder;
2. decoded `D3D11Memory` already on the selected adapter -> conversion/composition;
3. decoded system-memory video -> explicit `d3d11upload`-class path only when that protocol/platform capability is intentionally enabled.

Cross-adapter D3D11 textures are not silently accepted. V1 either performs an explicitly observable copy/fallback path or rejects that branch capability.

### 9.5 D3D11 device loss

If one branch decoder fails while the shared D3D11 execution domain remains valid, rebuild only that branch.

If the shared device/compositor/output domain is lost, `VideoPipelineSupervisor` performs a video-pipeline rebuild and advances `videoPipelineEpoch`; audio continues.

## 10. Product audio-pipeline realization

Target graph:

```text
AudioPresentationPipeline : GstPipeline
  |
  +-- SessionAudioBin[A] --\
  +-- SessionAudioBin[B] ----> audiomixer
  +-- ... ------------------/      |
                                output caps
                                     |
                                AudioOutput
```

### 10.1 Normalized PCM boundary

The initial Windows normalized mix format remains compatible with the current proven HID path:

```text
audio/x-raw
format = F32LE
rate = 48000
channels = 2
layout = interleaved
```

A protocol/session branch owns decode/convert/resample before this boundary.

A future format change is a platform-profile change and must be observable; it is not protocol-owned product semantics.

### 10.2 Mixer request pads and participation

`AudioGraphControl` exclusively owns `audiomixer` request pads.

`AudioParticipationState` maps as follows conceptually:

```text
Excluded -> no active mix contribution required
Muted    -> contribution may stay attached/consumed, effective gain 0
Audible  -> attached and policy-selected gain > 0
```

The exact use of a branch `volume` element versus mixer-pad mute/volume is an implementation detail, provided product gain semantics remain stable.

For default `SingleFocus`, non-focused session timing must not stall the focused session or the mixer. Inactive-pad isolation is therefore mandatory.

### 10.3 WASAPI output contract

The single physical audio output retains the current stable principles:

```text
sync = true
provide-clock = false
slave method = resample
```

The endpoint follows the shared presentation-clock semantics; it does not become the presentation clock master.

Default endpoint notification/recovery belongs to `AudioGraphControl` / `AudioPipelineSupervisor`, not to individual `SessionAudioBin` instances.

### 10.4 Audio branch detach/recovery

Branch-local source silence, sequence loss, cursor jump, or decoder recovery performs only branch-local flush/segment/rebuild work.

A branch EOS is not allowed to terminate the product audio pipeline.

A physical endpoint/default-device failure may rebuild shared `AudioOutput`/audio pipeline without resetting video.

## 11. Aggregator live-input behavior

Both product aggregators operate as live-input infrastructure.

Required rules:

- inactive/unstarted request pads cannot hold existing sessions at a configured/global timeout;
- request pads are created near actual branch activation, not during long-lived reservation;
- an attached but not-yet-committed branch is blocked/hidden and generation-fenced;
- a muted/excluded audio source cannot become a latency authority for the audible source;
- aggregator latency is measured and reported, not independently added as another product playout-delay budget.

For the D3D11 compositor target this means `ignore-inactive-pads=true` is a required capability, which is why the composed video profile requires the corresponding GStreamer generation.

P18 owns the exact aggregator latency/min-upstream-latency/queue tuning values.

## 12. Bus message and failure classification contract

Each graph-control context owns its pipeline bus handling.

The platform executor maintains an internal element-to-owner registry:

```text
GstObject -> SharedVideo | SharedAudio | SessionVideo(session, branchGeneration)
                           | SessionAudio(session, branchGeneration)
```

Bus handling rules:

- branch parser/decoder/appsrc errors -> branch-scoped recovery event;
- compositor/video-output/D3D11 shared error -> video supervisor event;
- mixer/audio-output/default-endpoint shared error -> audio supervisor event;
- branch EOS -> branch close/detach event, never whole-product EOS authority;
- `LATENCY` -> pipeline-local latency recalculation/diagnostic event, not automatic product lead inflation;
- `CLOCK_LOST` first attempts the smallest valid pipeline/clock rebind; escalation to `PresentationClockSupervisor` requires evidence that the common clock authority is actually invalid.

Every event carries the applicable `pipelineEpoch`, branch generation, session generation, and slot binding generation before it may mutate upper state.

## 13. Surface and window contract

### 13.1 Ownership

NearCast owns the product window/surface lifecycle. GStreamer owns video rendering into the provided video surface but not product window policy.

The target Windows window shape may remain:

```text
NearCast top-level product HWND
  +-- video child HWND / presentation surface
  `-- overlay/UI child/popup HWND(s)
```

### 13.2 Video sink binding

`VideoOutput` binds `d3d11videosink` (or an explicitly selected compatible sink) to the NearCast-owned video surface through the platform layer.

The surface must exist before the sink is allowed to present into it.

A Gst callback may request/observe a surface but may not destroy or recreate the product HWND.

### 13.3 Window changes

Resize, fullscreen/restore, DPI and overlay updates are UI-thread work. Geometry changes that affect the final Gst render rectangle are posted asynchronously to video graph control.

If the video child HWND must be recreated, NearCast rebuilds or rebinds only the smallest output subgraph possible. Current session branches should remain alive when the platform permits.

## 14. Cross-thread lock rule

The following waits are forbidden while holding receiver/session/product registry locks:

- `gst_element_get_state()` waits;
- branch/pipeline NULL/READY/PAUSED/PLAYING transitions;
- WASAPI endpoint rebuild;
- video surface recreation;
- Axent session teardown;
- UxPlay session stop;
- cutover waiting for MediaReady.

Graph-control command submission is asynchronous. Completion is published as a fenced event/future/token, never by calling back into Axent while a Gst lock/state transition is in progress.

## 15. Fallback and migration boundaries

### 15.1 HID capacity-one fallback

Current `GStreamerAvBackend` / `MediaRenderHost` and existing MF fallback remain legal only as `LegacySplitSingleSession` migration/fallback paths.

They must not be instantiated N times for a multi-session product presentation.

A playback-time failure inside `UnifiedPresentation` does not hot-switch one session to an independent MF window/output while other sessions remain in the compositor. It follows branch/pipeline recovery authority.

### 15.2 Multi-view requirement

Configured multi-view operation requires `UnifiedPresentation` video capability.

If `d3d11compositor`/required D3D11 capability is unavailable, the platform reports multi-view unavailable. It does not emulate the feature with multiple native windows.

### 15.3 Audio fallback

If `SingleFocus` is configured and only a validated single-input audio path is available, the platform may report mix capacity 1 while video multi-view remains available.

A product configuration requiring more audible inputs than the validated audio capability must report the conflict; it must not open one physical audio sink per session.

### 15.4 AirPlay migration

Each AirPlay session generation has exactly one product-output ownership mode:

```text
LegacyUxPlayNativeOutput
or
NearCastSharedPresentation
```

It cannot drive both simultaneously.

The legacy UxPlay native-window/audio path remains a migration fallback but cannot participate as one tile inside multi-view.

For `NearCastSharedPresentation`, the AirPlay adapter must provide a valid common branch ingress form and recovered timing before admission. Acceptable future Windows video ingress forms are encoded media or a compatible selected-adapter D3D11 surface; NearCast does not reintroduce the previously rejected generic shared-texture/screen-capture bridge merely to combine windows.

### 15.5 WebRTC helper pipelines

A `webrtcbin`/`rtpbin` helper graph may remain a separate protocol GstPipeline below `ProtocolMediaAdapter`.

Its base-time/running-time is private to protocol recovery. Only recovered timing/media crosses into the product presentation pipelines.

## 16. Startup order

Target Windows startup is:

```text
1. configure process runtime paths / GStreamer bootstrap
2. probe platform capability profile
3. establish NearCast product UI/surface host
4. create PresentationClockDomain
5. start VideoGraphControl and AudioGraphControl
6. create/bind product video and audio pipelines in selected execution profile
7. publish PresentationPlatformCapabilities
8. start receiver providers / accept ReceiverSessions
9. admit/prepare session branches
```

A receiver may exist before its presentation branch, but it cannot directly create product Gst output ownership.

## 17. Controlled shutdown order

P16 shutdown semantics map to Windows as:

```text
1. product marks shutting down / freezes new admission
2. invalidate upper session/binding intake generations
3. stop media feeders from accepting new branch work
4. graph-control threads block/detach branch outputs
5. set product audio/video pipelines to NULL on their owning control threads
6. stop endpoint notification / Gst bus/control loops
7. stop receiver providers / AxentHost / AirPlay runtime as applicable
8. destroy product presentation surface/UI
9. release pipeline/clock references
10. leave process-wide GStreamer runtime initialized until process exit
```

Late callbacks after generation invalidation are diagnostic-only and cannot recreate windows or branches.

## 18. Diagnostics required by the platform contract

Windows must expose at least:

### Runtime/capability

- GStreamer version;
- composed-video capability and failure reason;
- audio-mix capability and validated mix count;
- effective execution profile;
- legacy fallback reason/count;
- selected D3D11 adapter index/LUID/name;
- GPU memory budget/usage snapshot.

### Pipeline

- presentation clock epoch;
- video/audio pipeline epoch;
- video/audio base-time snapshot;
- pipeline state;
- aggregator/output latency snapshot;
- current shared-output recovery state.

### Per session branch

- session/track/stream generations;
- branch generation/state;
- input format/codec;
- negotiated caps;
- memory type;
- mapped absolute target;
- pipeline-local PTS;
- queue/backpressure metrics;
- decoded/presented/dropped counts;
- branch recovery reason/count;
- compositor/mixer request-pad identity (diagnostic token, not raw pointer).

### Surface/audio endpoint

- HWND/surface generation (opaque externally);
- video sink binding state;
- WASAPI endpoint ID/name;
- audio sink `provide-clock/sync/slave` effective state.

Cross-pipeline lip-sync diagnostics reconstruct absolute targets; they never compare raw audio PTS and video PTS as if equal values were required.

## 19. P17 frozen decisions

1. Generic presentation modules remain free of Gst/Win32/D3D11/COM types.
2. GStreamer remains the preferred Windows execution engine for unified multi-session presentation.
3. Process-wide GStreamer initialization is shared and is not torn down independently by HID/AirPlay/product presentation.
4. The current legacy split HID renderer remains a capacity-one migration/regression fallback only; it is not multiplied per session.
5. `UnifiedPresentation` owns exactly one product video GstPipeline and one product audio GstPipeline.
6. Unified mode keeps compositor/mixer topology even with one active presented session; second-session join does not trigger a topology swap.
7. Product video/audio pipelines share presentation-clock semantics but keep independent base-times and pipeline epochs.
8. Composed video requires a capability profile with D3D11 compositor inactive-pad isolation; initial target is GStreamer 1.24+ for this profile.
9. Each media pipeline has one serialized graph-control owner with its own private `GMainContext`.
10. Receiver callbacks enqueue only; they never perform shared Gst graph mutation or blocking Gst state waits.
11. `appsrc` is live/TIME/non-blocking/no-auto-timestamp and receives NearCast-computed timestamps.
12. Media feeding is separate from graph mutation and must preserve fair per-session progress.
13. Video session isolation is a `SessionVideoBin` boundary inside the shared video pipeline, not one product pipeline/output per session.
14. Audio session isolation is a `SessionAudioBin` boundary inside the shared audio pipeline, not one physical sink per session.
15. The normal video path remains D3D11Memory-resident through decode/composition/output where capability permits.
16. One selected D3D11 adapter/execution domain is authoritative for the shared video pipeline; cross-adapter surfaces are never silently accepted.
17. The initial normalized audio mix boundary is F32LE/48 kHz/stereo/interleaved.
18. The WASAPI output follows the shared clock (`provide-clock=false`, resample slave) and never becomes the product clock master.
19. Compositor/mixer request pads are graph-control-owned, acquired near branch activation, generation-fenced, and released on detach.
20. Inactive/unready inputs cannot increase active-session latency merely because a request pad exists.
21. Branch EOS does not own whole-pipeline EOS.
22. Bus errors are classified by element ownership before recovery scope is selected.
23. NearCast owns the product HWND/surface lifecycle; GStreamer renders into the supplied surface but does not own product window policy.
24. Multi-view has no fallback to N independent windows or N complete product pipelines.
25. AirPlay legacy native output and NearCast shared presentation are mutually exclusive per session generation.
26. Protocol helper GstPipelines are allowed below adapters but never export their base-time as product presentation authority.
27. Runtime capability conflicts are explicit and observable; platform shortcuts cannot silently redefine product semantics.

## 20. Handoff to P18

P17 is complete when the implementation can be written without inventing a second platform ownership model.

P18 should now quantify and optimize, rather than redesign ownership. It must establish workload/baseline/target/resource budgets for:

- current legacy single-session HID versus unified one-session compositor/mixer path;
- one-session end-to-end latency and same-session A/V delta;
- compositor cost at 1/2/4/9/16 video sessions;
- D3D11 decoder + compositor GPU memory budget and adapter limits;
- audio mixer cost at 1/2/4/8/16 ready inputs and configured audible counts;
- appsrc/branch queue budgets and fair feeder scheduling;
- request-pad attach/detach/cutover latency;
- branch recovery versus whole-pipeline recovery time;
- system-memory upload/copy penalties for non-D3D11 protocol inputs;
- target hardware capability tiers and rollback/fallback thresholds.

P18 may tune element properties, queue sizes, worker counts, formats, budgets and validated capacity. It may not reintroduce per-session product pipelines, shared audio/video base-time, or protocol-owned final product windows as an optimization shortcut.
