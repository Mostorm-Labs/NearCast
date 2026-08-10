#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>

namespace nearcast::media::gstreamer {

enum class HidGstAudioGapKind {
    Continuous,
    SourceSilenceResume,
    SequenceLoss,
    HostBacklog,
    CursorHardJump,
    StreamRestart,
};

inline const char* hidGstAudioGapKindName(HidGstAudioGapKind kind)
{
    switch (kind) {
    case HidGstAudioGapKind::Continuous: return "continuous";
    case HidGstAudioGapKind::SourceSilenceResume: return "source-silence-resume";
    case HidGstAudioGapKind::SequenceLoss: return "sequence-loss";
    case HidGstAudioGapKind::HostBacklog: return "host-backlog";
    case HidGstAudioGapKind::CursorHardJump: return "cursor-hard-jump";
    case HidGstAudioGapKind::StreamRestart: return "stream-restart";
    }
    return "continuous";
}

enum class HidGstAudioClockState {
    Idle,
    Acquiring,
    Locked,
    Rephase,
    CatchUp,
};

// Packet continuity is an observation.  Recovery policy is represented
// separately so a source pause cannot accidentally become a decoder reset or
// a slow PLL correction.
enum class HidGstAudioRecoveryAction {
    ContinuePll,
    NewSegment,
    FlushSegment,
    ResetBranch,
};

inline const char* hidGstAudioRecoveryActionName(HidGstAudioRecoveryAction action)
{
    switch (action) {
    case HidGstAudioRecoveryAction::ContinuePll: return "continue-pll";
    case HidGstAudioRecoveryAction::NewSegment: return "new-segment";
    case HidGstAudioRecoveryAction::FlushSegment: return "flush-segment";
    case HidGstAudioRecoveryAction::ResetBranch: return "reset-branch";
    }
    return "continue-pll";
}

inline HidGstAudioRecoveryAction hidGstAudioRecoveryActionFor(
    HidGstAudioGapKind gap,
    bool backlogOverBudget)
{
    if (backlogOverBudget) return HidGstAudioRecoveryAction::FlushSegment;
    switch (gap) {
    case HidGstAudioGapKind::Continuous:
    case HidGstAudioGapKind::HostBacklog:
        return HidGstAudioRecoveryAction::ContinuePll;
    case HidGstAudioGapKind::SourceSilenceResume:
        // A source pause starts a new branch-local sample timeline, but is
        // not a decoder or pipeline failure. Keep the parser/decoder running
        // and mark the resumed AU as a discontinuity. A full flush here can
        // race MediaCore ingress recovery and create a recovery storm.
        return HidGstAudioRecoveryAction::NewSegment;
    case HidGstAudioGapKind::SequenceLoss:
    case HidGstAudioGapKind::CursorHardJump:
        return HidGstAudioRecoveryAction::FlushSegment;
    case HidGstAudioGapKind::StreamRestart:
        return HidGstAudioRecoveryAction::ResetBranch;
    }
    return HidGstAudioRecoveryAction::ContinuePll;
}

inline const char* hidGstAudioClockStateName(HidGstAudioClockState state)
{
    switch (state) {
    case HidGstAudioClockState::Idle: return "idle";
    case HidGstAudioClockState::Acquiring: return "acquiring";
    case HidGstAudioClockState::Locked: return "locked";
    case HidGstAudioClockState::Rephase: return "rephase";
    case HidGstAudioClockState::CatchUp: return "catchup";
    }
    return "idle";
}

struct HidGstAudioClockObservation {
    std::uint32_t seqId = 0;
    std::uint64_t cursorUs = 0;
    std::uint64_t samples = 1024;
    std::uint64_t arrivalNs = 0;
    std::uint64_t deviceTargetNs = 0;
    std::uint64_t liveTargetNs = 0;
    // Audio-branch resume target. SourceSilenceResume establishes a fresh
    // branch-local segment at the configured playout lead without inheriting
    // the old session mapper's accumulated phase debt.
    std::uint64_t resumeTargetNs = 0;
    // Current shared Gst clock, without playout delay.  Zero keeps the
    // model/test compatibility path where liveTargetNs is the only hint.
    std::uint64_t clockNowNs = 0;
    // Configured branch playout lead. The default NearCast value is 300 ms.
    std::uint32_t playoutDelayMs = 0;
    std::uint64_t queueAgeMs = 0;
    std::uint32_t sampleRate = 48000;
    bool explicitDiscontinuity = false;
};

// Choose the target for an audio branch that resumes after the source stopped
// emitting AAC. The new segment uses the configured playout lead so it stays
// aligned with the continuously running video branch, but never inherits an
// old submitted endpoint or the session mapper's accumulated future debt.
inline std::uint64_t hidGstAudioResumeTargetNs(
    std::uint64_t clockNowNs,
    std::uint64_t lastSubmittedEndNs,
    std::uint64_t nominalDurationNs,
    std::uint32_t playoutDelayMs = 0) noexcept
{
    constexpr std::uint64_t kMinimumLeadNs = 20'000'000ULL;
    constexpr std::uint64_t kMaximumFrameLeadNs = 50'000'000ULL;
    (void)lastSubmittedEndNs;
    const auto safetyNs = std::max(
        kMinimumLeadNs,
        std::min(nominalDurationNs, kMaximumFrameLeadNs));
    const auto configuredLeadNs =
        static_cast<std::uint64_t>(playoutDelayMs) * 1'000'000ULL;
    // Preserve a frame-sized scheduling margin when the configured lead is
    // explicitly zero.
    const auto leadNs = configuredLeadNs != 0 ? configuredLeadNs : safetyNs;
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    const auto promptTarget = clockNowNs > maximum - leadNs
        ? maximum
        : clockNowNs + leadNs;
    return promptTarget;
}

struct HidGstAudioClockDecision {
    HidGstAudioGapKind gap = HidGstAudioGapKind::Continuous;
    HidGstAudioRecoveryAction recoveryAction =
        HidGstAudioRecoveryAction::ContinuePll;
    HidGstAudioClockState state = HidGstAudioClockState::Acquiring;
    bool accepted = true;
    bool reanchor = false;
    bool flush = false;
    bool discontinuity = false;
    std::uint64_t ptsNs = 0;
    std::uint64_t durationNs = 0;
    std::int64_t phaseErrorNs = 0;
    double rateEstimatePpm = 0.0;
    double rateCorrectionPpm = 0.0;
};

// A small, deterministic audio clock discipline model. It deliberately does
// not touch Gst objects; the audio control thread turns its decision into a
// buffer PTS/duration and the sink's native resampler follows the shared
// GstSystemClock. Gaps are classified before they can contaminate the rate
// estimator, which is important for NT10's "no packet while silent" contract.
class HidGstAudioClockDiscipline {
public:
    // A source-side capture pause does not need to last a full second.  The
    // real NT10 trace that motivated this discipline contained a roughly
    // 494 ms cursor/arrival advance with seq+1.  Require 100 ms plus matching
    // cursor and arrival movement so ordinary 20--30 ms packet jitter remains
    // continuous while a genuine source-silence resume is rephased promptly.
    static constexpr std::uint64_t kSourceSilenceMinimumNs = 100'000'000ULL;
    static constexpr std::uint64_t kHardBackwardUs = 100'000ULL;
    static constexpr std::uint64_t kHardForwardExtraUs = 2'000'000ULL;
    static constexpr std::uint64_t kMaxBacklogMs = 500ULL;
    static constexpr std::uint64_t kCatchUpTargetMs = 300ULL;
    static constexpr double kMaxRatePpm = 200.0;
    static constexpr double kMaxRateSlewPpmPerSecond = 2.0;
    static constexpr double kPhaseTimeConstantSeconds = 30.0;
    static constexpr double kRateTimeConstantSeconds = 60.0;
    static constexpr double kPhaseRecoverySeconds = 300.0;
    static constexpr std::uint64_t kRateObservationWindowNs = 5ULL * 60ULL * 1'000'000'000ULL;
    static constexpr std::uint64_t kRateObservationWarmupNs = 30ULL * 1'000'000'000ULL;

    void reset()
    {
        *this = {};
        state_ = HidGstAudioClockState::Idle;
    }

    void open(std::uint32_t sampleRate)
    {
        reset();
        sampleRate_ = sampleRate == 0 ? 48000U : sampleRate;
        state_ = HidGstAudioClockState::Acquiring;
    }

    // Rephase a branch after a bounded queue catch-up or source silence while
    // retaining the long-term rate estimate.  The observation window and
    // phase integrator are intentionally restarted at the next AU; this
    // avoids treating a discontinuity as a clock-rate sample.
    void rephase()
    {
        const auto sampleRate = sampleRate_;
        const auto estimated = estimatedRatePpm_;
        const auto applied = appliedRatePpm_;
        reset();
        sampleRate_ = sampleRate == 0 ? 48000U : sampleRate;
        estimatedRatePpm_ = std::clamp(estimated, -kMaxRatePpm, kMaxRatePpm);
        appliedRatePpm_ = std::clamp(applied, -kMaxRatePpm, kMaxRatePpm);
        state_ = HidGstAudioClockState::Acquiring;
    }

    HidGstAudioClockDecision observe(const HidGstAudioClockObservation& observation)
    {
        HidGstAudioClockDecision decision;
        decision.state = state_;
        const auto samples = std::max<std::uint64_t>(1, observation.samples);
        const auto rate = observation.sampleRate == 0 ? sampleRate_ : observation.sampleRate;
        sampleRate_ = rate;

        if (!active_) {
            establishAnchor(observation);
            decision.reanchor = true;
            decision.discontinuity = observation.explicitDiscontinuity;
            decision.gap = observation.explicitDiscontinuity
                ? HidGstAudioGapKind::StreamRestart
                : HidGstAudioGapKind::Continuous;
            decision.recoveryAction = hidGstAudioRecoveryActionFor(
                decision.gap, false);
            return makeBufferDecision(decision, observation, samples);
        }

        const auto seqDelta = static_cast<std::uint32_t>(
            observation.seqId - lastSeqId_);
        if (seqDelta == 0 || seqDelta >= 0x80000000U) {
            decision.accepted = false;
            decision.state = state_;
            return decision;
        }
        const auto arrivalDeltaNs = observation.arrivalNs > lastArrivalNs_
            ? observation.arrivalNs - lastArrivalNs_ : 0;
        const auto expectedUs = samplesToUs(lastSamples_, sampleRate_);
        std::int64_t cursorDeltaUs = 0;
        if (observation.cursorUs >= lastCursorUs_) {
            const auto delta = observation.cursorUs - lastCursorUs_;
            cursorDeltaUs = static_cast<std::int64_t>(
                std::min<std::uint64_t>(delta, std::numeric_limits<std::int64_t>::max()));
        } else {
            const auto delta = lastCursorUs_ - observation.cursorUs;
            cursorDeltaUs = -static_cast<std::int64_t>(
                std::min<std::uint64_t>(delta, std::numeric_limits<std::int64_t>::max()));
        }
        const auto arrivalDeltaUs = arrivalDeltaNs / 1000ULL;

        decision.gap = classify(
            observation, seqDelta, cursorDeltaUs, expectedUs, arrivalDeltaUs);
        const bool backlogOverBudget = observation.queueAgeMs > kMaxBacklogMs;
        decision.recoveryAction = hidGstAudioRecoveryActionFor(
            decision.gap, backlogOverBudget);
        if (decision.gap == HidGstAudioGapKind::HostBacklog &&
            !backlogOverBudget) {
            // Host scheduling did not advance the source clock. Do not feed
            // this arrival interval into the PLL and do not move its anchor;
            // simply preserve the continuous sample timeline.
            decision.state = state_;
            return makeBufferDecision(decision, observation, samples);
        }
        if (decision.gap != HidGstAudioGapKind::Continuous) {
            decision.reanchor = true;
            decision.discontinuity = true;
            decision.flush = decision.recoveryAction ==
                    HidGstAudioRecoveryAction::FlushSegment ||
                decision.recoveryAction == HidGstAudioRecoveryAction::ResetBranch;
            const bool hard = decision.gap == HidGstAudioGapKind::CursorHardJump;
            if (hard) {
                estimatedRatePpm_ = 0.0;
                appliedRatePpm_ = 0.0;
            }
            auto anchorObservation = observation;
            if (decision.gap == HidGstAudioGapKind::CursorHardJump &&
                observation.liveTargetNs != 0) {
                anchorObservation.deviceTargetNs = observation.liveTargetNs;
            } else if (decision.gap == HidGstAudioGapKind::SourceSilenceResume) {
                // NT10 does not emit AAC while silent.  The resume AU carries
                // the first timestamp of a new audio segment.  Never preserve
                // the old session mapper here: its long-term phase debt can
                // place the AU seconds in the future and make the feeder
                // replay/accumulate old AAC. The renderer clears that old
                // branch timeline bookkeeping before submitting this AU.
                const auto resumeTarget = observation.resumeTargetNs != 0
                    ? observation.resumeTargetNs
                    : (observation.clockNowNs != 0
                        ? hidGstAudioResumeTargetNs(
                            observation.clockNowNs,
                            0,
                            std::max<std::uint64_t>(
                                1,
                                samples * 1'000'000'000ULL /
                                    std::max<std::uint32_t>(1, sampleRate_)),
                            observation.playoutDelayMs)
                        : observation.liveTargetNs);
                if (resumeTarget != 0) {
                    anchorObservation.deviceTargetNs = resumeTarget;
                }
                // Keep the long-term device/sample-rate estimate, but do not
                // carry a phase-debt correction into the new segment.
                appliedRatePpm_ = std::clamp(
                    estimatedRatePpm_, -kMaxRatePpm, kMaxRatePpm);
            } else if (decision.flush && observation.liveTargetNs != 0) {
                anchorObservation.deviceTargetNs = std::max(
                    observation.deviceTargetNs, observation.liveTargetNs);
            }
            establishAnchor(anchorObservation);
            // A source pause is a new audio segment, not a latency catch-up
            // episode. It intentionally does not flush the Gst branch.
            state_ = decision.flush
                ? HidGstAudioClockState::CatchUp
                : HidGstAudioClockState::Rephase;
            decision.state = state_;
            return makeBufferDecision(decision, anchorObservation, samples);
        }

        // Once an audio segment has been re-anchored, continue phase
        // observations in that branch-local cursor domain.  Re-reading the
        // session mapper here would reintroduce the old silence interval and
        // its accumulated phase debt on every resumed AU.
        auto segmentObservation = observation;
        if (observation.cursorUs >= anchorCursorUs_) {
            const auto maximum = std::numeric_limits<std::uint64_t>::max();
            const auto cursorDeltaUs = observation.cursorUs - anchorCursorUs_;
            const auto cursorDeltaNs = cursorDeltaUs > maximum / 1000ULL
                ? maximum : cursorDeltaUs * 1000ULL;
            segmentObservation.deviceTargetNs = anchorTargetNs_ > maximum - cursorDeltaNs
                ? maximum : anchorTargetNs_ + cursorDeltaNs;
        }
        const auto rawPhase = signedDifference(
            segmentObservation.deviceTargetNs, nextTargetExactNs_);
        const auto elapsedNs = observation.arrivalNs > lastArrivalNs_
            ? observation.arrivalNs - lastArrivalNs_ : 0;
        updatePhase(rawPhase, elapsedNs);
        updateRateWindow(observation, elapsedNs, seqDelta);
        updateAppliedRate(elapsedNs);
        state_ = rateWindow_.size() >= 2 && rateWindowSpanNs() >= kRateObservationWarmupNs
            ? HidGstAudioClockState::Locked
            : HidGstAudioClockState::Acquiring;
        decision.state = state_;
        return makeBufferDecision(decision, observation, samples);
    }

    HidGstAudioClockState state() const noexcept { return state_; }
    double rateEstimatePpm() const noexcept { return estimatedRatePpm_; }
    double rateCorrectionPpm() const noexcept { return appliedRatePpm_; }
    std::int64_t phaseErrorNs() const noexcept { return filteredPhaseErrorNs_; }
    std::uint64_t cumulativeSamples() const noexcept { return cumulativeSamples_; }
    std::uint64_t anchorCursorUs() const noexcept { return anchorCursorUs_; }
    std::uint64_t anchorTargetNs() const noexcept { return anchorTargetNs_; }
    bool active() const noexcept { return active_; }

    // A branch re-anchor may produce a candidate target earlier than the end
    // of an AU that was already submitted to Gst.  Move the internal exact
    // accumulator forward so the next observation cannot recreate a backward
    // PTS after the renderer clamps the current AU.
    void clampNextTargetAt(std::uint64_t targetNs)
    {
        if (nextTargetExactNs_ < static_cast<long double>(targetNs)) {
            nextTargetExactNs_ = static_cast<long double>(targetNs);
        }
    }

private:
    struct RatePoint {
        std::uint64_t cursorUs = 0;
        std::uint64_t samples = 0;
        std::uint64_t arrivalNs = 0;
    };

    static std::uint64_t samplesToUs(std::uint64_t samples, std::uint32_t rate)
    {
        return rate == 0 ? 0 : (samples * 1'000'000ULL) / rate;
    }

    static std::int64_t signedDifference(std::uint64_t lhs, std::uint64_t rhs)
    {
        if (lhs >= rhs) {
            return static_cast<std::int64_t>(std::min<std::uint64_t>(
                lhs - rhs, std::numeric_limits<std::int64_t>::max()));
        }
        return -static_cast<std::int64_t>(std::min<std::uint64_t>(
            rhs - lhs, std::numeric_limits<std::int64_t>::max()));
    }

    static std::uint64_t absUs(std::int64_t value)
    {
        return value >= 0 ? static_cast<std::uint64_t>(value)
                          : static_cast<std::uint64_t>(-(value + 1)) + 1ULL;
    }

    HidGstAudioGapKind classify(
        const HidGstAudioClockObservation& observation,
        std::uint32_t seqDelta,
        std::int64_t cursorDeltaUs,
        std::uint64_t expectedUs,
        std::uint64_t arrivalDeltaUs) const
    {
        if (observation.explicitDiscontinuity) {
            return HidGstAudioGapKind::StreamRestart;
        }
        if (cursorDeltaUs < 0 && absUs(cursorDeltaUs) > kHardBackwardUs) {
            return HidGstAudioGapKind::CursorHardJump;
        }
        const auto cursorForwardUs = cursorDeltaUs > 0
            ? static_cast<std::uint64_t>(cursorDeltaUs) : 0ULL;
        if (seqDelta > 1U) {
            return HidGstAudioGapKind::SequenceLoss;
        }
        const auto cadenceTolerance = std::max<std::uint64_t>(
            2'000ULL, expectedUs / 5ULL);
        const auto cadenceError = cursorForwardUs >= expectedUs
            ? cursorForwardUs - expectedUs : expectedUs - cursorForwardUs;
        if (cadenceError <= cadenceTolerance &&
            arrivalDeltaUs <= expectedUs * 3ULL) {
            return HidGstAudioGapKind::Continuous;
        }
        if (seqDelta == 1U && cursorForwardUs > expectedUs * 3ULL &&
            (arrivalDeltaUs >= kSourceSilenceMinimumNs / 1000ULL ||
             cursorForwardUs > kHardForwardExtraUs)) {
            // NT10 emits no AAC while the source is silent and resumes with
            // seqDelta==1.  Its resume cursor is sampled from the device
            // system clock, while arrivalNs is sampled on the host; during a
            // long pause those two elapsed values can differ by many seconds
            // (host scheduling, USB polling and callback wake-up).  The
            // sequence-plus-gap contract is therefore the reliable source
            // silence signal.  Start a new segment at the bounded audio-branch
            // resume target when the mapped cursor target has already
            // expired; do not classify this expected resume as CursorHardJump,
            // which would flush AAC and produce the audible accelerated/
            // gargling tail.
            return HidGstAudioGapKind::SourceSilenceResume;
        }
        if (arrivalDeltaUs >= kSourceSilenceMinimumNs / 1000ULL) {
            if (observation.queueAgeMs > 300 || cursorForwardUs <= expectedUs * 3ULL) {
                return HidGstAudioGapKind::HostBacklog;
            }
        }
        // Positive cursor advances with seq+1 are source resumes by contract;
        // hard-jump handling is reserved for cursor regressions and explicit
        // discontinuities. This avoids flushing the decoder for NT10's normal
        // no-packet interval while preserving the backward-jump fence above.
        return HidGstAudioGapKind::Continuous;
    }

    void establishAnchor(const HidGstAudioClockObservation& observation)
    {
        active_ = true;
        anchorCursorUs_ = observation.cursorUs;
        anchorTargetNs_ = observation.deviceTargetNs;
        nextTargetExactNs_ = static_cast<long double>(observation.deviceTargetNs);
        cumulativeSamples_ = 0;
        lastSeqId_ = observation.seqId;
        lastCursorUs_ = observation.cursorUs;
        lastArrivalNs_ = observation.arrivalNs;
        lastSamples_ = 0;
        filteredPhaseErrorNs_ = 0.0;
        rateWindow_.clear();
        rateWindow_.push_back({observation.cursorUs, 0, observation.arrivalNs});
        lastRatePoint_ = rateWindow_.back();
        lastRatePointValid_ = true;
    }

    HidGstAudioClockDecision makeBufferDecision(
        HidGstAudioClockDecision decision,
        const HidGstAudioClockObservation& observation,
        std::uint64_t samples)
    {
        const auto nominal = static_cast<long double>(samples) * 1'000'000'000.0L /
            static_cast<long double>(sampleRate_);
        const auto factor = 1.0L + static_cast<long double>(appliedRatePpm_) / 1'000'000.0L;
        const auto start = static_cast<std::uint64_t>(std::max<long double>(
            0.0L, std::round(nextTargetExactNs_)));
        nextTargetExactNs_ += nominal * factor;
        const auto minimumEnd = start == std::numeric_limits<std::uint64_t>::max()
            ? static_cast<long double>(start)
            : static_cast<long double>(start + 1);
        const auto end = static_cast<std::uint64_t>(std::min<long double>(
            static_cast<long double>(std::numeric_limits<std::uint64_t>::max()),
            std::max<long double>(minimumEnd, std::round(nextTargetExactNs_))));
        decision.ptsNs = start;
        decision.durationNs = std::max<std::uint64_t>(1, end - start);
        decision.phaseErrorNs = filteredPhaseErrorNs_;
        decision.rateEstimatePpm = estimatedRatePpm_;
        decision.rateCorrectionPpm = appliedRatePpm_;
        cumulativeSamples_ += samples;
        lastSeqId_ = observation.seqId;
        lastSamples_ = samples;
        lastCursorUs_ = observation.cursorUs;
        lastArrivalNs_ = observation.arrivalNs;
        return decision;
    }

    void updatePhase(std::int64_t rawPhase, std::uint64_t elapsedNs)
    {
        const auto seconds = std::max(0.001, static_cast<double>(elapsedNs) / 1'000'000'000.0);
        const auto alpha = 1.0 - std::exp(-seconds / kPhaseTimeConstantSeconds);
        filteredPhaseErrorNs_ += alpha *
            (static_cast<double>(rawPhase) - filteredPhaseErrorNs_);
    }

    void updateRateWindow(
        const HidGstAudioClockObservation& observation,
        std::uint64_t elapsedNs,
        std::uint32_t seqDelta)
    {
        if (seqDelta != 1U || elapsedNs == 0) {
            rateWindow_.clear();
            lastRatePointValid_ = false;
            return;
        }
        if (observation.cursorUs < lastCursorUs_) return;
        if (!lastRatePointValid_ ||
            observation.arrivalNs - lastRatePoint_.arrivalNs >= 1'000'000'000ULL) {
            rateWindow_.push_back({observation.cursorUs, cumulativeSamples_, observation.arrivalNs});
            lastRatePoint_ = rateWindow_.back();
            lastRatePointValid_ = true;
        }
        while (!rateWindow_.empty() &&
               observation.arrivalNs - rateWindow_.front().arrivalNs > kRateObservationWindowNs) {
            rateWindow_.pop_front();
        }
        if (rateWindow_.size() < 2) return;
        const auto& first = rateWindow_.front();
        const auto& last = rateWindow_.back();
        const auto cursorNs = (last.cursorUs - first.cursorUs) * 1000ULL;
        const auto sampleNs = (last.samples - first.samples) * 1'000'000'000ULL / sampleRate_;
        if (sampleNs < kRateObservationWarmupNs || sampleNs == 0) return;
        const auto raw = (static_cast<double>(cursorNs) /
            static_cast<double>(sampleNs) - 1.0) * 1'000'000.0;
        if (!std::isfinite(raw) || std::abs(raw) > 500.0) return;
        const auto alpha = 1.0 - std::exp(
            -static_cast<double>(elapsedNs) / 1'000'000'000.0 / kRateTimeConstantSeconds);
        estimatedRatePpm_ += alpha * (raw - estimatedRatePpm_);
        estimatedRatePpm_ = std::clamp(estimatedRatePpm_, -kMaxRatePpm, kMaxRatePpm);
    }

    void updateAppliedRate(std::uint64_t elapsedNs)
    {
        const auto phasePpm = filteredPhaseErrorNs_ /
            (kPhaseRecoverySeconds * 1'000'000'000.0);
        const auto target = std::clamp(
            estimatedRatePpm_ + phasePpm * 1'000'000.0,
            -kMaxRatePpm, kMaxRatePpm);
        const auto maxStep = kMaxRateSlewPpmPerSecond *
            static_cast<double>(elapsedNs) / 1'000'000'000.0;
        if (appliedRatePpm_ < target) {
            appliedRatePpm_ = std::min(target, appliedRatePpm_ + maxStep);
        } else {
            appliedRatePpm_ = std::max(target, appliedRatePpm_ - maxStep);
        }
    }

    std::uint64_t rateWindowSpanNs() const
    {
        return rateWindow_.size() < 2 ? 0 :
            rateWindow_.back().arrivalNs - rateWindow_.front().arrivalNs;
    }

    std::uint32_t sampleRate_ = 48000;
    HidGstAudioClockState state_ = HidGstAudioClockState::Idle;
    bool active_ = false;
    std::uint64_t anchorCursorUs_ = 0;
    std::uint64_t anchorTargetNs_ = 0;
    std::uint64_t cumulativeSamples_ = 0;
    std::uint32_t lastSeqId_ = 0;
    std::uint64_t lastCursorUs_ = 0;
    std::uint64_t lastArrivalNs_ = 0;
    std::uint64_t lastSamples_ = 0;
    long double nextTargetExactNs_ = 0.0L;
    double filteredPhaseErrorNs_ = 0.0;
    double estimatedRatePpm_ = 0.0;
    double appliedRatePpm_ = 0.0;
    std::deque<RatePoint> rateWindow_;
    RatePoint lastRatePoint_{};
    bool lastRatePointValid_ = false;
};

} // namespace nearcast::media::gstreamer
