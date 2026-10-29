# NC-MSP-04 Implementation Context

Task: Concurrent HID Sessions / Capacity-One Cutover
Trusted predecessor: NC-MSP-03 P34 PASS at `4f4d181f4c2b12e8b233f892200bc9f5848cd84b`.

## Current repository reality

NC-MSP-03 provides a non-default Unified HID capacity-one path and preserves LegacySplit as the default. `HidUnifiedPresentationSession` currently owns a one-session model and, for its runtime form, owns the product presentation clock plus video/audio product pipelines. `EmbeddedAxentSource` still has singular selected-device/lease/subscription/media-path state. `AxentDeviceInventory` already catalogs multiple device contexts but exposes selection-oriented lease capture for the current single-owner source path.

The semantic kernel already contains `PresentationAdmissionPolicy`, `PresentationSlotManager`, `PresentationCutoverCoordinator`, scoped fence types, `SessionTimeMapper`, and capacity/profile helpers. The Windows execution foundation can prepare independent session branches in the shared video/audio product topology.

## First incomplete boundary

The repository cannot yet keep multiple HID ReceiverSession/media-session projections independently alive while using the final capacity-one admission/cutover ownership. The singular source/session state is still the effective intra-HID renderer owner, and creating multiple `HidUnifiedPresentationSession` runtime instances would incorrectly create one product pipeline pair per session.

## Implementation target

Create the final HID multi-session ownership seam: Axent-owned device/session resources -> NearCast receiver/provider/session projections -> independent per-session protocol/timing/ingress/branch state -> one shared UnifiedPresentation video pipeline + one shared UnifiedPresentation audio pipeline -> capacity-one admission/slot/cutover/retention.

Only MediaReady can trigger admission. At capacity one, candidate preparation occurs while the current occupant remains active; pre-commit failure preserves the victim; commit changes the slot binding; victim detach and default Disconnect retention occur afterward. Near-simultaneous readiness must resolve deterministically from presentation control, not callback race order.

Receiver-local generation/fence changes remain local. A full/stalled/recovering Session A must not block Session B's Axent callback lane or invalidate B's session/track/timing state.

## Boundaries to preserve

Do not make Unified default, do not claim Q1/Q2, do not enable W2/two-view, and do not change LegacySplit timing/output semantics. Q1 and Q2 physical qualification may run separately but are not P31/P32/P34 implementation prerequisites.

The historical `CastSourceCoordinator` may continue to arbitrate protocol-level HID-vs-AirPlay ownership where needed, but it must not choose victims among concurrent HID sessions in the multi-session Unified path. Selected-device state may remain for management compatibility, not as the final presentation authority.

## First P32 action

Resolve repository/package identity and anchor ancestry, then run the required ImplementationDesignPreflight before mutation. The design preflight must identify the single shared Unified pipeline owner, per-session receiver/adapter state, MediaReady/cutover transaction, retention execution boundary, per-session bounded ingress, and all receiver/session/pipeline/slot fences. If any of those require an authority decision not frozen by P14-P20/P30, fail closed rather than inventing it.
