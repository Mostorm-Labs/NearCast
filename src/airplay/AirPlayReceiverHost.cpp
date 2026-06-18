#include "airplay/AirPlayReceiverHost.h"

#include "Log.h"

namespace {

const wchar_t* EnabledText(bool enabled)
{
    return enabled ? L"enabled" : L"disabled";
}

const wchar_t* SetText(const std::wstring& value)
{
    return value.empty() ? L"not-set" : L"set";
}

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
    Log::Write(L"AirPlay options: name='%s' pin=%s password=%s audio=%s videoSink='%s' wsPort=%u",
        options_.name.c_str(),
        SetText(options_.pin),
        SetText(options_.password),
        EnabledText(options_.enableAudio),
        options_.videoSink.c_str(),
        options_.websocketPort);

    Log::Write(L"AirPlay source mode is scaffolded. Pending work: migrate UxPlay RAOP/FairPlay/DNSSD/GStreamer runtime into this in-process host.");
    Log::Write(L"Required AirPlay dependencies: GPLv3 UxPlay source, GStreamer MSVC x86_64 SDK, OpenSSL, libplist, Bonjour SDK.");
    Log::Write(L"UxPlay source has been staged under third_party/uxplay, but it is not linked into nearcast yet.");

    initialized_ = true;
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}

int AirPlayReceiverHost::Run()
{
    Log::Write(L"AirPlayReceiverHost::Run called before UxPlay runtime integration is available.");
    return static_cast<int>(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED));
}

void AirPlayReceiverHost::Shutdown()
{
    if (!initialized_) {
        return;
    }

    Log::Checkpoint(L"AirPlayReceiverHost::Shutdown");
    Log::Write(L"AirPlayReceiverHost shutdown complete.");
    initialized_ = false;
}
