# NC-MSP-01 Implementation Context

This is the short executor-facing context for the repo-materialized P31 package. It is **not** a second architecture authority; exact frozen statements live in `authority.lock.json`, verification meaning lives in `verification.lock.json`, and completion rules live in `execution-contract.json`.

## Current repository position

- Repository: `Mostorm-Labs/NearCast`
- Execution ref: `codex/nc-msp-01-presentation-semantic-kernel`
- Trusted task anchor: `d82d77ed7846c372a178487e9a97a083ee57e83b` (`ancestor` relation)
- Predecessor: `NC-MSP-00 Presentation Verification Foundation`, formal P34 PASS at result revision `d82d77ed7846c372a178487e9a97a083ee57e83b`
- Legacy human-readable P31 package: `docs/implementation/packages/NC-MSP-01_PRESENTATION_SEMANTIC_KERNEL.md` at `88cedd808328a3834e899c93fbf5d4c5a7ecaad5`
- Fresh physical W0/Q0 is **not** an entry dependency for NC-MSP-01. It remains a separate prerequisite for W1 comparative qualification.

## Existing flow to preserve

Current HID behavior already establishes an absolute presentation target with the configured presentation lead and then maps that target through each pipeline's own base-time. Audio and video therefore may have different numeric local PTS while representing the same absolute presentation target. Existing LegacySplit timing, queue, recovery, renderer/output, and HID clock code is read-only for this slice.

Relevant compatibility references:

- `src/media/gstreamer/HidGstSessionClock.h`
- `src/media/gstreamer/HidGstAudioClockDiscipline.h`
- `src/media/gstreamer/HidGstSplitPolicy.h`
- `tests/hid_gst_split_policy_test.cpp`

## Target ownership introduced by this slice

Create framework-neutral C++17 semantic ownership under `src/presentation/`:

- `SessionTimeMapper`: session/track time -> absolute presentation target; no pipeline base-time and no hidden 300 ms lead.
- `PipelineTimeAdapter`: absolute target -> pipeline-local running time using that pipeline's base-time.
- `PresentationAdmissionPolicy`: deterministic admission result and committed-admission FIFO victim choice only.
- `PresentationSlotManager`: stable slot reservation/commit/cancel and slot binding generations.
- `GridLayoutEngine`: deterministic centered grid geometry through 16 slots.
- `PresentationCutoverCoordinator`: pure pre-commit-safe cutover transaction state.
- `AudioMixPolicy`: pure `SingleFocus` effective-audio decision, max one audible session.
- `PresentationCapability`: evidence-bounded configured/validated/hard-limit clamp.
- `PresentationFence`: scoped fail-closed generation checks without duplicating receiver-local protocol fencing.

## Known incomplete boundary

The semantic kernel does not yet exist. This slice must not integrate real Gst graphs, Axent runtime, renderer/output mutation, real receiver teardown, default-path promotion, or physical qualification. Later NC-MSP-02/03/04 slices consume this kernel.

## Preserved completed work

- NC-MSP-00 verification foundation remains authoritative and must stay green.
- Existing HID timing semantics and deterministic split-policy regression remain untouched.
- P14-P20 and P30 remain trusted; do not redesign them to fit implementation convenience.

## First incomplete action

1. Run repository identity and package/local-hash preflights.
2. Run `ImplementationDesignPreflight` and fail closed on any unresolved semantic/authority/verification/scope conflict.
3. Establish the semantic-kernel target/test shape, then implement from the frozen obligations.
4. Continue through local regression, hosted verification, and durable exact-result materialization until terminal success or an explicit blocker.
