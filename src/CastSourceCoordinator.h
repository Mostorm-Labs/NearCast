#pragma once

#include <functional>
#include <mutex>
#include <string_view>
#include <winerror.h>

enum class CastSource {
    None,
    Hid,
    AirPlay,
};

enum class CastPrivacyMode {
    Product,
    Debug,
};

class CastSourceCoordinator final {
public:
    using StopCallback = std::function<HRESULT(std::wstring_view reason)>;

    void SetPrivacyMode(CastPrivacyMode mode);
    void RegisterSource(CastSource source, StopCallback stopCallback);
    bool RequestActivate(CastSource source, std::wstring_view reason);
    void Release(CastSource source, std::wstring_view reason);
    CastSource ActiveSource() const;

private:
    StopCallback StopCallbackForLocked(CastSource source) const;

    mutable std::mutex mutex_;
    CastPrivacyMode privacyMode_ = CastPrivacyMode::Product;
    CastSource activeSource_ = CastSource::None;
    StopCallback hidStop_;
    StopCallback airPlayStop_;
};
