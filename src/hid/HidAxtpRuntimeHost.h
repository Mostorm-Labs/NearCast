#pragma once

#include "App.h"

#include <windows.h>

#include <string_view>

class CastSourceCoordinator;

class HidAxtpRuntimeHost {
public:
    HidAxtpRuntimeHost();
    ~HidAxtpRuntimeHost();

    HRESULT Initialize(const HidAppOptions& options);
    void SetSourceCoordinator(CastSourceCoordinator* coordinator);
    HRESULT ForceStopForPrivacy(std::wstring_view reason);
    int Run();
    void Shutdown();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};
