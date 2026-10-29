# NC-MSP-06 Implementation Context

Task: Failure-Domain Completion / Operational Resilience
Trusted predecessor: NC-MSP-05 P34 PASS at `a15dd9c06b72324e3dbcb1889434709577a384d6`.

## Current repository reality

NC-MSP-05 already provides configured capacity one/two Unified presentation with exactly one shared VideoPresentationPipeline and one shared AudioPresentationPipeline, stable slots, SingleFocus audio, bounded-fair branch service, branch-local ResetBranch recovery, and branch EOS/detach isolation.

The platform layer already exposes scoped FailureScope values and pipeline epochs. ProductPresentationPipeline rejects stale handles and can rebuild an empty shared pipeline. HidConcurrentPresentationRuntime can detach/rebuild one branch after a ResetBranch directive while preserving the shared pipeline epoch.

The resilience layer is intentionally incomplete. ProductPresentationPipeline::Rebuild currently refuses rebuild while branches exist, so it cannot yet perform a shared-domain rebuild plus current-branch reattachment. There is no complete product-pipeline bus element-to-owner classifier/supervisor path, no default-endpoint recovery owner in the Unified pipeline, no explicit runtime presentation-clock replacement transaction, and no complete shutdown/startup fence for late recovery callbacks. The existing wholePipelineEosEmitted field is not a complete Gst bus-level operational supervisor oracle.

Current branch rebuild also reconstructs a branch object rather than yet exposing the full branch-generation/recovery diagnostic contract required by P16/P20 V6. NC-MSP-06 must make old execution identities provably stale without changing unrelated session/slot/pipeline generations.

## First incomplete boundary

The first missing trusted behavior is operational failure-domain completion, not architecture, qualification or capacity scaling. The required sequence is:

1. classify the failure to the smallest valid owner;
2. fence/quarantine old execution for only that domain;
3. perform branch/shared-media/common-clock recovery according to the frozen authority;
4. restore the current committed product state without re-running admission;
5. reject old callbacks;
6. publish structured Recovery evidence.

## Recovery hierarchy

SessionVideo/SessionAudio:
- rebuild/quarantine only the affected branch;
- advance branch-scoped recovery identity;
- preserve shared pipeline and presentation-clock epochs;
- preserve unrelated session mapper/session generations.

SharedVideo:
- quarantine old video graph;
- advance videoPipelineEpoch only;
- rebuild video graph/base-time;
- reattach current presented video branches to the same committed slots;
- audio and presentationClockEpoch remain current.

SharedAudio:
- quarantine old audio graph;
- advance audioPipelineEpoch only;
- rebuild shared audio/output as needed;
- reattach current audio branches and restore SingleFocus participation;
- video and presentationClockEpoch remain current.

PresentationClock:
- freeze admission/cutover;
- replace common clock and advance presentationClockEpoch;
- invalidate old targets;
- renew active mapping revisions/segments;
- rebind/rebuild both media domains only as required;
- resume only on new-epoch targets.

## Recovery budget

Any new automatic recovery loop is non-reentrant and capped at three attempts per recovery episode unless an already-frozen existing domain is stricter. Exhaustion is explicit Failed/quarantine, not an unbounded retry. This mirrors the current finite HID audio-recovery budget instead of creating a second unbounded policy.

## Lock and shutdown boundary

Provider/Axent callbacks enqueue fenced work. They must not wait for Gst state transitions, pipeline rebuild, endpoint recovery, cutover or Axent teardown while receiver/session/product-registry locks are held.

Stop invalidates intake generations before workers/control loops can publish recovery completion. Late old-generation bus, endpoint, branch and recovery-complete callbacks are diagnostic-only and cannot resurrect product state.

## Qualification boundary

Q1, Q2 and Q3 remain separate. The canonical Recovery bundle is synthetic/integration implementation evidence and promotional=false. NC-MSP-06 does not make Unified default, publish multi-device/two-view, or publish validatedVideoPresentationCapacity=2.

## First P32 action

Resolve repository/package identity and verify that `a15dd9c06b72324e3dbcb1889434709577a384d6` is an ancestor of the observed execution ref. Run ImplementationDesignPreflight before mutation. It must map failure sources/owners, branch recovery, shared-video rebuild, shared-audio/default-endpoint recovery, common-clock replacement, bus classification, retry budget, shutdown fencing, lock/wait edges, and obligation-to-test/evidence bindings. `unresolved_semantic_decisions` must be empty. If repository reality requires changing P14-P20/P30, Legacy timing/recovery, Axent ownership or qualification policy, fail closed instead of redesigning authority.
