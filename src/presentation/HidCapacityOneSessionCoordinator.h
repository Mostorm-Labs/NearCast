#pragma once

#include "presentation/PresentationAdmissionPolicy.h"
#include "presentation/PresentationCutoverCoordinator.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nearcast::presentation {

struct ReceiverBinding {
    std::string protocol;
    std::string providerInstanceId;
    std::string receiverLocalSessionId;
    std::uint64_t receiverGeneration = 0;
    std::string stableEndpointId;
};

struct ReceiverFence {
    std::uint64_t receiverGeneration = 0;
    std::uint64_t sessionSerial = 0;
    std::uint64_t handoffEpoch = 0;
};

inline bool operator==(const ReceiverFence& lhs, const ReceiverFence& rhs)
{
    return lhs.receiverGeneration == rhs.receiverGeneration &&
        lhs.sessionSerial == rhs.sessionSerial &&
        lhs.handoffEpoch == rhs.handoffEpoch;
}

inline bool operator!=(const ReceiverFence& lhs, const ReceiverFence& rhs)
{
    return !(lhs == rhs);
}

enum class ReceiverSessionState {
    Opening,
    Open,
    MediaStarting,
    MediaActive,
    Stopping,
    Closed,
    Failed,
};

enum class PresentationEligibility {
    NotEligible,
    Priming,
    MediaReady,
    Presented,
    Withdrawing,
    NotPresented,
};

enum class SessionIngressStatus {
    Submitted,
    WouldBlock,
    Stopped,
    Stale,
    Rejected,
};

enum class RetentionAction {
    Disconnect,
    KeepStandby,
    RejectNew,
};

struct RetentionRequest {
    SessionKey session;
    RetentionAction action = RetentionAction::Disconnect;
    std::uint64_t afterBindingGeneration = 0;
};

struct ConcurrentSessionSnapshot {
    SessionKey session;
    ReceiverBinding binding;
    ReceiverFence receiverFence;
    ReceiverSessionState receiverState = ReceiverSessionState::Opening;
    PresentationEligibility eligibility = PresentationEligibility::NotEligible;
    std::uint64_t trackGeneration = 0;
    std::uint64_t pipelineEpoch = 0;
    std::size_t queuedBuffers = 0;
    std::size_t queuedBytes = 0;
};

enum class PresentationControlEventKind {
    CandidateAccepted,
    CandidateBranchesBuilding,
    CandidateTimingReady,
    CandidateMediaReady,
    CutoverArmed,
    SlotBindingCommit,
    CandidateActivated,
    CandidateFailedPreCommit,
    VictimQuiescing,
    VictimBranchesRemoved,
    VictimRetentionAction,
};

struct PresentationControlEvent {
    PresentationControlEventKind kind =
        PresentationControlEventKind::CandidateAccepted;
    SessionKey candidate;
    std::optional<SessionKey> victim;
    std::uint64_t transactionId = 0;
    SlotId slotId = 0;
    std::uint64_t bindingGeneration = 0;
    std::uint64_t order = 0;
};

class HidCapacityOneSessionCoordinator {
public:
    using CandidatePreparation = std::function<bool(const SessionKey&)>;

    explicit HidCapacityOneSessionCoordinator(
        std::uint32_t presentationCapacity = 1,
        std::size_t ingressBufferCapacity = 4,
        std::size_t ingressByteCapacity = 8U * 1024U * 1024U,
        CandidatePreparation candidatePreparation = {});

    std::optional<SessionKey> OpenSession(const ReceiverBinding& binding);
    bool CloseSession(const SessionKey& session,
                      const ReceiverFence& receiverFence);
    bool MarkReceiverOpen(const SessionKey& session,
                          const ReceiverFence& receiverFence);
    bool MarkPriming(const SessionKey& session,
                     const ReceiverFence& receiverFence,
                     std::uint64_t trackGeneration,
                     std::uint64_t pipelineEpoch);
    bool RebindPipelineEpoch(const SessionKey& session,
                             const ReceiverFence& receiverFence,
                             std::uint64_t trackGeneration,
                             std::uint64_t oldPipelineEpoch,
                             std::uint64_t newPipelineEpoch);
    bool AdvanceReceiverFence(const SessionKey& session,
                              const ReceiverFence& expected,
                              const ReceiverFence& next);
    bool QuiescePresentation(const SessionKey& session,
                             const ReceiverFence& receiverFence);
    SessionIngressStatus SubmitIngress(const SessionKey& session,
                                       const ReceiverFence& receiverFence,
                                       std::uint64_t trackGeneration,
                                       std::uint64_t pipelineEpoch,
                                       std::size_t bytes);
    std::size_t DrainIngress(const SessionKey& session,
                             std::size_t maximumBuffers);
    bool QueueMediaReady(const SessionKey& session,
                         const ReceiverFence& receiverFence,
                         std::uint64_t trackGeneration,
                         std::uint64_t pipelineEpoch,
                         std::uint64_t absoluteReadyTargetNs);
    std::vector<RetentionRequest> DrainMediaReady(const std::vector<SessionKey>& protectedSessions = {});

    std::optional<ConcurrentSessionSnapshot> Snapshot(
        const SessionKey& session) const;
    std::optional<SessionKey> PresentedSession() const;
    std::vector<SessionKey> PresentedSessions() const;
    PresentationSlot Slot() const;
    std::vector<PresentationSlot> Slots() const;
    const std::vector<PresentationControlEvent>& Events() const noexcept;

private:
    struct SessionState {
        SessionKey session;
        ReceiverBinding binding;
        ReceiverFence receiverFence;
        ReceiverSessionState receiverState = ReceiverSessionState::Opening;
        PresentationEligibility eligibility = PresentationEligibility::NotEligible;
        std::uint64_t trackGeneration = 0;
        std::uint64_t pipelineEpoch = 0;
        std::vector<std::size_t> ingress;
        std::size_t queuedBytes = 0;
    };

    struct PendingReady {
        SessionKey session;
        std::uint64_t absoluteReadyTargetNs = 0;
    };

    SessionState* Find(const SessionKey& session);
    const SessionState* Find(const SessionKey& session) const;
    bool Current(const SessionState& state,
                 const ReceiverFence& receiverFence,
                 std::uint64_t trackGeneration,
                 std::uint64_t pipelineEpoch) const;
    void Record(PresentationControlEventKind kind,
                const SessionKey& candidate,
                std::optional<SessionKey> victim,
                const CutoverToken& token,
                std::uint64_t bindingGeneration);

    std::uint32_t presentationCapacity_ = 1;
    std::size_t ingressBufferCapacity_ = 1;
    std::size_t ingressByteCapacity_ = 1;
    CandidatePreparation candidatePreparation_;
    PresentationAdmissionPolicy admission_;
    PresentationSlotManager slots_;
    std::map<std::pair<std::string, std::uint64_t>, SessionState> sessions_;
    std::map<std::string, std::uint64_t> nextGenerationById_;
    std::vector<PendingReady> pendingReady_;
    std::vector<PresentationControlEvent> events_;
    std::uint64_t nextTransactionId_ = 1;
    std::uint64_t nextAdmissionSequence_ = 1;
    std::uint64_t nextEventOrder_ = 1;
};

} // namespace nearcast::presentation
