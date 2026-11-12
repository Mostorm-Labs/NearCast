#include "airplay/uxplay_runtime.h"
#include "airplay/UxPlayAuthArguments.h"
#include "WindowIconTheme.h"

#include "native_window.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>
#include <winerror.h>

extern "C" {
int uxplay_embedded_main(int argc, char* argv[]);
void uxplay_embedded_request_stop(void);
void uxplay_embedded_set_log_callback(
    UxPlayRuntimeOptions::LogCallback callback,
    void* userdata);
void uxplay_embedded_set_event_callback(
    UxPlayRuntimeOptions::EventCallback callback,
    void* userdata);
void uxplay_embedded_stop_current_session(void);
void uxplay_embedded_stop_current_session_with_discovery_refresh(void);
void uxplay_embedded_raise_window_once(void);
}

namespace {

constexpr wchar_t kReceiverWindowTitle[] = L"NearHub Cast Reciever";
constexpr auto kWindowPresentationPollInterval = std::chrono::milliseconds(250);

bool IsFourDigitCode(const std::string& value)
{
    if (value.size() != 4) {
        return false;
    }
    for (const char ch : value) {
        if (ch < '0' || ch > '9') {
            return false;
        }
    }
    return true;
}

HWND GetUxPlayMainWindow()
{
    const uintptr_t videoHandle = native_window_get_video_handle();
    if (videoHandle != 0) {
        HWND videoWindow = reinterpret_cast<HWND>(videoHandle);
        if (IsWindow(videoWindow)) {
            HWND mainWindow = GetParent(videoWindow);
            if (IsWindow(mainWindow)) {
                return mainWindow;
            }
        }
    }

    // The native renderer may publish its child handle shortly after its
    // top-level window is created.  Resolve that short startup race by class
    // name, but accept only a window owned by this NearHub Cast process.
    HWND mainWindow = FindWindowW(L"UxPlayNativeWindow", nullptr);
    DWORD processId = 0;
    if (mainWindow != nullptr) {
        GetWindowThreadProcessId(mainWindow, &processId);
    }
    return processId == GetCurrentProcessId() ? mainWindow : nullptr;
}

} // namespace

class UxPlayRuntime::Impl {
public:
    HRESULT Start(const UxPlayRuntimeOptions& options)
    {
        if (running_.load()) {
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        }
        const std::string credential = options.authMode == AirPlayAuthMode::Pin
            ? options.pin
            : options.password;
        const bool validAuthOptions = [&]() {
            switch (options.authMode) {
            case AirPlayAuthMode::None:
            case AirPlayAuthMode::RandomPassword:
                return options.pin.empty() && options.password.empty();
            case AirPlayAuthMode::Pin:
                return options.password.empty() &&
                    (options.pin.empty() || IsFourDigitCode(options.pin));
            case AirPlayAuthMode::FixedPassword:
                return options.pin.empty() && IsFourDigitCode(options.password);
            }
            return false;
        }();
        if (!validAuthOptions) {
            exitCode_.store(EXIT_FAILURE);
            return E_INVALIDARG;
        }

        argvStorage_.clear();
        argvStorage_.push_back("nearcast-uxplay");
        AddArg("-n", options.name.empty() ? "nearcast" : options.name);
        argvStorage_.push_back("-nh");
        argvStorage_.push_back("-fs");
        argvStorage_.push_back("-nohold");
        if (options.closeFrozenVideoOnNetworkReset) {
            // Upstream UxPlay's -nofreeze policy destroys the stale renderer
            // after its feedback watchdog declares the sender offline.  The
            // replacement native window is created hidden and is shown only
            // after a new AirPlay frame arrives.
            argvStorage_.push_back("-nofreeze");
        }
        for (const std::string& authArg : BuildUxPlayAuthArguments(options.authMode, credential)) {
            argvStorage_.push_back(authArg);
        }
        if (!options.videoSink.empty()) {
            AddArg("-vs", options.videoSink);
        }
        if (!options.enableAudio) {
            argvStorage_.push_back("-a");
        } else if (options.startMuted) {
            argvStorage_.push_back("-amute");
        }
        if (options.websocketPort != 0) {
            argvStorage_.push_back("-ws-enable");
            AddArg("-ws-port", std::to_string(options.websocketPort));
        }
        if (options.debug) {
            argvStorage_.push_back("-d");
            if (!options.tracePackets) {
                argvStorage_.push_back("1");
            }
        }

        argv_.clear();
        argv_.reserve(argvStorage_.size() + 1);
        for (std::string& arg : argvStorage_) {
            argv_.push_back(&arg[0]);
        }
        argv_.push_back(nullptr);

        uxplay_embedded_set_log_callback(options.logCallback, options.logUserdata);
        uxplay_embedded_set_event_callback(options.eventCallback, options.eventUserdata);
        running_.store(true);
        exitCode_.store(EXIT_FAILURE);
        worker_ = std::thread([this]() {
            const int code = uxplay_embedded_main(
                static_cast<int>(argvStorage_.size()),
                argv_.data());
            exitCode_.store(code);
            running_.store(false);
        });
        presentationMonitor_ = std::thread([this]() { MonitorWindowPresentation(); });
        return S_OK;
    }

    int Join()
    {
        if (worker_.joinable()) {
            worker_.join();
        }
        if (presentationMonitor_.joinable()) {
            presentationMonitor_.join();
        }
        return exitCode_.load();
    }

    void Destroy()
    {
        uxplay_embedded_set_event_callback(nullptr, nullptr);
        if (running_.load()) {
            uxplay_embedded_request_stop();
        }
        Join();
        uxplay_embedded_set_log_callback(nullptr, nullptr);
    }

    HRESULT StopCurrentSession(bool refreshDiscovery)
    {
        if (!running_.load()) {
            return HRESULT_FROM_WIN32(ERROR_NOT_READY);
        }
        if (refreshDiscovery) {
            uxplay_embedded_stop_current_session_with_discovery_refresh();
        } else {
            uxplay_embedded_stop_current_session();
        }
        return S_OK;
    }

    HRESULT RaiseWindowOnce()
    {
        if (!running_.load()) {
            return HRESULT_FROM_WIN32(ERROR_NOT_READY);
        }
        uxplay_embedded_raise_window_once();
        return S_OK;
    }

    bool Running() const
    {
        return running_.load();
    }

    int ExitCode() const
    {
        return exitCode_.load();
    }

private:
    void MonitorWindowPresentation()
    {
        HWND lastWindow = nullptr;
        bool lastLightTheme = nearcast::ui::IsSystemUsingLightTheme();
        while (running_.load()) {
            HWND window = GetUxPlayMainWindow();
            const bool lightTheme = nearcast::ui::IsSystemUsingLightTheme();
            if (window != nullptr) {
                if (window != lastWindow || lightTheme != lastLightTheme) {
                    nearcast::ui::ApplyCurrentThemeIcon(window);
                }
                wchar_t currentTitle[64] = {};
                GetWindowTextW(window, currentTitle, ARRAYSIZE(currentTitle));
                if (std::wcscmp(currentTitle, kReceiverWindowTitle) != 0) {
                    SetWindowTextW(window, kReceiverWindowTitle);
                }
            }

            lastWindow = window;
            lastLightTheme = lightTheme;
            std::this_thread::sleep_for(kWindowPresentationPollInterval);
        }
    }

    void AddArg(const char* name, const std::string& value)
    {
        argvStorage_.push_back(name);
        argvStorage_.push_back(value);
    }

    std::vector<std::string> argvStorage_;
    std::vector<char*> argv_;
    std::thread worker_;
    std::thread presentationMonitor_;
    std::atomic_bool running_{false};
    std::atomic_int exitCode_{EXIT_SUCCESS};
};

UxPlayRuntime::UxPlayRuntime()
    : impl_(new Impl())
{
}

UxPlayRuntime::~UxPlayRuntime()
{
    Destroy();
    delete impl_;
}

HRESULT UxPlayRuntime::Start(const UxPlayRuntimeOptions& options)
{
    return impl_->Start(options);
}

int UxPlayRuntime::Join()
{
    return impl_->Join();
}

void UxPlayRuntime::Destroy()
{
    impl_->Destroy();
}

HRESULT UxPlayRuntime::StopCurrentSession(bool refreshDiscovery)
{
    return impl_->StopCurrentSession(refreshDiscovery);
}

HRESULT UxPlayRuntime::RaiseWindowOnce()
{
    return impl_->RaiseWindowOnce();
}

bool UxPlayRuntime::Running() const
{
    return impl_->Running();
}

int UxPlayRuntime::ExitCode() const
{
    return impl_->ExitCode();
}
