# Unified presentation audio policies

This document is the audio counterpart
of [layout modes](PRESENTATION_LAYOUT_MODES.md). Layout, admission/retention,
audio control, and mixing are independent product policies. HID, AirPlay and
future WebCast sessions use the same rules, keyed by session ID **and generation**.

## Two independent settings

| Audio control | Exclusive mixing | Multi-input mixing |
| --- | --- | --- |
| `automatic` | A newly presented session enables its audio and disables the previous selection | A newly presented session enables its audio; existing enabled sessions remain enabled |
| `manual` | Newly presented sessions start disabled; enabling one disables the previous selection | Newly presented sessions start disabled; users enable/disable each independently |

The Unified receiver defaults to `manual` + `exclusive` with Follow main audio
on. The lower-level engine constructor defaults to `automatic` + `exclusive`.
The receiver passes its own settings at startup.

## Primary selection and audio follow

Automatic primary selection controls the picture independently of audio.
When Follow main audio is off, changing primary leaves audio selection alone.
With follow on, exclusive output is limited to the current primary. The source
uses its own explicit choice or, if untouched, the audio control default.
A manual source starts silent even as the first primary. A preview temporarily
loses its exclusive route and hides its unavailable button. On return, a source
that was explicitly enabled can play again, while a muted one stays muted.
Leaving follow keeps the current routed selection.

With mix, primary selection only changes the weights of already selected ready
inputs. When there are peers, the primary gets 84% and peers share 16%.
A silent primary leaves its share unused. A lone audible primary gets 100%.

## Lifecycle and mutations

- Presentation admission, not connection/authentication/audio readiness, is the
  automatic-enable trigger. A latest session without a ready audio track remains
  selected but silent; do not silently play an older session instead.
- Repeated polls, geometry changes, PCM arrival, pause/resume and branch recovery
  are not new presentations and must not steal or re-enable audio.
- Batched admissions use the coordinator's activation-commit order, not physical
  slot indices; FIFO replacement can make those orders differ.
- Withdrawal clears that presentation's selection. Automatic + exclusive falls
  back to the most recently presented unmuted session when its enabled session
  leaves. Manual never enables a peer on departure. Mix simply removes the source.
- Re-presentation (including the same receiver's new generation) is a new admission:
  automatic enables it, manual starts disabled. Stale/non-presented commands fail.
- A per-session disable lasts until an explicit enable or a new admission.
  It survives role changes, mode changes and automatic fallback. Disabling
  the current source does not trigger fallback.
- Entering manual clears enabled selections. Entering automatic selects
  the newest eligible source in exclusive or all eligible sources in mix,
  subject to the primary route above. Setting the same mode is idempotent.
- Changing mix to exclusive keeps only the most recently enabled selection.
  Changing exclusive to mix preserves selections: it does not resurrect muted inputs.
- `SetAudioFocus` remains a compatibility enable command; in mix it adds that
  session rather than changing the mixing setting. New clients use the explicit
  per-session enable operation. Mode/enable mutations do not rebuild media graphs.

Selection is user/product intent, not an audible-output claim. A selected track
can have no audio, be priming or recovering. Snapshots expose selected sessions
separately from the successfully applied audible set. In mix, the focus field is
only the last-enabled selection, not the authoritative set of audible sources.

## Ownership and gain

`AudioPolicyEngine` owns presentation-order and enable intent in NearCast's pure
presentation layer. `AudioMixPolicy` filters ready/selected inputs and enforces the
platform audible-input bound. The shared runtime serializes policy mutations with
session lifecycle, and applies a complete participation update on the audio graph
owner. UI/protocol providers do not own an additional mixing or focus policy.

The graph mutes outgoing branches before enabling incoming branches. Outside
weighted follow, for N enabled,
ready inputs it applies gain 1/N to each (zero to muted inputs), reducing gains
before increases. For normalized input samples this bounds coherent summation to
full scale. This is conservative headroom, not loudness normalization, a limiter,
or a cure for source/clock distortion. Gain survives shared graph recovery.

No codec, source clock, PTS mapping, latency threshold, authentication or video
layout behavior changes are part of this policy work. Muted tracks retain their
existing ingest/timing lifecycle so later enabling does not replay stale media.

## Integration and verification boundary

The shared runtime exposes live control/mix-mode setters and per-session audio
enable, plus intent/effective snapshots. See the [receiver settings guide](../contracts/RX_RECEIVER_SETTINGS.md)
for the product switches and debugger controls.

Deterministic tests cover four combinations, presentation order versus slot order,
fallback, no-audio inputs, mode changes, stale generations and re-presentation.
Windows graph tests cover actual branch participation/gain, shared recovery and
unchanged video/clock/slot identities. A bounded synthetic PCM test observes the
real mixed output. Physical Hamedal loudness/quality and UI interaction still need
subsequent user testing; automated signal progress is not a listening verdict.
