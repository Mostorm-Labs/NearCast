#pragma once
#include "control/PresentationSettingsStore.h"
#include "axent/control/control_contract.hpp"
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nearcast::control {
using ControlJson = nlohmann::json;
struct UnifiedControlLimits {
    std::uint32_t maxPendingOperations=64, maxPendingPerClient=16, maxRetainedResults=1024;
    std::uint32_t replayWindowMs=300000, maxEventBufferEvents=1024, maxEventBufferBytes=4194304;
    std::uint32_t maxRequestBytes=65536, maxSnapshotBytes=1048576;
};
struct UnifiedControlEvent {std::string name;ControlJson data;};
struct UnifiedOwnerResult {
    bool accepted=false, committed=false;
    axent::control::ControlStatus status=axent::control::ControlStatus::unavailable();
    std::string reason="OWNER_UNAVAILABLE", cleanup="notApplicable";
};
struct UnifiedControlOwner {
    // Host lane only. Capture returns one atomic runtime projection plus the
    // latest host-owned provider/window facts; never independently splice slots.
    std::function<ControlJson()> capture;
    std::function<UnifiedOwnerResult(const ControlJson&,bool,bool)> mutatePresentation;
    std::function<UnifiedOwnerResult(const std::string&,const ControlJson&)> applySetting;
    std::function<bool(std::vector<UnifiedControlEvent>)> publish;
    std::function<UnifiedOwnerResult(const ControlJson&)> mutateFocus;
    std::function<axent::control::ControlResult(const std::string&,const ControlJson&)> touchback;
};
struct UnifiedControlOptions {
    std::string runtimeInstanceId;
    ControlJson defaults, startup, settingsCapability, presentationCapability, audioCapability;
    ControlJson webcastBackendCapability; // Optional independent backend observation stream.
    ControlJson airplayCapability;
    ControlJson touchbackCapability;
    bool supportsTouchbackResolutionPreference=false;
    ControlJson legacyMethods=ControlJson::array();
    std::vector<std::string> lockedFields;
    UnifiedControlLimits limits;
    std::shared_ptr<IPresentationSettingsStore> store;
    SettingsStoreObservation initialStore;
    std::function<std::chrono::steady_clock::time_point()> monotonicNow;
};

// Product owner for queues/results/settings and feature commit publication.
// Call only copies/adopts bounded work; Poll executes on the serialized host
// lane. Store I/O runs on a separate worker without holding this service's lock.
class UnifiedControlService final {
public:
    UnifiedControlService(UnifiedControlOptions,UnifiedControlOwner);
    ~UnifiedControlService();
    UnifiedControlService(const UnifiedControlService&)=delete;
    UnifiedControlService& operator=(const UnifiedControlService&)=delete;
    axent::control::ControlResult Call(const std::string& method,const ControlJson& params);
    void Poll();
    void Shutdown();
    std::string RuntimeInstanceId() const;
    SettingsStoreObservation StoredSettings() const;
    // Called on the host lane for saved startup options and receiver-only
    // preferences. Shares the lease, revision and observations with P1.
    axent::control::ControlResult WriteReceiverSettings(const ControlJson& patch,
        std::optional<SettingsRestoreSource> restore, std::uint64_t expectedStoreRevision);
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
std::string NewControlUuid();
UnifiedControlOptions DefaultUnifiedControlOptions();
ControlJson ResolvePresentationSettings(const ControlJson& defaults, const SettingsStoreObservation& stored,
    const ControlJson& startupOverrides = ControlJson::object(), bool internalDebug = false);
} // namespace nearcast::control
