#include "airplay/AirPlayReceiverHost.h"

#include "airplay/AirPlayEventPayload.h"

#include "CastSourceCoordinator.h"
#include "Log.h"
#include "axent/control/control_contract.hpp"

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
#include "airplay/uxplay_runtime.h"
#endif

#include <cstdint>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

namespace {

const wchar_t* EnabledText(bool enabled)
{
    return enabled ? L"enabled" : L"disabled";
}

const wchar_t* SetText(const std::wstring& value)
{
    return value.empty() ? L"not-set" : L"set";
}

constexpr std::uint16_t AxentStatusCode(axent::control::ControlStatus status) noexcept
{
    return static_cast<std::uint16_t>(status.code);
}

bool IsFourDigitCode(const std::wstring& value)
{
    if (value.size() != 4) {
        return false;
    }
    for (const wchar_t ch : value) {
        if (ch < L'0' || ch > L'9') {
            return false;
        }
    }
    return true;
}

std::string WideToUtf8(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(
        CP_UTF8,
        0,
        value.c_str(),
        -1,
        nullptr,
        0,
        nullptr,
        nullptr);
    if (required <= 1) {
        return {};
    }

    std::string result(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        value.c_str(),
        -1,
        result.data(),
        required,
        nullptr,
        nullptr);
    result.resize(static_cast<std::size_t>(required - 1));
    return result;
}

std::wstring Utf8ToWide(const char* value)
{
    if (value == nullptr || value[0] == '\0') {
        return {};
    }

    const int required = MultiByteToWideChar(CP_UTF8, 0, value, -1, nullptr, 0);
    if (required <= 1) {
        return L"<invalid-utf8>";
    }

    std::wstring result(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value, -1, result.data(), required);
    result.resize(static_cast<std::size_t>(required - 1));
    return result;
}

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
void UxPlayLogCallbackWithHost(void* userdata, int level, const char* message)
{
    auto* host = static_cast<AirPlayReceiverHost*>(userdata);
    if (host != nullptr && !host->ShouldForwardUxPlayLog(level, message)) {
        return;
    }
    const std::wstring wideMessage = Utf8ToWide(message);
    Log::Write(L"UxPlay[%d]: %s", level, wideMessage.c_str());
}

void UxPlayEventCallback(void* userdata, const char* eventName, const char* payloadJson)
{
    auto* host = static_cast<AirPlayReceiverHost*>(userdata);
    if (host == nullptr || eventName == nullptr) {
        return;
    }
    host->HandleUxPlayEvent(Utf8ToWide(eventName), payloadJson != nullptr ? payloadJson : "");
}
#endif

const wchar_t* AirPlayAuthModeName(AirPlayAuthMode mode)
{
    switch (mode) {
    case AirPlayAuthMode::None: return L"none";
    case AirPlayAuthMode::Pin: return L"Apple-style PIN pairing";
    case AirPlayAuthMode::RandomPassword: return L"UxPlay password toast(random 4-digit)";
    case AirPlayAuthMode::FixedPassword: return L"UxPlay password(fixed 4-digit)";
    }
    return L"unknown";
}

const char* AirPlayAuthConfigMode(AirPlayAuthMode mode, bool fixedPin)
{
    switch (mode) {
    case AirPlayAuthMode::None: return "none";
    case AirPlayAuthMode::Pin: return fixedPin ? "fixed-pin" : "random-pin";
    case AirPlayAuthMode::RandomPassword: return "random-password";
    case AirPlayAuthMode::FixedPassword: return "fixed-password";
    }
    return "unknown";
}

std::wstring ConfiguredAirPlayCredential(const AirPlayAppOptions& options)
{
    if (options.authMode == AirPlayAuthMode::Pin) {
        return options.pin;
    }
    if (options.authMode == AirPlayAuthMode::FixedPassword) {
        return options.password;
    }
    return {};
}

} // namespace

AirPlayReceiverHost::AirPlayReceiverHost() = default;

AirPlayReceiverHost::~AirPlayReceiverHost()
{
    Shutdown();
}

HRESULT AirPlayReceiverHost::StartRuntimeLocked()
{
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    const std::wstring configuredCredential = ConfiguredAirPlayCredential(options_);
#if defined(NEARCAST_AIRPLAY_HOST_TESTING)
    if (runtimeStartObserver_) {
        runtimeStartObserver_(options_.name);
        backendStartupPending_ = false;
        receiverPhase_ = L"ready";
        sessionState_ = L"idle";
        registrationState_ = "registering";
        return S_OK;
    }
#endif

    UxPlayRuntimeOptions runtimeOptions;
    runtimeOptions.name = WideToUtf8(options_.name);
    runtimeOptions.authMode = options_.authMode;
    runtimeOptions.pin = WideToUtf8(options_.pin);
    runtimeOptions.password = WideToUtf8(options_.password);
    runtimeOptions.videoSink = WideToUtf8(options_.videoSink);
    runtimeOptions.websocketPort = static_cast<std::uint16_t>(options_.websocketPort);
    runtimeOptions.enableAudio = options_.enableAudio;
    // The receiver keeps AirPlay mute state across mirror sessions, just as
    // HID keeps its last user-selected state across stream generations.  The
    // command-line value seeds the first runtime only; later session starts
    // must not overwrite an explicit user unmute.
    runtimeOptions.startMuted = !options_.enableAudio || audioMuted_;
    runtimeOptions.closeFrozenVideoOnNetworkReset = true;
    runtimeOptions.debug = options_.debug;
    runtimeOptions.tracePackets = options_.tracePackets;
    runtimeOptions.logCallback = UxPlayLogCallbackWithHost;
    runtimeOptions.logUserdata = this;
    runtimeOptions.eventCallback = UxPlayEventCallback;
    runtimeOptions.eventUserdata = this;

    Log::Write(
        L"AirPlay runtime mode: UxPlay native window=enabled, name='%s', videoSink='%s', "
        L"auth=%s, audioStartMuted=%s, noHostNameSuffix=enabled, fullscreen=enabled, "
        L"nohold=enabled, nofreeze=enabled, offlineReset=UxPlay-default, "
        L"debug=%s, packetTrace=%s, sharedTexture=disabled, "
        L"NearHub Cast hosted HWND=disabled.",
        options_.name.c_str(),
        options_.videoSink.c_str(),
        AirPlayAuthModeName(options_.authMode),
        runtimeOptions.startMuted ? L"true" : L"false",
        options_.debug ? L"true" : L"false",
        options_.tracePackets ? L"true" : L"false");

    runtime_ = std::make_unique<UxPlayRuntime>();
    registrationState_ = "registering";
    registeredServiceName_.clear();
    registeredServicePort_ = 0;
    registrationErrorCode_ = 0;
    const HRESULT startHr = runtime_->Start(runtimeOptions);
    if (FAILED(startHr)) {
        Log::Write(L"UxPlayRuntime::Start failed: 0x%08X.", static_cast<unsigned int>(startHr));
        runtime_.reset();
        receiverPhase_ = L"failed";
        sessionState_ = L"failed";
        registrationState_ = "failed";
        backendStartupPending_ = false;
        return startHr;
    }

    backendStartupPending_ = false;
    receiverPhase_ = L"ready";
    sessionState_ = L"idle";
    sessionId_.clear();
    sourceName_.clear();
    pinVisible_ = false;
    currentPinCode_ = configuredCredential;
    pinRequired_ = options_.authMode != AirPlayAuthMode::None;
    Log::Write(L"UxPlayRuntime started in-process.");
    return S_OK;
#else
    receiverPhase_ = L"disabled";
    sessionState_ = L"unsupported";
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
}

void AirPlayReceiverHost::MarkRuntimeStoppedLocked()
{
    receiverPhase_ = L"stopped";
    sessionState_ = L"ended";
    sessionId_.clear();
    sourceName_.clear();
    currentPinCode_.clear();
    pinVisible_ = false;
    registrationState_ = "stopped";
    registeredServiceName_.clear();
    registeredServicePort_ = 0;
    registrationErrorCode_ = 0;
    restartInProgress_ = false;
    backendStartupPending_ = false;
}

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
std::unique_ptr<UxPlayRuntime> AirPlayReceiverHost::TakeRuntimeForStopLocked()
{
    if (!runtime_) {
        MarkRuntimeStoppedLocked();
        return nullptr;
    }
    Log::Write(L"Stopping UxPlay runtime.");
    receiverPhase_ = L"stopping";
    sessionState_ = L"stopping";
    sessionId_.clear();
    sourceName_.clear();
    currentPinCode_.clear();
    pinVisible_ = false;
    registrationState_ = "stopped";
    registeredServiceName_.clear();
    registeredServicePort_ = 0;
    registrationErrorCode_ = 0;
    pendingUxPlayEvents_.clear();
    return std::move(runtime_);
}

void AirPlayReceiverHost::DestroyRuntimeOutsideLock(std::unique_ptr<UxPlayRuntime> runtime)
{
    if (!runtime) {
        return;
    }
    runtime->Destroy();
    Log::Write(L"UxPlay runtime stopped with code %d.", runtime->ExitCode());
}

bool AirPlayReceiverHost::ActiveSessionLocked() const
{
    return receiverPhase_ == L"authenticating" ||
        receiverPhase_ == L"rendering" ||
        sessionState_ == L"waitingForPassword" ||
        sessionState_ == L"casting" ||
        !sessionId_.empty();
}

HRESULT AirPlayReceiverHost::StopCurrentSessionOnRunThread(std::wstring_view reason,
                                                           bool refreshDiscovery)
{
    const std::wstring reasonText(reason);
    UxPlayRuntime* runtime = nullptr;
    bool waitForTeardown = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!runtime_) {
            return S_OK;
        }
        waitForTeardown = ActiveSessionLocked();
        receiverPhase_ = L"stopping";
        sessionState_ = L"stopping";
        privacyStopAwaitingTeardown_ = waitForTeardown;
        privacyStopTeardownCompleted_ = false;
        runtime = runtime_.get();
    }

    NotifyStatusChanged();
    Log::Write(L"AirPlay StopCurrentSession on supervisor thread reason=%s refreshDiscovery=%s",
        reasonText.c_str(), refreshDiscovery ? L"true" : L"false");
    const HRESULT hr = runtime->StopCurrentSession(refreshDiscovery);
    Log::Write(L"AirPlay StopCurrentSession requested hr=0x%08X reason=%s refreshDiscovery=%s",
        static_cast<unsigned int>(hr),
        reasonText.c_str(),
        refreshDiscovery ? L"true" : L"false");
    if (FAILED(hr) || !waitForTeardown) {
        std::lock_guard<std::mutex> lock(mutex_);
        privacyStopAwaitingTeardown_ = false;
        privacyStopTeardownCompleted_ = false;
        return hr;
    }

    std::unique_lock<std::mutex> lock(mutex_);
    if (!restartCv_.wait_for(lock, std::chrono::seconds(10), [this]() {
            return privacyStopTeardownCompleted_ || shutdownRequested_;
        })) {
        Log::Write(L"AirPlay StopCurrentSession timed out waiting for UxPlay renderer teardown.");
        privacyStopAwaitingTeardown_ = false;
        privacyStopTeardownCompleted_ = false;
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    privacyStopAwaitingTeardown_ = false;
    privacyStopTeardownCompleted_ = false;
    Log::Write(L"AirPlay StopCurrentSession observed UxPlay renderer teardown complete.");
    return hr;
}

HRESULT AirPlayReceiverHost::RequestStopCurrentSession(std::wstring_view reason,
                                                       bool refreshDiscovery)
{
    const std::wstring reasonText(reason);
    if (std::this_thread::get_id() == runThreadId_) {
        return StopCurrentSessionOnRunThread(reason, refreshDiscovery);
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!runtime_ || shutdownRequested_) {
            return S_OK;
        }
        receiverPhase_ = L"stopping";
        sessionState_ = L"stopping";
        privacyStopReason_ = reasonText;
        privacyStopRefreshDiscovery_ = refreshDiscovery;
        privacyStopCompleted_ = false;
        privacyStopResult_ = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        privacyStopRequested_ = true;
    }
    NotifyStatusChanged();
    restartCv_.notify_all();

    std::unique_lock<std::mutex> lock(mutex_);
    if (!restartCv_.wait_for(lock, std::chrono::seconds(12), [this]() {
            return privacyStopCompleted_ || shutdownRequested_;
        })) {
        Log::Write(L"AirPlay session stop timed out waiting for supervisor stop.");
        privacyStopRequested_ = false;
        privacyStopRefreshDiscovery_ = false;
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    if (shutdownRequested_) {
        return S_OK;
    }
    return privacyStopResult_;
}
#endif

bool AirPlayReceiverHost::RuntimeRunningLocked() const
{
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    return runtime_ && runtime_->Running();
#else
    return false;
#endif
}

void AirPlayReceiverHost::NotifyStatusChanged() const
{
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = statusChanged_;
    }
    if (callback) {
        callback();
    }
}

void AirPlayReceiverHost::QueueControlEvent(std::wstring_view eventName, nlohmann::json data)
{
    ControlEventCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = controlEvent_;
    }
    if (callback) {
        callback(eventName, std::move(data));
    }
}

void AirPlayReceiverHost::QueueBackendChangedEvent()
{
    const nlohmann::json snapshot = StatusSnapshot(false);
    const auto backend = snapshot.find("backend");
    QueueControlEvent(
        L"cast.backendChanged",
        {
            {"changedFields", nlohmann::json::array({"state", "discoverable"})},
            {"state", backend != snapshot.end() && backend->is_object()
                ? *backend
                : nlohmann::json::object()},
        });
}

HRESULT AirPlayReceiverHost::Initialize(const AirPlayAppOptions& options)
{
    if (initialized_) {
        Log::Write(L"AirPlayReceiverHost::Initialize skipped because host is already initialized.");
        return S_OK;
    }

    options_ = options;
    audioMuted_ = !options_.enableAudio || options_.startMuted;
    receiverPhase_ = L"idle";
    sessionState_ = L"idle";
    pinRequired_ = options_.authMode != AirPlayAuthMode::None;
    Log::Checkpoint(L"AirPlayReceiverHost::Initialize");
    Log::Write(L"AirPlay options: name='%s' auth=%s pin=%s password=%s audio=%s startMuted=%s videoSink='%s' wsPort=%u debug=%s packetTrace=%s",
        options_.name.c_str(),
        AirPlayAuthModeName(options_.authMode),
        SetText(options_.pin),
        SetText(options_.password),
        EnabledText(options_.enableAudio),
        options_.startMuted ? L"true" : L"false",
        options_.videoSink.c_str(),
        options_.websocketPort,
        options_.debug ? L"true" : L"false",
        options_.tracePackets ? L"true" : L"false");

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    if (options_.authMode == AirPlayAuthMode::Pin &&
        !options_.pin.empty() && !IsFourDigitCode(options_.pin)) {
        Log::Write(L"Invalid --airplay-pin value. When supplied, the PIN must be exactly 4 decimal digits.");
        return E_INVALIDARG;
    }
    if (options_.authMode != AirPlayAuthMode::Pin && !options_.pin.empty()) {
        Log::Write(L"Invalid AirPlay options. A PIN value requires --airplay-pin.");
        return E_INVALIDARG;
    }
    if (options_.authMode == AirPlayAuthMode::FixedPassword &&
        !IsFourDigitCode(options_.password)) {
        Log::Write(L"Invalid --airplay-password value. UxPlay password auth must use exactly 4 decimal digits.");
        return E_INVALIDARG;
    }
    if (options_.authMode != AirPlayAuthMode::FixedPassword && !options_.password.empty()) {
        Log::Write(L"Invalid AirPlay options. A password value requires --airplay-password <1234>.");
        return E_INVALIDARG;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ensureDependency_ || !probeDependency_) {
            Log::Write(L"AirPlay dependency callbacks were not configured.");
            return E_INVALIDARG;
        }
        backendStartupPending_ = true;
        initialized_ = true;
    }
    Log::Write(L"AirPlay host configuration is valid; backend startup is deferred to the runtime supervisor thread.");
    NotifyStatusChanged();
    return S_OK;
#else
    Log::Write(L"AirPlay source mode is scaffolded. Pending work: configure with NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON and migrate UxPlay RAOP/FairPlay/DNSSD/GStreamer runtime into this in-process host.");
    Log::Write(L"Required AirPlay dependencies: GPLv3 UxPlay source, GStreamer MSVC x86_64 SDK, OpenSSL, libplist, Bonjour SDK.");
    Log::Write(L"UxPlay source has been staged under third_party/uxplay, but this build did not link it into nearcast.");

    initialized_ = true;
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
}

void AirPlayReceiverHost::SetDependencyCallbacks(std::function<bool()> ensureDependency,
                                                 std::function<bool()> probeDependency)
{
    std::lock_guard<std::mutex> lock(mutex_);
    ensureDependency_ = std::move(ensureDependency);
    probeDependency_ = std::move(probeDependency);
}

#if defined(NEARCAST_AIRPLAY_HOST_TESTING)
void AirPlayReceiverHost::SetRuntimeStartObserverForTesting(RuntimeStartObserver observer)
{
    std::lock_guard<std::mutex> lock(mutex_);
    runtimeStartObserver_ = std::move(observer);
}
#endif

void AirPlayReceiverHost::SetSourceCoordinator(CastSourceCoordinator* coordinator)
{
    sourceCoordinator_ = coordinator;
}

void AirPlayReceiverHost::SetStatusChangedCallback(StatusChangedCallback callback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    statusChanged_ = std::move(callback);
}

void AirPlayReceiverHost::SetControlEventCallback(ControlEventCallback callback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    controlEvent_ = std::move(callback);
}

HRESULT AirPlayReceiverHost::ForceStopForPrivacy(std::wstring_view reason)
{
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    const std::wstring reasonText(reason);
    Log::Write(L"AirPlay ForceStopForPrivacy reason=%s", reasonText.c_str());
    return RequestStopCurrentSession(reason, true);
#else
    UNREFERENCED_PARAMETER(reason);
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
}

AirPlayOverlayStatus AirPlayReceiverHost::OverlayStatusSnapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const std::wstring configuredPin = ConfiguredAirPlayCredential(options_);
    const std::wstring effectivePin = !currentPinCode_.empty() ? currentPinCode_ : configuredPin;
    const bool running = RuntimeRunningLocked();

    AirPlayOverlayStatus status;
    status.state = WideToUtf8(receiverPhase_);
    status.registrationState = registrationState_;
    status.serviceName = registeredServiceName_;
    status.servicePort = registeredServicePort_;
    status.registrationErrorCode = registrationErrorCode_;
    status.pinCode = WideToUtf8(effectivePin);
    status.pinAvailable = running && pinRequired_ && IsFourDigitCode(effectivePin);
    return status;
}

nlohmann::json AirPlayReceiverHost::PinCodeConfig(bool includeSensitive) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const std::wstring configuredPin = ConfiguredAirPlayCredential(options_);
    const bool fixed = !configuredPin.empty();
    const bool hasPin = fixed || !currentPinCode_.empty();
    const std::wstring effectivePin = !currentPinCode_.empty() ? currentPinCode_ : configuredPin;
    return {
        {"supported", true},
        {"protocol", "airplay"},
        {"required", pinRequired_},
        {"mode", AirPlayAuthConfigMode(options_.authMode, fixed)},
        {"visible", pinVisible_},
        {"hasPinCode", hasPin},
        {"pinCode", includeSensitive && hasPin ? nlohmann::json(WideToUtf8(effectivePin)) : nlohmann::json(nullptr)},
        {"redacted", hasPin && !includeSensitive},
        {"source", fixed ? "configured" : (options_.authMode == AirPlayAuthMode::None ? "none" : "uxplay-event")},
    };
}

nlohmann::json AirPlayReceiverHost::FlowControlState() const
{
    return {
        {"supported", false},
        {"notApplicable", true},
        {"source", "airplay"},
        {"reason", "uxplay-native-window-flow-control-not-wired"},
    };
}

nlohmann::json AirPlayReceiverHost::StatusSnapshot(bool includeSensitive) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const bool running = RuntimeRunningLocked();
    const bool casting = sessionState_ == L"casting";
    const std::wstring configuredPin = ConfiguredAirPlayCredential(options_);
    const bool fixedPin = !configuredPin.empty();
    const bool hasPin = fixedPin || !currentPinCode_.empty();
    const std::wstring effectivePin = !currentPinCode_.empty() ? currentPinCode_ : configuredPin;
    const std::string receiverState = running
        ? "ready"
        : (backendStartupPending_
            ? "starting"
            : ((receiverPhase_ == L"failed" || receiverPhase_ == L"stopped")
                ? "failed"
                : (initialized_ ? "ready" : "disabled")));
    const std::string backendState = running
        ? "ready"
        : (backendStartupPending_
            ? "starting"
            : (receiverPhase_ == L"failed"
                ? "failed"
                : (receiverPhase_ == L"stopped" ? "exited" : "disabled")));
    return {
        {"receiver", {
            {"role", "receiver"},
            {"protocols", nlohmann::json::array({"airplay"})},
            {"state", receiverState},
            {"receiverPhase", WideToUtf8(receiverPhase_)},
        }},
        {"session", {
            {"protocol", "airplay"},
            {"sessionId", sessionId_.empty() ? nlohmann::json(nullptr) : nlohmann::json(WideToUtf8(sessionId_))},
            {"receiverPhase", WideToUtf8(receiverPhase_)},
            {"sessionState", WideToUtf8(sessionState_)},
            {"sourceName", sourceName_.empty() ? nlohmann::json(nullptr) : nlohmann::json(WideToUtf8(sourceName_))},
        }},
        {"pinCode", {
            {"supported", true},
            {"protocol", "airplay"},
            {"required", pinRequired_},
            {"mode", AirPlayAuthConfigMode(options_.authMode, fixedPin)},
            {"visible", pinVisible_},
            {"hasPinCode", hasPin},
            {"pinCode", includeSensitive && hasPin ? nlohmann::json(WideToUtf8(effectivePin)) : nlohmann::json(nullptr)},
            {"redacted", hasPin && !includeSensitive},
        }},
        {"audio", {
            {"enabled", options_.enableAudio},
            {"muted", !options_.enableAudio || audioMuted_},
            {"effectivePlayback", options_.enableAudio && !audioMuted_},
        }},
        {"window", {
            {"hasWindow", casting},
            {"visible", casting},
            {"mode", "fullscreen"},
            {"fullscreen", true},
            {"alwaysOnTop", false},
        }},
        {"backend", {
            {"backendType", "uxplay"},
            {"state", backendState},
            {"discoverable", running},
            {"restartInProgress", restartInProgress_},
            {"displayName", WideToUtf8(options_.name)},
        }},
        {"flowControl", FlowControlState()},
    };
}

nlohmann::json AirPlayReceiverHost::StopSessionFromControl(nlohmann::json params)
{
    const std::string reason = params.value("reason", "control-stop");
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    const HRESULT hr = RequestStopCurrentSession(Utf8ToWide(reason.c_str()), false);
#else
    const HRESULT hr = HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
    return {
        {"accepted", SUCCEEDED(hr)},
        {"statusCode", SUCCEEDED(hr) ? 0 : static_cast<unsigned int>(hr)},
        {"reason", reason},
    };
}

nlohmann::json AirPlayReceiverHost::SetAirPlayNameFromControl(nlohmann::json params)
{
    const std::string name = params.value("displayName", std::string());
    const std::string apply = params.value("apply", std::string("immediate"));
    if (name.empty() || name.size() > 64 || apply != "immediate") {
        throw std::invalid_argument("invalid AirPlay name params");
    }

    const std::wstring wideName = Utf8ToWide(name.c_str());
    std::optional<nlohmann::json> pendingResult;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!RuntimeRunningLocked() && backendStartupPending_) {
            const std::wstring previous = options_.name;
            options_.name = wideName;
            pendingAirPlayName_.clear();
            pendingResult = {
                {"accepted", true},
                {"displayName", name},
                {"previousDisplayName", WideToUtf8(previous)},
                {"apply", "onNextBackendStart"},
                {"publishState", "pending"},
                {"backendType", "uxplay"},
            };
        }
    }
    if (pendingResult.has_value()) {
        Log::Write(L"AirPlay display name saved for first backend start: '%s'.", wideName.c_str());
        NotifyStatusChanged();
        return std::move(*pendingResult);
    }
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    if (std::this_thread::get_id() == runThreadId_) {
        std::wstring previous;
        std::unique_ptr<UxPlayRuntime> runtimeToStop;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            previous = options_.name;
            runtimeToStop = TakeRuntimeForStopLocked();
        }
        DestroyRuntimeOutsideLock(std::move(runtimeToStop));

        HRESULT hr = S_OK;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            options_.name = wideName;
            receiverPhase_ = L"idle";
            sessionState_ = L"idle";
            hr = StartRuntimeLocked();
        }
        NotifyStatusChanged();
        return {
            {"accepted", SUCCEEDED(hr)},
            {"displayName", name},
            {"previousDisplayName", WideToUtf8(previous)},
            {"apply", "immediate"},
            {"publishState", SUCCEEDED(hr) ? "republished" : "failed"},
            {"backendType", "uxplay"},
        };
    }
#endif

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool activeSession =
            sessionState_ == L"waitingForPassword" ||
            sessionState_ == L"casting" ||
            receiverPhase_ == L"authenticating" ||
            receiverPhase_ == L"rendering";
        if (activeSession) {
            return {
                {"accepted", false},
                {"displayName", WideToUtf8(options_.name)},
                {"requestedDisplayName", name},
                {"apply", "immediate"},
                {"publishState", "busy"},
                {"reason", "airplay-session-active"},
                {"backendType", "uxplay"},
            };
        }
        if (restartInProgress_) {
            return {
                {"accepted", false},
                {"displayName", WideToUtf8(options_.name)},
                {"requestedDisplayName", name},
                {"apply", "immediate"},
                {"publishState", "busy"},
                {"reason", "airplay-restart-in-progress"},
                {"backendType", "uxplay"},
            };
        }
        if (wideName == options_.name && RuntimeRunningLocked()) {
            return {
                {"accepted", true},
                {"displayName", name},
                {"apply", "immediate"},
                {"publishState", "unchanged"},
                {"backendType", "uxplay"},
            };
        }
        pendingAirPlayName_ = wideName;
        restartRequested_ = true;
        restartInProgress_ = true;
        restartCompleted_ = false;
        restartResult_ = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        receiverPhase_ = L"restarting";
    }
    restartCv_.notify_all();

    std::unique_lock<std::mutex> lock(mutex_);
    if (!restartCv_.wait_for(lock, std::chrono::seconds(30), [this]() {
            return restartCompleted_ || shutdownRequested_;
        })) {
        return {
            {"accepted", false},
            {"displayName", name},
            {"apply", "immediate"},
            {"publishState", "timeout"},
            {"backendType", "uxplay"},
        };
    }

    return {
        {"accepted", SUCCEEDED(restartResult_)},
        {"displayName", WideToUtf8(options_.name)},
        {"apply", "immediate"},
        {"publishState", SUCCEEDED(restartResult_) ? "republished" : "failed"},
        {"backendType", "uxplay"},
    };
}

nlohmann::json AirPlayReceiverHost::SetWindowStateFromControl(nlohmann::json params)
{
    if (!params.is_object() || !params.contains("alwaysOnTop") || !params["alwaysOnTop"].is_boolean()) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
            {"reason", "alwaysOnTop must be a boolean; true raises the AirPlay render window once"},
        };
    }

    const bool requestRaise = params["alwaysOnTop"].get<bool>();
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    HRESULT hr = S_OK;
    bool running = false;
    bool casting = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running = RuntimeRunningLocked();
        casting = sessionState_ == L"casting";
        if (requestRaise) {
            if (!runtime_) {
                hr = HRESULT_FROM_WIN32(ERROR_NOT_READY);
            } else {
                hr = runtime_->RaiseWindowOnce();
            }
        }
    }
    if (requestRaise) {
        Log::Write(L"AirPlay window raise-once requested from control plane hr=0x%08X",
            static_cast<unsigned int>(hr));
    }
    return {
        {"accepted", SUCCEEDED(hr)},
        {"source", "airplay"},
        {"action", requestRaise ? "raise-once" : "none"},
        {"statusCode", SUCCEEDED(hr)
            ? AxentStatusCode(axent::control::ControlStatus::success())
            : AxentStatusCode(axent::control::ControlStatus::unavailable())},
        {"hresult", SUCCEEDED(hr) ? 0 : static_cast<unsigned int>(hr)},
        {"hasWindow", casting},
        {"visible", casting},
        {"mode", "fullscreen"},
        {"fullscreen", true},
        {"alwaysOnTop", false},
        {"backendRunning", running},
    };
#else
    return {
        {"accepted", false},
        {"source", "airplay"},
        {"statusCode", AxentStatusCode(axent::control::ControlStatus::not_supported())},
        {"notApplicable", true},
        {"hasWindow", false},
        {"visible", false},
        {"mode", "hidden"},
        {"fullscreen", false},
        {"alwaysOnTop", false},
    };
#endif
}

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
bool AirPlayReceiverHost::ShouldForwardUxPlayLog(int level, const char* message) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (options_.debug) {
        if (!options_.tracePackets) {
            const std::string_view text(message != nullptr ? message : "");
            if (text.find("raop_rtp audio:") != std::string_view::npos ||
                text.find("raop_rtp video:") != std::string_view::npos) {
                return false;
            }
        }
        return true;
    }

    if (level <= 4) {
        return true;
    }

    const std::string_view text(message != nullptr ? message : "");
    return text.find("DNSSD") != std::string_view::npos ||
        text.find("dnssd") != std::string_view::npos ||
        text.find("Initialized server socket") != std::string_view::npos ||
        text.find("connection request") != std::string_view::npos ||
        text.find("registered new client") != std::string_view::npos ||
        text.find("native Windows video window") != std::string_view::npos ||
        text.find("bound \"") != std::string_view::npos ||
        text.find("mirror audio starts muted") != std::string_view::npos ||
        text.find("session started") != std::string_view::npos ||
        text.find("session stopped") != std::string_view::npos ||
        text.find("session teardown") != std::string_view::npos;
}

void AirPlayReceiverHost::HandleUxPlayEvent(const std::wstring& eventName, const std::string& payloadJson)
{
    Log::Write(L"AirPlay embedded event queued: %s", eventName.c_str());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdownRequested_) {
            return;
        }
        if (eventName == L"cast.sessionTeardownComplete" && privacyStopAwaitingTeardown_) {
            privacyStopTeardownCompleted_ = true;
        }
        if (pendingUxPlayEvents_.size() >= 128) {
            pendingUxPlayEvents_.pop_front();
        }
        pendingUxPlayEvents_.push_back(PendingUxPlayEvent{eventName, payloadJson});
    }
    restartCv_.notify_all();
}

void AirPlayReceiverHost::ProcessUxPlayEvent(const PendingUxPlayEvent& event)
{
    const std::wstring& eventName = event.name;
    const std::string& payloadJson = event.payloadJson;
    Log::Write(L"AirPlay embedded event: %s", eventName.c_str());
    nlohmann::json payload = nlohmann::json::object();
    if (!payloadJson.empty()) {
        try {
            payload = nlohmann::json::parse(payloadJson);
        } catch (const std::exception&) {
            payload = nlohmann::json::object();
        }
    }

    if (eventName == L"airplay.registrationChanged") {
        const std::string state = nearcast::airplay::JsonValueOr(
            payload, "state", std::string("failed"));
        const std::string serviceName = nearcast::airplay::JsonValueOr(
            payload, "serviceName", std::string());
        const int port = nearcast::airplay::JsonValueOr(payload, "port", 0);
        const int errorCode = nearcast::airplay::JsonValueOr(payload, "errorCode", 0);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            registrationState_ = state;
            // The registered DNS-SD service name is backend diagnostics only.
            // Keep options_.name as the product-requested display name so a
            // UxPlay fallback or randomized registration name cannot replace
            // a value accepted earlier through cast.setAirPlayName.
            registeredServiceName_ = serviceName;
            registeredServicePort_ = port > 0 && port <= 65535
                ? static_cast<std::uint16_t>(port)
                : 0;
            registrationErrorCode_ = errorCode;
        }
        NotifyStatusChanged();
        return;
    }

    if (eventName == L"cast.pinCodeRequired") {
        const std::string pinCode = nearcast::airplay::JsonValueOr(
            payload, "pinCode", std::string());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            currentPinCode_ = Utf8ToWide(pinCode.c_str());
            pinVisible_ = !pinCode.empty();
            pinRequired_ = true;
            receiverPhase_ = L"authenticating";
            sessionState_ = L"waitingForPassword";
        }
        nlohmann::json data = {
            {"config", PinCodeConfig(true)},
            {"visibility", pinCode.empty() ? "hidden" : "both"},
            {"redactionRequired", true},
            {"source", {{"protocol", "airplay"}}},
        };
        if (!pinCode.empty()) {
            data["pinCode"] = pinCode;
        }
        const std::string reason = nearcast::airplay::JsonValueOr(
            payload, "reason", std::string());
        if (!reason.empty()) {
            data["reason"] = reason;
        }
        QueueControlEvent(eventName, std::move(data));
        NotifyStatusChanged();
        return;
    }

    if (eventName == L"cast.pinCodeChanged") {
        const std::string pinCode = nearcast::airplay::JsonValueOr(
            payload, "pinCode", std::string());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            currentPinCode_ = Utf8ToWide(pinCode.c_str());
            pinVisible_ = false;
            pinRequired_ = true;
        }
        nlohmann::json data = {
            {"changedFields", nlohmann::json::array({"pinCode"})},
            {"config", PinCodeConfig(true)},
            {"redactionRequired", true},
            {"source", {{"protocol", "airplay"}}},
        };
        if (!pinCode.empty()) {
            data["pinCode"] = pinCode;
        }
        const std::string source = nearcast::airplay::JsonValueOr(
            payload, "source", std::string());
        if (!source.empty()) {
            data["generatedBy"] = source;
            data["source"] = {
                {"protocol", "airplay"},
                {"generator", source},
            };
        }
        const std::string reason = nearcast::airplay::JsonValueOr(
            payload, "reason", std::string());
        if (!reason.empty()) {
            data["reason"] = reason;
        }
        QueueControlEvent(eventName, std::move(data));
        NotifyStatusChanged();
        return;
    }

    if (eventName == L"cast.audioChanged") {
        const bool enabled = nearcast::airplay::JsonValueOr(
            payload, "enabled", options_.enableAudio);
        const bool muted = nearcast::airplay::JsonValueOr(payload, "muted", !enabled);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            audioMuted_ = !enabled || muted;
        }
        NotifyStatusChanged();
        return;
    }

    if (!sourceCoordinator_) {
        return;
    }
    if (eventName == L"cast.sessionStarted") {
        bool activated = true;
        const std::string sessionId = nearcast::airplay::JsonValueOr(
            payload, "sessionId", std::string("current"));
        std::string sourceName;
        if (payload.contains("source") && payload["source"].is_object()) {
            sourceName = nearcast::airplay::JsonValueOr(
                payload["source"], "device", std::string());
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            receiverPhase_ = L"rendering";
            sessionState_ = L"casting";
            sessionId_ = Utf8ToWide(sessionId.c_str());
            sourceName_ = Utf8ToWide(sourceName.c_str());
            pinVisible_ = false;
        }
        if (!sourceCoordinator_->RequestActivate(CastSource::AirPlay, L"airplay session started")) {
            activated = false;
            Log::Write(L"AirPlay session rejected by privacy coordinator; stopping current session.");
            ForceStopForPrivacy(L"arbitration-failure");
        }
        if (activated) {
            nlohmann::json data = payload.is_object() ? payload : nlohmann::json::object();
            data["protocol"] = "airplay";
            data["receiverPhase"] = "rendering";
            data["sessionState"] = "casting";
            if (!data.contains("sessionId") || !data["sessionId"].is_string()) {
                data["sessionId"] = "current";
            }
            QueueControlEvent(eventName, std::move(data));
        }
        NotifyStatusChanged();
        return;
    }
    if (eventName == L"cast.sessionStopped") {
        const std::string reason = nearcast::airplay::JsonValueOr(
            payload, "reason", std::string());
        bool cleanupDisconnectedRenderer = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // A full-session TEARDOWN (an empty plist on iOS/macOS 27) can
            // close the transport without invoking UxPlay's video_reset.
            // Its connection_closed event still revokes the cast session,
            // so complete the native renderer teardown on this supervisor.
            // Typed TEARDOWN and local/privacy stops already own that work.
            // A handoff password prompt can replace the presentation state
            // without ending the mirror; its session ID remains until stop.
            cleanupDisconnectedRenderer = reason == "connection_closed" &&
                (sessionState_ == L"casting" || !sessionId_.empty());
            receiverPhase_ = RuntimeRunningLocked() ? L"ready" : L"stopped";
            sessionState_ = L"ended";
            sessionId_.clear();
            sourceName_.clear();
            pinVisible_ = false;
        }
        sourceCoordinator_->Release(CastSource::AirPlay, L"airplay session stopped");
        nlohmann::json data = payload.is_object() ? payload : nlohmann::json::object();
        data["protocol"] = "airplay";
        data["receiverPhase"] = RuntimeRunningLocked() ? "ready" : "stopped";
        data["sessionState"] = "ended";
        if (!data.contains("sessionId") || !data["sessionId"].is_string()) {
            data["sessionId"] = "current";
        }
        QueueControlEvent(eventName, std::move(data));
        NotifyStatusChanged();
        if (cleanupDisconnectedRenderer) {
            const HRESULT hr = StopCurrentSessionOnRunThread(
                L"sender-connection-closed", false);
            if (FAILED(hr)) {
                Log::Write(L"AirPlay disconnected renderer cleanup failed: 0x%08X.",
                    static_cast<unsigned int>(hr));
            }
        }
        return;
    }
    if (eventName == L"cast.sessionTeardownComplete") {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (sessionState_ == L"stopping") {
                receiverPhase_ = RuntimeRunningLocked() ? L"ready" : L"stopped";
                sessionState_ = L"ended";
            }
        }
        NotifyStatusChanged();
    }
}
#endif

int AirPlayReceiverHost::Run()
{
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    if (!initialized_) {
        Log::Write(L"AirPlayReceiverHost::Run called before runtime initialization.");
        return static_cast<int>(HRESULT_FROM_WIN32(ERROR_NOT_READY));
    }

    runThreadId_ = std::this_thread::get_id();
    Log::Write(L"AirPlayReceiverHost entering runtime supervisor loop.");

    nearcast::airplay::AirPlayStartupCallbacks startupCallbacks;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        startupCallbacks.ensureDependency = ensureDependency_;
        startupCallbacks.probeDependency = probeDependency_;
    }
    startupCallbacks.waitForProbe = [this](std::uint32_t delayMilliseconds) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool interrupted = restartCv_.wait_for(
            lock,
            std::chrono::milliseconds(delayMilliseconds),
            [this]() { return shutdownRequested_; });
        return !interrupted;
    };
    startupCallbacks.startupPending = [this]() { NotifyStatusChanged(); };
    startupCallbacks.startBackend = [this]() {
        HRESULT hr = S_OK;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shutdownRequested_) {
                return nearcast::airplay::AirPlayBackendStartAttempt{
                    false,
                    static_cast<std::uint32_t>(HRESULT_FROM_WIN32(ERROR_CANCELLED)),
                };
            }
            receiverPhase_ = L"starting";
            sessionState_ = L"idle";
            hr = StartRuntimeLocked();
        }
        NotifyStatusChanged();
        if (SUCCEEDED(hr)) {
            QueueBackendChangedEvent();
        }
        return nearcast::airplay::AirPlayBackendStartAttempt{
            SUCCEEDED(hr),
            static_cast<std::uint32_t>(hr),
        };
    };

    Log::Write(L"AirPlay runtime thread preparing Bonjour dependency in the background.");
    const nearcast::airplay::AirPlayStartupResult startupResult =
        nearcast::airplay::RunAirPlayStartupSupervisor(startupCallbacks);
    if (startupResult.outcome == nearcast::airplay::AirPlayStartupOutcome::Stopped) {
        Log::Write(L"AirPlay dependency monitoring stopped during shutdown.");
        return 0;
    }
    if (startupResult.outcome == nearcast::airplay::AirPlayStartupOutcome::BackendStartFailed) {
        Log::Write(L"AirPlay backend startup failed after Bonjour became ready: 0x%08X.",
                   startupResult.backendErrorCode);
        return static_cast<int>(startupResult.backendErrorCode);
    }
    if (startupResult.recoveredByReadOnlyProbe) {
        Log::Write(L"AirPlay Bonjour dependency recovered during read-only monitoring; UxPlay started without restarting NearHub Cast.");
    }

    int exitCode = 0;
    while (true) {
        std::wstring requestedName;
        std::wstring privacyStopReason;
        bool privacyStopRefreshDiscovery = false;
        bool hasPrivacyStopRequest = false;
        std::deque<PendingUxPlayEvent> events;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shutdownRequested_) {
                break;
            }
            if (restartRequested_) {
                requestedName = pendingAirPlayName_;
                restartRequested_ = false;
            }
            if (privacyStopRequested_) {
                privacyStopReason = privacyStopReason_;
                privacyStopRefreshDiscovery = privacyStopRefreshDiscovery_;
                privacyStopRequested_ = false;
                privacyStopRefreshDiscovery_ = false;
                hasPrivacyStopRequest = true;
            }
            events.swap(pendingUxPlayEvents_);
        }

        for (const PendingUxPlayEvent& event : events) {
            try {
                ProcessUxPlayEvent(event);
            } catch (const std::exception& ex) {
                Log::Write(L"AirPlay embedded event '%s' rejected: %S",
                    event.name.c_str(), ex.what());
            } catch (...) {
                Log::Write(L"AirPlay embedded event '%s' rejected by an unknown exception.",
                    event.name.c_str());
            }
        }

        if (hasPrivacyStopRequest) {
            const HRESULT hr = StopCurrentSessionOnRunThread(
                privacyStopReason, privacyStopRefreshDiscovery);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                privacyStopResult_ = hr;
                privacyStopCompleted_ = true;
            }
            restartCv_.notify_all();
            NotifyStatusChanged();
            continue;
        }

        if (!requestedName.empty()) {
            HRESULT hr = S_OK;
            std::wstring previousName;
            std::unique_ptr<UxPlayRuntime> runtimeToStop;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                previousName = options_.name;
                receiverPhase_ = L"stopping";
                sessionState_ = L"stopping";
                runtimeToStop = TakeRuntimeForStopLocked();
            }
            DestroyRuntimeOutsideLock(std::move(runtimeToStop));
            {
                std::lock_guard<std::mutex> lock(mutex_);
                options_.name = requestedName;
                receiverPhase_ = L"starting";
                sessionState_ = L"idle";
                hr = StartRuntimeLocked();
                Log::Write(L"AirPlay display name republish previous='%s' next='%s' hr=0x%08X.",
                    previousName.c_str(),
                    options_.name.c_str(),
                    static_cast<unsigned int>(hr));
            }
            NotifyStatusChanged();

            if (SUCCEEDED(hr)) {
                std::unique_lock<std::mutex> lock(mutex_);
                restartCv_.wait_for(lock, std::chrono::seconds(5), [this]() {
                    return shutdownRequested_;
                });
                if (!shutdownRequested_ && !RuntimeRunningLocked()) {
                    hr = HRESULT_FROM_WIN32(ERROR_NOT_READY);
                    MarkRuntimeStoppedLocked();
                }
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                restartResult_ = hr;
                restartInProgress_ = false;
                restartCompleted_ = true;
            }
            restartCv_.notify_all();
            NotifyStatusChanged();
            continue;
        }

        std::unique_ptr<UxPlayRuntime> exitedRuntime;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (runtime_ && !runtime_->Running()) {
                exitedRuntime = std::move(runtime_);
                MarkRuntimeStoppedLocked();
            }
        }
        if (exitedRuntime) {
            exitCode = exitedRuntime->Join();
            Log::Write(L"UxPlay runtime exited with code %d.", exitCode);
            if (sourceCoordinator_) {
                sourceCoordinator_->Release(CastSource::AirPlay, L"airplay runtime stopped");
            }
            NotifyStatusChanged();
            continue;
        }

        std::unique_lock<std::mutex> lock(mutex_);
        restartCv_.wait_for(lock, std::chrono::milliseconds(50), [this]() {
            return shutdownRequested_ || restartRequested_ || !pendingUxPlayEvents_.empty() ||
                   privacyStopRequested_ || (runtime_ && !runtime_->Running());
        });
    }
    NotifyStatusChanged();
    return exitCode;
#else
    Log::Write(L"AirPlayReceiverHost::Run called before UxPlay runtime integration is available.");
    return static_cast<int>(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED));
#endif
}

void AirPlayReceiverHost::Shutdown()
{
    if (!initialized_) {
        return;
    }

    Log::Checkpoint(L"AirPlayReceiverHost::Shutdown");
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    std::unique_ptr<UxPlayRuntime> runtimeToStop;
#endif
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutdownRequested_ = true;
        backendStartupPending_ = false;
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
        runtimeToStop = TakeRuntimeForStopLocked();
#endif
    }
    restartCv_.notify_all();
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    DestroyRuntimeOutsideLock(std::move(runtimeToStop));
#endif
    Log::Write(L"AirPlayReceiverHost shutdown complete.");
    initialized_ = false;
}
