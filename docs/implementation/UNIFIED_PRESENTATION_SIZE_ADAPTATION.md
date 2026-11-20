# Unified presentation size adaptation

Implementation repair note, updated 2026-11-18. This documents the size contract for
the non-default Unified HID path, not a capacity qualification or a rewrite of
P14-P20 authority. LegacySplit, media clocks, admission and stable slot ordering
are unchanged. On 2026-10-15 the user explicitly replaced the local adaptive
70/30 attempt with fixed 50/50. This supersedes that local layout policy, not
the historical qualification packages. Adaptive repartition and effective-content
cropping are deferred, not silently retained as fallbacks.

## Three independent coordinate spaces

1. **Source**: decoder-negotiated video dimensions and pixel aspect ratio.
   Sources may have different resolutions, orientations or change resolution.
2. **Canvas**: the configured `presentationSurfaceWidth/Height`. The product
   starts at 1280x720, then increases resolution with a common scale when a
   larger source is opened. The configured base width/height determine its
   aspect ratio. Width and height must not grow independently with source
   orientation. Layout, compositor output and the UI frame
   use exactly the same dimensions and square output pixels. A smaller source
   does not shrink an already enlarged canvas while other sessions are active;
   this avoids repeated graph churn and preserves stable Touchback coordinates.
3. **Window**: the sink's available client area. Scale the entire canvas to fit
   this area while preserving aspect ratio. Window resize/maximize/restore does
   not change source ownership, recreate session branches or add timing lead.

The initial 1280x720 canvas remains compatible with existing layouts. When a
WebCast or HID descriptor advertises a larger frame, the shared video graph is
rebuilt on its serialized graph lane with an aspect-preserving larger canvas and all current
branches are reattached. This removes the 720p intermediate bottleneck before
the sink fits the canvas to the receiver window. The 16,384-pixel per-axis
limit remains enforced. The common scale is bounded by both configured axis
limits, and output dimensions round up to even pixels within those limits.
An already-contained source does not trigger another rebuild or rounding step.

The previous independent maxima could retain a 1920x2400 canvas after portrait
input, leaving a later 1920x1080 desktop small in the center of a wide window.
With a 1280x720 base, a 2400-pixel source height instead requires a
4268x2400 canvas (subject to configured limits); the desktop can fill that
landscape canvas. Source pixels are still contained without cropping or
stretching. `PresentationAdaptiveCanvasAspectTest` covers portrait-to-desktop
replacement, monotonic growth, limits and unchanged Fixed behavior through the
real shared runtime and GStreamer graph.

## Adaptation rules

| Situation | Rule |
| --- | --- |
| One committed session | Its slot covers the full current canvas. |
| Two committed sessions, any source orientation or content | Fixed equal-width, full-canvas-height regions (50/50); retain left/right slot order. |
| Three or more committed sessions | Keep uniform grid geometry, slot order and centered incomplete final row. |
| Source fits slot aspect ratio | Scale to fill that slot. |
| Source and slot ratios differ | Contain, center, preserve display aspect ratio; black letter/pillarboxing; no crop or stretch. |
| Portrait / ultrawide source | Same rule, not a special top-left placement. |
| Smaller / larger source | Upscale / downscale to fit its slot; a larger negotiated source may grow the shared canvas, while a smaller source never shrinks it during the active presentation. |
| Source PAR, photo proportions or landscape/portrait category changes | Update contained content size only; region widths remain 50/50, without an orientation timer or audio-focus change. A larger encoded width/height also grows the shared canvas once. |
| Window ratio differs from canvas | Fit and center the complete canvas; black borders are expected. |
| Larger source is opened | Increase both canvas dimensions with one scale preserving the configured base aspect, subject to both limits; rebuild once and reattach all branches under the same clock. |
| Smaller source follows a larger source | Keep the larger canvas until the presentation session restarts. |
| Shared graph rebuild | Recreate the same output caps and per-pad contain policy before presentation resumes. |
| Invalid canvas | Reject zero dimensions or output sizes above the RX limit of 1920 pixels wide and 1080 pixels high. The original source can exceed the output canvas. |

For square input pixels, the explanatory contain transform is:

```text
scale = min(slot.width / source.width, slot.height / source.height)
display.width  = source.width  * scale
display.height = source.height * scale
display.x = slot.x + (slot.width  - display.width)  / 2
display.y = slot.y + (slot.height - display.height) / 2
```

GStreamer implements this transform, including input pixel aspect ratio, with
`sizing-policy=keep-aspect-ratio`; NearCast does not introduce a second scaler.
Fractional placement is rasterized by GStreamer, so pixel tests allow at most
two pixels of edge rounding, not arbitrary geometry error.

## Fixed two-view layout and lifecycle repair

Layout depends on the number and stable order of presented slots, not source
orientation. The retired orientation tracker, one-second debounce and its 100ms
idle control tick are removed. CAPS probes remain read-only diagnostics; they
do not select layout percentages. Each source is contained within its own half.

There is no independent phone orientation event in the current HID/Axent
contract. A portrait image inside an already-letterboxed landscape frame is
still contained as part of that whole frame; fixed 50/50 does not remove its
embedded borders or promise to enlarge the visible phone content to full height.

**Evidence and decision, 2026-10-15:** paired real-source records for the iPhone
and desktop showed 16:9 at both decoder output (`decodedVideoDisplayAspectRatio`)
and compositor input (`videoDisplayAspectRatio`). The earlier 70/30 classification
could not recognize the visible portrait content in those full frames. This
narrows the observation, but does not establish the origin of padding or usable
crop metadata. The user chose stable 50/50 and deferred a better adaptive scheme.
No black-border heuristic, crop, device-type guess or protocol change is included.
Historical diagnostic artifacts remain evidence of the earlier policy, not the
current layout specification.

An explicit close of the presentation-driving video track withdraws its
presentation slot, while keeping its receiver session open. It also explicitly
mutes any surviving audio branch through the existing SingleFocus policy. A
track replacement or scoped recovery is not an off-screen event and must keep
the existing slot. The remaining presented view uses the entire canvas regardless
of its stable slot ID. Once all views leave, all presentation slots are free;
the next ready view takes the first free slot, not a historical receiver slot.

## Minimal implementation

- Pass the configured canvas from the HID runtime to `VideoPipelineConfig`.
- On a larger negotiated descriptor, update the shared canvas through the
  serialized `VideoPresentationPipeline::ReconfigureCanvas` operation. The
  runtime updates the UI `ControlsFrame` from the same snapshot, so native
  pointer mapping and Touchback normalized coordinates remain aligned.
- Bind compositor output width, height and PAR before first negotiation using a
  capsfilter. Preserve the existing D3D11 path without a CPU download stage.
- Set each video compositor pad to contain and center; set canvas background
  black; explicitly keep the output sink's aspect-ratio preservation enabled.
- Do not fix this by changing every layout constant to the source's resolution.

## Verification and limitations

The Windows foundation regression observes actual compositor buffers through
a test-only Gst tracer. CPU pixel mapping runs on the test thread, never the
rendering callback. Cases cover square, 16:9, 4:3, portrait, ultrawide, a portrait
canvas, 1080p source downscaling and both positions of a two-slot layout.
Expected dimensions/content boundaries are hand-derived literals.
Additional regressions cover fixed 50/50 in either landscape/portrait order,
portrait and landscape canvases, real negotiated PAR/category changes held
beyond the retired debounce interval, actual contained compositor pixels,
unaffected 3+ grids, shared graph/base-time preservation and
`2 -> 1 -> 0 -> 1` first-free slot reuse. Separate audio-policy assertions cover
withdrawn video with a still-open audio track; rendered counters are not audible
sound evidence.

Verification scope: the dynamic non-square-PAR fixture asserts fixed region
geometry, not dynamic converter pixel correctness. An additional attempted
pixel assertion during PAR-only renegotiation exposed retained initial red
pixel bounds despite updated CAPS and native output-size calculations; its
failed logs are retained in `unified-fixed-two-view-layout-20261015-1702`.
The cause is not established and no scaler fix is bundled into this policy
change. Initial square-pixel portrait/landscape containment has separate pixel
fixtures; real-device rotation/content changes still need visible confirmation.

The raw-pixel fixture disables `ignore-inactive-pads` only on its own compositor
to isolate geometry from the fixture's first-buffer readiness drop and premature
inactive-pad EOS. Production policy and existing lifecycle/capacity tests are
unchanged. This is a geometry oracle, not physical HID qualification.

Manual follow-up: single-device H.265 playback, window resize/maximize/restore,
portrait source and mixed-aspect two-device playback. These require user-visible
confirmation; an automated pixel test is not a claim of physical qualification.
Product HWND hosting/overlay ownership is outside this size-only repair.
