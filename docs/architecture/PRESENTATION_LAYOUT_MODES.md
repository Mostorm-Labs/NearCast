# Unified presentation layout modes

Related independent product policy: [audio control and mixing](PRESENTATION_AUDIO_POLICIES.md).

User-approved 2026-10-16: keep **Fixed Ratio** and introduce **Auto Fit Content**
as selectable product layout categories. This extends the existing layout owner;
it does not introduce an AirPlay-only renderer or a second media pipeline.

## Ownership and extension

`PresentationLayoutStrategy` computes target rectangles from ordered slot IDs,
binding generations, decoded display aspect ratios and a configured canvas.
`CreateLayoutStrategy` selects a built-in category. Add future strategies here;
do not duplicate debounce, interpolation or media lifecycle code.

`PresentationLayoutEngine` owns deterministic UI-time debounce and transitions.
`HidConcurrentPresentationRuntime` supplies the decoded ratio before conversion
or padding (including pixel aspect ratio), and publishes successful geometry
through the existing video graph lane. Slot bindings, admission/FIFO, media
mapping and audio policy remain their existing owners.

## Categories

- `fixed-ratio`: the unchanged existing grid. Two sources occupy equal halves;
  a single source occupies the entire canvas. Default remains this mode.
- `auto-fit-content`: one source fills the canvas; two sources use the rules
  below. Three or more currently retain the existing grid. No content cropping
  or encoded-black-bar recognition is attempted.

For two sources with usable ratios, if exactly one is portrait (`ratio < 1`),
its desired width is `canvas.height * portraitRatio`; the landscape receives the
remaining width. Clamp each region to 20–80% of canvas width. With equal source
directions, distribute width in proportion to their display ratios, with the
same bounds. Missing/non-finite ratios fall back to equal halves.

On a 1920×1080 canvas, 16:9 landscape plus a 498×1080 portrait produces widths
1422 and 498 (74.0625/25.9375%). Replacing the portrait with 3:4 produces 1110
and 810 (57.8125/42.1875%). Reversing source order reverses the region placement,
not source identities. Two 16:9 sources naturally remain 50/50, including NT10
streams containing already-encoded phone black bars. Only actual stream/CAPS
changes are inputs; a visually different photo in unchanged encoded dimensions
does not trigger a layout change.

## Stable and smooth control

An aspect-derived target must remain stable for 300ms. Target changes of at
most half a canvas pixel are ignored. Accepted geometry interpolates for 300ms
with smoothstep easing, from the currently displayed position if retargeted.
Each slot generation starts its own stability observation.

Withdrawal removes the old source immediately; the survivor expands from its
current rectangle to the full canvas. A peer arriving during expansion occupies
the currently free side, rather than restoring a historical rectangle. A newly
entering peer can start at one canvas pixel to maintain a positive compositor
rectangle. There is no zero-sized branch or capture-window animation.

Only Auto Fit Content observes idle decoded-format changes at 100ms intervals;
animation geometry commands are limited to about 60Hz. Existing readiness and
failure fencing still apply. Stop/idle clears pending state. The configured base
canvas fixes its aspect ratio; Adaptive canvas mode may increase resolution
with a common scale under both configured axis limits. Source orientation must
not independently enlarge one axis and reshape the canvas. The renderer may
letterbox that canvas when its window has another aspect ratio. Canvas coordinates are converted to device pixels by the existing
compositor. This is not a promise of physical-device frame-perfect animation.

## Selection

Runtime options expose `layoutMode`; a running shared runtime supports
`SetLayoutMode`. Snapshots expose the selected category and `layoutSettling`.
The explicit integrated AirPlay validation entry accepts:

```text
AirPlayUnifiedReceiver --run --name <name> --key-file <private-key>
  --capacity 4 --seconds 600 --layout-mode auto-fit-content
```

Use `--layout-mode fixed-ratio` to select the old category. Test launchers omit
`--airplay-password` and `--password-file` while the user-requested password-off
testing policy is in effect; layout selection never changes authentication.
Normal NearCast Host/ControlPlane integration and a persisted UI selector remain
outside this explicit validation-entry slice.

2026-10-19 mixed validation adds `--with-hid` to the same explicit entry:

```text
AirPlayUnifiedReceiver --run --name <name> --key-file <private-key>
  --with-hid --capacity 4 --seconds 600 --layout-mode auto-fit-content
```

Omit both password arguments for the user-authorized password-off test. This
starts actual Axent NA20/NT10 ingress and AirPlay against one injected graph,
not two independent renderer windows. Capacity four is the total across both
protocols. Auto Fit Content still uses the established grid for three or more
sources. Normal App/ControlPlane integration remains a separate boundary.

The common entry alone drains retention and routes exact session generations
to their protocol owners. HID-only shutdown/hotplug must never stop the shared
graph. A receiver withdrawn by FIFO stays fenced for its physical online
generation; a new offline/online generation can reacquire. The synthetic-output
child-test mode disables physical adapters and must not be used to claim NT10
hardware decoding or physical picture/audio acceptance.

### Capacity is separate from layout

2026-10-19 user decision: reusable protocol/presentation capacity accepts each
integer 1..16 within the current software hard limit. Product choices remain
1/2/4/9/16 (the existing product environment parser enforces those choices).
The engineering entry can use arbitrary in-range values, e.g. `--capacity 3`;
use `--capacity 2 --layout-mode auto-fit-content` for the two-screen test.
Both protocol capacity and actual runtime `presentationCapacity` are reported.
The protocol's `3*N+4` transport budget is not a count of displayed screens or
authenticated senders. Shared MediaReady/FIFO policy still limits presentation
to N; a third ready sender at capacity two follows existing oldest-first
replacement, not a newly introduced reject-connection policy. Numeric support
does not qualify physical performance at every capacity.

## Verification boundary

Core geometry/transition tests use literal expectations and deterministic UI
times. Windows tests observe real decoded PAR and compositor pixels, intermediate
rectangles, live mode changes, survivor expansion, branch/slot identity and
video/audio epoch/base/focus preservation. Existing Fixed Ratio tests remain.
Actual AirPlay-device visual smoothness still requires user verification; this
change does not resolve the separately captured AirPlay audio distortion.
