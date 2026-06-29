#include "CastSourceCoordinator.h"

#include "Log.h"

#include <windows.h>

#include <string>
#include <utility>

namespace {

const wchar_t* SourceName(CastSource source)
{
    switch (source) {
    case CastSource::None:
        return L"none";
    case CastSource::Hid:
        return L"hid";
    case CastSource::AirPlay:
        return L"airplay";
    }
    return L"unknown";
}

} // namespace

void CastSourceCoordinator::SetPrivacyMode(CastPrivacyMode mode)
{
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        privacyMode_ = mode;
        if (mode == CastPrivacyMode::Debug) {
            activeSource_ = CastSource::None;
        }
        callback = statusChanged_;
    }
    Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source coordinator privacy mode=%s",
        mode == CastPrivacyMode::Debug ? L"debug" : L"product");
    if (callback) {
        callback();
    }
}

void CastSourceCoordinator::SetStatusChangedCallback(StatusChangedCallback callback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    statusChanged_ = std::move(callback);
}

void CastSourceCoordinator::RegisterSource(CastSource source, StopCallback stopCallback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    switch (source) {
    case CastSource::Hid:
        hidStop_ = std::move(stopCallback);
        break;
    case CastSource::AirPlay:
        airPlayStop_ = std::move(stopCallback);
        break;
    case CastSource::None:
        break;
    }
}

bool CastSourceCoordinator::RequestActivate(CastSource source, std::wstring_view reason)
{
    if (source == CastSource::None) {
        return true;
    }
    const std::wstring reasonText(reason);

    StopCallback oldStop;
    StopCallback newStop;
    StatusChangedCallback callback;
    CastSource oldSource = CastSource::None;
    bool activatedWithoutPreempt = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (privacyMode_ == CastPrivacyMode::Debug) {
            Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source activation accepted in debug mode. source=%s reason=%s",
                SourceName(source),
                reasonText.c_str());
            return true;
        }
        if (activeSource_ == CastSource::None || activeSource_ == source) {
            activeSource_ = source;
            callback = statusChanged_;
            activatedWithoutPreempt = true;
            Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source active=%s reason=%s",
                SourceName(source),
                reasonText.c_str());
        } else {
            oldSource = activeSource_;
            oldStop = StopCallbackForLocked(oldSource);
            newStop = StopCallbackForLocked(source);
        }
    }

    if (activatedWithoutPreempt) {
        if (callback) {
            callback();
        }
        return true;
    }

    Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source preempt request new=%s old=%s reason=%s",
        SourceName(source),
        SourceName(oldSource),
        reasonText.c_str());

    HRESULT stopHr = HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    if (oldStop) {
        Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source stopping old=%s for new=%s.",
            SourceName(oldSource),
            SourceName(source));
        stopHr = oldStop(reason);
        Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source stop old=%s completed hr=0x%08X.",
            SourceName(oldSource),
            static_cast<unsigned int>(stopHr));
    }
    if (FAILED(stopHr)) {
        Log::Write(Log::LogLevel::Warn, Log::LogCategory::App, L"Cast source arbitration failed stopping old source=%s hr=0x%08X. Stopping new source as privacy fallback.",
            SourceName(oldSource),
            static_cast<unsigned int>(stopHr));
        if (newStop) {
            const HRESULT newHr = newStop(L"arbitration-failure");
            if (FAILED(newHr)) {
                Log::Write(Log::LogLevel::Error, Log::LogCategory::App, L"Cast source arbitration fallback failed stopping new source=%s hr=0x%08X.",
                    SourceName(source),
                    static_cast<unsigned int>(newHr));
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            activeSource_ = CastSource::None;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        activeSource_ = source;
        callback = statusChanged_;
    }
    Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source active=%s after preempting %s.",
        SourceName(source),
        SourceName(oldSource));
    if (callback) {
        callback();
    }
    return true;
}

void CastSourceCoordinator::Release(CastSource source, std::wstring_view reason)
{
    const std::wstring reasonText(reason);
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (privacyMode_ == CastPrivacyMode::Debug) {
            return;
        }
        if (activeSource_ == source) {
            activeSource_ = CastSource::None;
            callback = statusChanged_;
            Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Cast source released source=%s reason=%s",
                SourceName(source),
                reasonText.c_str());
        }
    }
    if (callback) {
        callback();
    }
}

CastSource CastSourceCoordinator::ActiveSource() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return activeSource_;
}

CastSourceCoordinator::StopCallback CastSourceCoordinator::StopCallbackForLocked(CastSource source) const
{
    switch (source) {
    case CastSource::Hid:
        return hidStop_;
    case CastSource::AirPlay:
        return airPlayStop_;
    case CastSource::None:
        break;
    }
    return {};
}
