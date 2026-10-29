# Direct AirPlay-to-Unified vertical slice

User explicitly overrides the standalone dual-protocol probe prerequisite:
"直接快进到接入unified吧，这个第一步的测试多此一举". Defer physical
dual-device evidence to Unified integration; do not label it already passed.
Parent baseline 9f7adf319b4f773e1432e2f9b088e4233293ad06, UxPlay
d1b8f09166e801ab63f419b129a4a273d1ec89bf, GitHub Mostorm-Labs/NearCast.

First executable output is an explicit AirPlayUnifiedReceiver validation entry
using the actual existing Unified video/audio pipelines, not a protocol-only
probe or captured UxPlay window. It owns one shared runtime and injects it into
an AirPlayReceiverProvider; the provider never creates another pipeline.
Normal nearcast Host/control-plane wiring/default promotion is a later slice;
this entry is identified honestly as an integrated validation executable.

Callbacks reserve/copy into bounded per-session queues; a provider worker alone
does graph operations outside callback locks. Closed generations invalidate
queued data. Preserve service authentication and private password display.
Preserve exact recovered-local-NTP nanoseconds, map them once to presentation
targets, bypass HID cursor PLL. Track flush/restart affects only its session.
H264/H265 Annex-B uses cached parameter sets plus safe keyframes; keep source
dimensions. Extend explicit audio contracts for negotiated raw AAC-ELD, ALAC
and PCM, copying UxPlay's existing supported codec config/rate conventions.
No guessing every stream is ADTS. Unsupported formats are observable rejections.

Reuse existing single/50-50 layout, SingleFocus, capacity presets and MediaReady
admission. This slice does not qualify full-capacity physical sender eviction,
mixed product privacy controls or high-capacity hardware. Existing HID behavior
must remain covered. No SDK replacement or native wire/authentication change.

ImplementationDesignPreflight: owner is product runtime; provider owns copies,
session/track fences and bounded queues; protocol owns restored timestamps and
borrowed bytes. Stop order: protocol joins -> provider drains/closes -> runtime.
First proof is explicit audio caps RED, then exact-ns timeline, provider fencing,
bounded ingress and actual encoded decode/mix/render tests. Full Windows suite,
boundary/diff and independent clean recursive validation before local commit.
Launch one bounded integrated receiver only when no competing receiver exists.
unresolved_semantic_decisions: []
authority_conflict: false
verification_conflict: false
package_scope_conflict: false
