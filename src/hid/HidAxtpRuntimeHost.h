#pragma once

#include "App.h"

#include <windows.h>

class HidAxtpRuntimeHost {
public:
    HidAxtpRuntimeHost();
    ~HidAxtpRuntimeHost();

    HRESULT Initialize(const HidAppOptions& options);
    int Run();
    void Shutdown();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};
