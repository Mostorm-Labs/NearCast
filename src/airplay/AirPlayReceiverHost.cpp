#include "airplay/AirPlayReceiverHost.h"

#include "CastSourceCoordinator.h"
#include "Log.h"

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
#include "airplay/uxplay_runtime.h"
#endif

#include <cstdint>
#include <string>

namespace {

const wchar_t* EnabledText(bool enabled)
{
    return enabled ? L"enabled" : L"disabled";
}

const wchar_t* SetText(const std::wstring& value)
{
    return value.empty() ? L"not-set" : L"set";
}

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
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

void UxPlayLogCallback(void*, int level, const char* message)
{
    const std::wstring wideMessage = Utf8ToWide(message);
    Log::Write(L"UxPlay[%d]: %s", level, wideMessage.c_str());
}

void UxPlayEventCallback(void* userdata, const char* eventName, const char*)
{
    auto* host = static_cast<AirPlayReceiverHost*>(userdata);
    if (host == nullptr || eventName == nullptr) {
        return;
    }
    host->HandleUxPlayEvent(Utf8ToWide(eventName));
}
#endif

} // namespace

AirPlayReceiverHost::AirPlayReceiverHost() = default;

AirPlayReceiverHost::~AirPlayReceiverHost()
{
    Shutdown();
}

HRESULT AirPlayReceiverHost::Initialize(const AirPlayAppOptions& options)
{
    if (initialized_) {
        Log::Write(L"AirPlayReceiverHost::Initialize skipped because host is already initialized.");
        return S_OK;
    }

    options_ = options;
    Log::Checkpoint(L"AirPlayReceiverHost::Initialize");
    Log::Write(L"AirPlay options: name='%s' pin=%s password=%s audio=%s videoSink='%s' wsPort=%u debug=%s",
        options_.name.c_str(),
        SetText(options_.pin),
        SetText(options_.password),
        EnabledText(options_.enableAudio),
        options_.videoSink.c_str(),
        options_.websocketPort,
        options_.debug ? L"true" : L"false");

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    if (!options_.pin.empty() && !IsFourDigitCode(options_.pin)) {
        Log::Write(L"Invalid --airplay-pin value. The compatibility PIN must be exactly 4 decimal digits and is mapped to UxPlay -pw.");
        return E_INVALIDARG;
    }
    if (!options_.pin.empty() && !options_.password.empty()) {
        Log::Write(L"Invalid AirPlay options. --airplay-pin and --airplay-password cannot be used together.");
        return E_INVALIDARG;
    }
    if (!options_.password.empty() && !IsFourDigitCode(options_.password)) {
        Log::Write(L"Invalid --airplay-password value. UxPlay password auth must use exactly 4 decimal digits.");
        return E_INVALIDARG;
    }

    const std::wstring effectivePassword =
        !options_.password.empty() ? options_.password : options_.pin;

    UxPlayRuntimeOptions runtimeOptions;
    runtimeOptions.name = WideToUtf8(options_.name);
    runtimeOptions.password = WideToUtf8(effectivePassword);
    runtimeOptions.videoSink = WideToUtf8(options_.videoSink);
    runtimeOptions.websocketPort = static_cast<std::uint16_t>(options_.websocketPort);
    runtimeOptions.enableAudio = options_.enableAudio;
    runtimeOptions.debug = options_.debug;
    runtimeOptions.logCallback = UxPlayLogCallback;
    runtimeOptions.eventCallback = UxPlayEventCallback;
    runtimeOptions.eventUserdata = this;

    Log::Write(
        L"AirPlay 2B runtime mode: UxPlay native window=enabled, videoSink='%s', "
        L"auth=%s, noHostNameSuffix=enabled, fullscreen=enabled, "
        L"nohold=enabled, sharedTexture=disabled, NearCast hosted HWND=disabled.",
        options_.videoSink.c_str(),
        effectivePassword.empty() ? L"UxPlay password toast(random 4-digit)" : L"UxPlay password(fixed 4-digit)");

    runtime_ = std::make_unique<UxPlayRuntime>();
    const HRESULT startHr = runtime_->Start(runtimeOptions);
    if (FAILED(startHr)) {
        Log::Write(L"UxPlayRuntime::Start failed: 0x%08X.", static_cast<unsigned int>(startHr));
        runtime_.reset();
        return startHr;
    }

    Log::Write(L"UxPlayRuntime started in-process.");
    initialized_ = true;
    return S_OK;
#else
    Log::Write(L"AirPlay source mode is scaffolded. Pending work: configure with NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON and migrate UxPlay RAOP/FairPlay/DNSSD/GStreamer runtime into this in-process host.");
    Log::Write(L"Required AirPlay dependencies: GPLv3 UxPlay source, GStreamer MSVC x86_64 SDK, OpenSSL, libplist, Bonjour SDK.");
    Log::Write(L"UxPlay source has been staged under third_party/uxplay, but this build did not link it into nearcast.");

    initialized_ = true;
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
}

void AirPlayReceiverHost::SetSourceCoordinator(CastSourceCoordinator* coordinator)
{
    sourceCoordinator_ = coordinator;
}

HRESULT AirPlayReceiverHost::ForceStopForPrivacy(std::wstring_view reason)
{
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    const std::wstring reasonText(reason);
    Log::Write(L"AirPlay ForceStopForPrivacy reason=%s", reasonText.c_str());
    if (!runtime_) {
        return S_OK;
    }
    return runtime_->StopCurrentSession();
#else
    UNREFERENCED_PARAMETER(reason);
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
}

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
void AirPlayReceiverHost::HandleUxPlayEvent(const std::wstring& eventName)
{
    Log::Write(L"AirPlay embedded event: %s", eventName.c_str());
    if (!sourceCoordinator_) {
        return;
    }
    if (eventName == L"cast.sessionStarted") {
        if (!sourceCoordinator_->RequestActivate(CastSource::AirPlay, L"airplay session started")) {
            Log::Write(L"AirPlay session rejected by privacy coordinator; stopping current session.");
            ForceStopForPrivacy(L"arbitration-failure");
        }
        return;
    }
    if (eventName == L"cast.sessionStopped") {
        sourceCoordinator_->Release(CastSource::AirPlay, L"airplay session stopped");
    }
}
#endif

int AirPlayReceiverHost::Run()
{
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    if (!initialized_ || !runtime_) {
        Log::Write(L"AirPlayReceiverHost::Run called before runtime initialization.");
        return static_cast<int>(HRESULT_FROM_WIN32(ERROR_NOT_READY));
    }

    Log::Write(L"AirPlayReceiverHost waiting for UxPlay runtime to exit.");
    const int exitCode = runtime_->Join();
    Log::Write(L"UxPlay runtime exited with code %d.", exitCode);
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
    if (runtime_) {
        Log::Write(L"Stopping UxPlay runtime.");
        runtime_->Destroy();
        Log::Write(L"UxPlay runtime stopped with code %d.", runtime_->ExitCode());
        runtime_.reset();
    }
#endif
    Log::Write(L"AirPlayReceiverHost shutdown complete.");
    initialized_ = false;
}
