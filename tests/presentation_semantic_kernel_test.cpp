#include "presentation/AudioMixPolicy.h"
#include "presentation/GridLayoutEngine.h"
#include "presentation/PipelineTimeAdapter.h"
#include "presentation/PresentationAdmissionPolicy.h"
#include "presentation/PresentationCapability.h"
#include "presentation/PresentationCutoverCoordinator.h"
#include "presentation/PresentationFence.h"
#include "presentation/PresentationSlotManager.h"
#include "presentation/SessionTimeMapper.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nearcast::presentation;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

SessionKey session(std::string id, std::uint64_t generation)
{
    return SessionKey{std::move(id), generation};
}

TrackKey track(const SessionKey& owner, std::string id, std::uint64_t generation)
{
    return TrackKey{owner, std::move(id), generation};
}

void testSessionAndPipelineTimeMapping()
{
    const auto sessionA = session("session-a", 7);
    const auto video = track(sessionA, "video", 11);
    const PresentationClockSnapshot clock{3, 50'000};

    SessionTimeMapper mapper(sessionA);
    require(mapper.OpenTrack(video, "sync-a", 5, 1'000, 10'000, clock),
            "a current track must accept an explicit mapper anchor");

    RecoveredMediaTime first{
        sessionA, video, "sync-a", 5, 1'000, 33, false};
    const auto firstMapped = mapper.Map(first, clock);
    require(firstMapped.status == MapStatus::Mapped && firstMapped.target,
            "the explicit anchor sample must map");
    require(firstMapped.target->targetClockTimeNs == 10'000,
            "generic mapping must preserve the exact caller-provided anchor without a hidden 300 ms lead");

    const auto zeroSession = session("zero-session", 1);
    const auto zeroTrack = track(zeroSession, "video", 1);
    SessionTimeMapper zeroMapper(zeroSession);
    require(zeroMapper.OpenTrack(zeroTrack, "zero-sync", 1, 0, 0, clock),
            "zero is a valid explicit presentation anchor");
    const RecoveredMediaTime zeroMedia{
        zeroSession, zeroTrack, "zero-sync", 1, 0, 1, false};
    const auto zeroMapped = zeroMapper.Map(zeroMedia, clock);
    require(zeroMapped.status == MapStatus::Mapped && zeroMapped.target &&
                zeroMapped.target->targetClockTimeNs == 0,
            "generic mapping must not add any hidden fixed lead to a zero target");

    auto later = first;
    later.mediaTimeNs = 1'025;
    const auto laterMapped = mapper.Map(later, clock);
    require(laterMapped.status == MapStatus::Mapped && laterMapped.target,
            "a continuous sample must map");
    require(laterMapped.target->targetClockTimeNs == 10'025,
            "same-session source-time delta must be preserved in the absolute target domain");

    const PipelineTimeSnapshot videoPipeline{MediaKind::Video, 21, 8'000, 4};
    const PipelineTimeSnapshot audioPipeline{MediaKind::Audio, 31, 9'000, 8};
    PipelineTimeAdapter videoAdapter(videoPipeline);
    PipelineTimeAdapter audioAdapter(audioPipeline);

    const auto videoTimestamp = videoAdapter.Map(*firstMapped.target, 21);
    const auto audioTimestamp = audioAdapter.Map(*firstMapped.target, 31);
    require(videoTimestamp.status == MapStatus::Mapped && videoTimestamp.timestamp,
            "the current video pipeline epoch must map");
    require(audioTimestamp.status == MapStatus::Mapped && audioTimestamp.timestamp,
            "the current audio pipeline epoch must map independently");
    require(videoTimestamp.timestamp->ptsNs == 2'000 &&
                audioTimestamp.timestamp->ptsNs == 1'000,
            "distinct pipeline base-times must yield distinct local PTS");
    require(videoTimestamp.timestamp->ptsNs + videoPipeline.pipelineBaseTimeNs == 10'000 &&
                audioTimestamp.timestamp->ptsNs + audioPipeline.pipelineBaseTimeNs == 10'000,
            "each local PTS plus its own base-time must reconstruct the absolute target");

    require(videoAdapter.Map(*firstMapped.target, 20).status == MapStatus::Stale,
            "a stale video pipeline epoch must fail closed");
    require(audioAdapter.Map(*firstMapped.target, 31).status == MapStatus::Mapped,
            "a stale video epoch must not invalidate an independent audio pipeline");

    auto impossibleTarget = *firstMapped.target;
    impossibleTarget.targetClockTimeNs = 7'999;
    require(videoAdapter.Map(impossibleTarget, 21).status == MapStatus::Rejected,
            "an absolute target before pipeline base-time must fail closed");

    const auto staleSession = session("session-a", 6);
    auto staleSessionTime = first;
    staleSessionTime.session = staleSession;
    staleSessionTime.track = track(staleSession, "video", 11);
    require(mapper.Map(staleSessionTime, clock).status == MapStatus::Stale,
            "a stale session generation must fail closed");

    auto staleTrackTime = first;
    staleTrackTime.track = track(sessionA, "video", 10);
    require(mapper.Map(staleTrackTime, clock).status == MapStatus::Stale,
            "a stale track generation must fail closed");

    auto discontinuous = first;
    discontinuous.discontinuity = true;
    require(mapper.Map(discontinuous, clock).status == MapStatus::NeedsNewSegment,
            "a discontinuity must request a new mapper segment instead of fake continuity");

    RecoveredMediaTime newAnchor{
        sessionA, video, "sync-a", 6, 500, 33, true};
    const auto reanchored = mapper.Reanchor(newAnchor, clock, 20'000);
    require(reanchored.status == MapStatus::Mapped && reanchored.target,
            "an explicit re-anchor must open the new media segment");
    require(reanchored.target->mapperSegmentId == 2 &&
                reanchored.target->mappingRevision == 2 &&
                reanchored.target->targetClockTimeNs == 20'000,
            "re-anchor must advance semantic identity and preserve its explicit target");
    require(mapper.Map(first, clock).status == MapStatus::NeedsNewSegment,
            "events from the old media segment must not map after re-anchor");

    PresentationClockSnapshot replacementClock{4, 60'000};
    require(mapper.Map(newAnchor, replacementClock).status == MapStatus::Stale,
            "presentation clock replacement must invalidate an old mapper anchor");
    require(mapper.RenewPresentationClock(clock, replacementClock),
            "explicit common clock replacement must renew current mapper state");
    auto continuousAfterReplacement = newAnchor;
    continuousAfterReplacement.discontinuity = false;
    const auto renewed = mapper.Map(continuousAfterReplacement, replacementClock);
    require(renewed.status == MapStatus::Mapped && renewed.target &&
                renewed.target->presentationClockEpoch == 4 &&
                renewed.target->mapperSegmentId == 3 &&
                renewed.target->mappingRevision == 3 &&
                renewed.target->targetClockTimeNs == 30'000 &&
                mapper.Map(continuousAfterReplacement, clock).status == MapStatus::Stale,
            "clock renewal must advance mapper identity and reject old-clock media");
}

void testScopedFenceAcceptance()
{
    const auto sessionA = session("session-a", 2);
    const auto sessionB = session("session-b", 9);
    const auto trackA = track(sessionA, "video", 4);
    const auto trackB = track(sessionB, "video", 6);

    FenceSnapshot currentA;
    currentA.session = sessionA;
    currentA.track = trackA;
    currentA.pipeline = PipelineFence{MediaKind::Video, 12};
    currentA.slot = SlotBindingFence{3, 8};

    FenceEvidence eventA = currentA;
    require(PresentationFence::Accept(eventA, currentA),
            "all current applicable product fences must be accepted");

    auto staleSession = eventA;
    staleSession.session->generation--;
    require(!PresentationFence::Accept(staleSession, currentA),
            "stale logical-session generation must fail closed");
    auto staleTrack = eventA;
    staleTrack.track->generation--;
    require(!PresentationFence::Accept(staleTrack, currentA),
            "stale track generation must fail closed");
    auto stalePipeline = eventA;
    stalePipeline.pipeline->epoch--;
    require(!PresentationFence::Accept(stalePipeline, currentA),
            "stale pipeline epoch must fail closed when applicable");
    auto staleSlot = eventA;
    staleSlot.slot->bindingGeneration--;
    require(!PresentationFence::Accept(staleSlot, currentA),
            "stale slot binding generation must fail closed when applicable");

    FenceSnapshot currentB;
    currentB.session = sessionB;
    currentB.track = trackB;
    FenceEvidence eventB = currentB;
    currentA.session->generation++;
    require(PresentationFence::Accept(eventB, currentB),
            "advancing Session A fences must not invalidate unrelated Session B");
}

void testAdmissionSlotsAndCommittedFifo()
{
    const auto sessionA = session("session-a", 1);
    const auto sessionB = session("session-b", 1);
    const auto sessionC = session("session-c", 1);
    PresentationSlotManager slots(2);
    PresentationAdmissionPolicy policy;

    const auto belowCapacity = policy.Evaluate(sessionA, 2, slots.Slots());
    require(belowCapacity.admitted && !belowCapacity.victim &&
                belowCapacity.reason == AdmissionReason::FreeCapacity,
            "below-capacity admission must not invent a victim");

    const auto reserveA = slots.ReserveFree(sessionA);
    require(reserveA && slots.Commit(*reserveA, 20),
            "the first free-slot reservation must commit");
    const auto reserveB = slots.ReserveFree(sessionB);
    require(reserveB && slots.Commit(*reserveB, 10),
            "the second free-slot reservation must commit");

    const auto slotABefore = *slots.LookupBySession(sessionA);
    const auto slotBBefore = *slots.LookupBySession(sessionB);
    const auto replacement = policy.Evaluate(sessionC, 2, slots.Slots());
    require(replacement.admitted && replacement.victim &&
                *replacement.victim == sessionB,
            "full capacity must select the oldest committed admission, not discovery order");

    const auto cancelled = slots.ReserveReplacement(sessionC, *replacement.victim);
    require(cancelled && cancelled->slotId == slotBBefore.slotId,
            "replacement must reserve the exact FIFO victim slot");
    require(slots.Cancel(*cancelled),
            "pre-commit cancellation must release the candidate reservation");
    require(*slots.LookupBySession(sessionB) == slotBBefore,
            "pre-commit cancellation must preserve victim identity and binding generation");

    const auto committed = slots.ReserveReplacement(sessionC, sessionB);
    require(committed && slots.Commit(*committed, 30),
            "a current replacement reservation must commit");
    const auto slotCAfter = *slots.LookupBySession(sessionC);
    require(slotCAfter.slotId == slotBBefore.slotId &&
                slotCAfter.bindingGeneration == slotBBefore.bindingGeneration + 1,
            "replacement commit must reuse the victim slot and increment only its binding generation");
    require(*slots.LookupBySession(sessionA) == slotABefore,
            "replacement commit must not change unaffected slot identity or generation");

    const auto staleReservation = slots.ReserveReplacement(sessionB, sessionA);
    require(staleReservation && slots.ReleaseSlot(sessionA),
            "a victim departure must invalidate an outstanding reservation generation");
    require(!slots.Commit(*staleReservation, 40),
            "a stale expected slot binding generation must not commit");
    require(slots.Cancel(*staleReservation),
            "a stale reservation must remain explicitly cancellable");

    PresentationSlotManager tiedSlots(2);
    const auto tiedA = tiedSlots.ReserveFree(sessionA);
    const auto tiedB = tiedSlots.ReserveFree(sessionB);
    require(tiedA && tiedSlots.Commit(*tiedA, 5) &&
                tiedB && tiedSlots.Commit(*tiedB, 5),
            "tie fixture admissions must commit");
    const auto tiedDecision = policy.Evaluate(sessionC, 2, tiedSlots.Slots());
    require(tiedDecision.victim && *tiedDecision.victim == sessionA,
            "equal admission sequences must resolve deterministically by stable slot identity");
}

void testCenteredGridLayout()
{
    const SurfaceExtent surface{1'200.0, 900.0};
    for (std::uint32_t count = 1; count <= PresentationCapability::kSoftwareHardLimit;
         ++count) {
        std::vector<SlotId> slotIds;
        for (std::uint32_t index = 0; index < count; ++index) {
            slotIds.push_back(100 - index);
        }
        const auto first = GridLayoutEngine::Layout(slotIds, surface);
        const auto second = GridLayoutEngine::Layout(slotIds, surface);
        require(first && second && *first == *second && first->size() == count,
                "counts 1 through 16 must yield stable deterministic geometry");
        for (std::size_t index = 0; index < first->size(); ++index) {
            const auto& geometry = (*first)[index];
            require(geometry.slotId == slotIds[index],
                    "layout must preserve stable caller slot order without session knowledge");
            require(geometry.x >= 0.0 && geometry.y >= 0.0 &&
                        geometry.width > 0.0 && geometry.height > 0.0 &&
                        geometry.x + geometry.width <= surface.width + 0.0001 &&
                        geometry.y + geometry.height <= surface.height + 0.0001,
                    "all grid geometry must remain in bounds");
        }
    }

    const auto three = GridLayoutEngine::Layout({7, 2, 9}, surface);
    require(three && three->size() == 3 &&
                std::abs((*three)[2].x - 300.0) < 0.0001 &&
                std::abs((*three)[2].width - 600.0) < 0.0001,
            "the single cell in a three-slot final row must be centered");
    const auto five = GridLayoutEngine::Layout({0, 1, 2, 3, 4}, surface);
    require(five && std::abs((*five)[3].x - 200.0) < 0.0001,
            "other incomplete final rows must also be centered");
    std::vector<SlotId> tooMany(17);
    require(!GridLayoutEngine::Layout(tooMany, surface),
            "layout must fail closed above the software hard limit");
}

void testFixedTwoViewLayout()
{
    const SurfaceExtent canvas{1000, 600};
    const auto equal = GridLayoutEngine::Layout({8, 3}, canvas);
    require(equal && *equal == std::vector<SlotGeometry>{{8, 0, 0, 500, 600}, {3, 500, 0, 500, 600}},
            "two presented slots must split the full canvas into equal halves");
    const auto reversed = GridLayoutEngine::Layout({3, 8}, canvas);
    require(reversed && *reversed == std::vector<SlotGeometry>{{3, 0, 0, 500, 600}, {8, 500, 0, 500, 600}},
            "fixed equal halves must preserve caller slot order, not historical slot IDs");
    const auto one = GridLayoutEngine::Layout({3}, canvas);
    require(one && *one == std::vector<SlotGeometry>{{3, 0, 0, 1000, 600}},
            "a single view must use the full canvas regardless of slot identity");
    const auto portraitCanvas = GridLayoutEngine::Layout({8, 3}, {600, 1000});
    require(portraitCanvas && *portraitCanvas == std::vector<SlotGeometry>{{8, 0, 0, 300, 1000}, {3, 300, 0, 300, 1000}},
            "portrait canvases must also use fixed equal-width regions");
}

void seedVictim(PresentationSlotManager& slots, const SessionKey& victim)
{
    const auto reservation = slots.ReserveFree(victim);
    require(reservation && slots.Commit(*reservation, 1),
            "cutover fixture victim must occupy its slot");
}

void advanceToArmed(PresentationCutoverCoordinator& cutover)
{
    require(cutover.BeginPreparing() && cutover.MarkReady() && cutover.Arm(),
            "cutover must advance through every frozen pre-commit state");
}

void testCutoverTransactionSafety()
{
    const auto victim = session("victim", 1);
    const auto candidate = session("candidate", 1);

    PresentationSlotManager happySlots(1);
    seedVictim(happySlots, victim);
    const auto happyReservation = happySlots.ReserveReplacement(candidate, victim);
    require(happyReservation.has_value(),
            "candidate must reserve the victim slot");
    PresentationCutoverCoordinator happy(
        CutoverToken::FromReservation(44, *happyReservation, 90'000));
    require(happy.State() == CutoverState::Reserved && !happy.MarkReady(),
            "cutover must begin Reserved and reject skipped state transitions");
    advanceToArmed(happy);
    require(happySlots.LookupBySession(victim).has_value() &&
                happy.VictimRemainsCurrent(),
            "victim must remain logically current through Armed");
    require(happy.Commit(happySlots, 2),
            "an Armed transaction with a current slot token must commit");
    require(happy.State() == CutoverState::Committed &&
                happySlots.LookupBySession(candidate).has_value() &&
                !happySlots.LookupBySession(victim).has_value(),
            "logical commit must atomically publish the candidate slot binding");
    require(happy.BeginVictimDetaching() && happy.Complete(),
            "post-commit cleanup must advance only through VictimDetaching to Complete");
    require(!happy.Cancel(happySlots) && !happy.BeginPreparing(),
            "a completed transaction must never move backward to pre-commit state");

    PresentationSlotManager cancelSlots(1);
    seedVictim(cancelSlots, victim);
    const auto cancelReservation = cancelSlots.ReserveReplacement(candidate, victim);
    require(cancelReservation.has_value(),
            "cancellation fixture must reserve the victim slot");
    PresentationCutoverCoordinator cancelled(
        CutoverToken::FromReservation(45, *cancelReservation, 91'000));
    require(cancelled.BeginPreparing() && cancelled.Cancel(cancelSlots),
            "a pre-commit transaction must be cancellable");
    require(cancelled.State() == CutoverState::Cancelled &&
                cancelSlots.LookupBySession(victim).has_value() &&
                !cancelSlots.LookupBySession(candidate).has_value(),
            "pre-commit cancel must release reservation without replacing victim");

    for (int failurePoint = 0; failurePoint != 4; ++failurePoint) {
        PresentationSlotManager failureSlots(1);
        seedVictim(failureSlots, victim);
        const auto bindingBefore = failureSlots.LookupBySession(victim)->bindingGeneration;
        const auto failureReservation =
            failureSlots.ReserveReplacement(candidate, victim);
        require(failureReservation.has_value(),
                "each failure fixture must reserve the victim slot");
        PresentationCutoverCoordinator failed(CutoverToken::FromReservation(
            100 + static_cast<std::uint64_t>(failurePoint),
            *failureReservation, 95'000));
        if (failurePoint >= 1) require(failed.BeginPreparing(),
            "Preparing failure fixture must enter Preparing");
        if (failurePoint >= 2) require(failed.MarkReady(),
            "Ready failure fixture must enter Ready");
        if (failurePoint >= 3) require(failed.Arm(),
            "Armed failure fixture must enter Armed");
        require(failed.FailPreCommit(failureSlots) &&
                    failed.State() == CutoverState::FailedPreCommit &&
                    failed.VictimRemainsCurrent() &&
                    failureSlots.LookupBySession(victim).has_value() &&
                    failureSlots.LookupBySession(victim)->bindingGeneration ==
                        bindingBefore &&
                    !failureSlots.LookupBySession(candidate).has_value(),
                "Reserved/Preparing/Ready/Armed failures must preserve victim and binding generation");
    }

    PresentationSlotManager staleSlots(1);
    seedVictim(staleSlots, victim);
    const auto staleReservation = staleSlots.ReserveReplacement(candidate, victim);
    require(staleReservation.has_value(),
            "stale-token fixture must reserve the victim slot");
    PresentationCutoverCoordinator stale(
        CutoverToken::FromReservation(46, *staleReservation, 92'000));
    advanceToArmed(stale);
    require(staleSlots.ReleaseSlot(victim),
            "victim departure must advance the slot binding generation");
    require(!stale.Commit(staleSlots, 2) && stale.State() == CutoverState::Armed,
            "stale expected slot generation must reject commit without state publication");
    require(stale.FailPreCommit(staleSlots) &&
                stale.State() == CutoverState::FailedPreCommit,
            "a stale candidate may terminate only through a pre-commit failure state");
}

void testSingleFocusAudioPolicy()
{
    const auto sessionA = session("session-a", 1);
    const auto sessionB = session("session-b", 1);
    const std::vector<AudioSessionState> sessions{
        {sessionA, true, true, true},
        {sessionB, true, true, true},
    };
    const AudioPlatformCapability platform{1};

    PresentationSlotManager videoSlots(2);
    const auto videoA = videoSlots.ReserveFree(sessionA);
    const auto videoB = videoSlots.ReserveFree(sessionB);
    require(videoA && videoSlots.Commit(*videoA, 1) &&
                videoB && videoSlots.Commit(*videoB, 2),
            "audio-policy fixture must establish stable video slots");
    const auto videoSlotsBeforeFocusChange = videoSlots.Slots();

    const auto audibleB = AudioMixPolicy::Evaluate(
        AudioPolicy::SingleFocus, sessions, sessionB, platform);
    require(audibleB.audibleSessions.size() == 1 &&
                audibleB.audibleSessions.front() == sessionB,
            "SingleFocus must choose only the focused presented ready eligible session");
    const auto audibleA = AudioMixPolicy::Evaluate(
        AudioPolicy::SingleFocus, sessions, sessionA, platform);
    require(audibleA.audibleSessions.size() == 1 &&
                audibleA.audibleSessions.front() == sessionA &&
                videoSlots.Slots() == videoSlotsBeforeFocusChange,
            "changing audio focus must not mutate video slot identity or generation");

    auto sessionAIneligible = sessions;
    sessionAIneligible[0].selected = false;
    require(AudioMixPolicy::Evaluate(
                AudioPolicy::SingleFocus, sessionAIneligible, sessionA, platform)
                .audibleSessions.empty(),
            "a focused but ineligible session must not become audible");
    require(AudioMixPolicy::Evaluate(
                AudioPolicy::SingleFocus, sessions, std::nullopt, platform)
                .audibleSessions.empty(),
            "SingleFocus without focus must produce an empty effective set");
    require(AudioMixPolicy::Evaluate(
                AudioPolicy::SingleFocus, sessions, sessionA,
                AudioPlatformCapability{0})
                .audibleSessions.empty(),
            "an unavailable platform audio capability must fail closed");
}

void testEvidenceBoundedCapability()
{
    const auto within = PresentationCapability::Compute(2, 4);
    require(within.validationAvailable && within.effectiveCapacity == 2 &&
                !within.clamped,
            "configured capacity below validated capacity must remain unchanged");
    const auto equal = PresentationCapability::Compute(4, 4);
    const auto w4EvaluationAgainstShippedValidation =
        PresentationCapability::Compute(4, 1);
    require(w4EvaluationAgainstShippedValidation.configuredCapacity == 4 &&
                w4EvaluationAgainstShippedValidation.validatedCapacity == 1 &&
                w4EvaluationAgainstShippedValidation.effectiveCapacity == 1 &&
                w4EvaluationAgainstShippedValidation.clampedByValidation,
            "W4 evaluation must remain diagnosable without publishing capacity four");
    require(equal.validationAvailable && equal.effectiveCapacity == 4 &&
                !equal.clamped,
            "configured capacity equal to validated capacity must remain unchanged");
    const auto validationClamp = PresentationCapability::Compute(9, 4);
    require(validationClamp.effectiveCapacity == 4 && validationClamp.clamped &&
                validationClamp.clampedByValidation,
            "configured capacity above evidence must clamp explicitly to validated capacity");
    const auto hardClamp = PresentationCapability::Compute(32, 64);
    require(hardClamp.effectiveCapacity == 16 && hardClamp.clamped &&
                hardClamp.clampedByHardLimit,
            "configured and validated capacities above 16 must remain under the software hard limit");
    const auto unavailable = PresentationCapability::Compute(4, std::nullopt);
    require(!unavailable.validationAvailable && unavailable.effectiveCapacity == 0 &&
                unavailable.clamped,
            "missing validation must fail closed instead of promoting configured capacity");
    const auto zeroValidation = PresentationCapability::Compute(4, 0);
    require(!zeroValidation.validationAvailable && zeroValidation.effectiveCapacity == 0,
            "zero validated capability must be represented as unavailable");
}

} // namespace

int main()
{
    testSessionAndPipelineTimeMapping();
    testScopedFenceAcceptance();
    testAdmissionSlotsAndCommittedFifo();
    testCenteredGridLayout();
    testFixedTwoViewLayout();
    testCutoverTransactionSafety();
    testSingleFocusAudioPolicy();
    testEvidenceBoundedCapability();
    std::cout << "Presentation semantic kernel tests passed\n";
    return 0;
}
