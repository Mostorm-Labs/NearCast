void drawReceiverIdleScreen(HDC dc, const RECT& client, std::string_view statusText) {
    ScopedGdiObject background(CreateSolidBrush(RGB(8, 10, 12)));
    FillRect(dc, &client, static_cast<HBRUSH>(background.object));

    const int width = std::max<int>(1, static_cast<int>(client.right - client.left));
    const int height = std::max<int>(1, static_cast<int>(client.bottom - client.top));
    const COLORREF colors[] = {
        RGB(245, 72, 80),
        RGB(247, 184, 54),
        RGB(74, 191, 112),
        RGB(64, 166, 220),
        RGB(98, 113, 218),
    };
    const int bandHeight = std::max(8, height / 42);
    for (int i = 0; i < static_cast<int>(std::size(colors)); ++i) {
        RECT band{client.left + i * width / static_cast<int>(std::size(colors)),
                  client.top,
                  client.left + (i + 1) * width / static_cast<int>(std::size(colors)),
                  client.top + bandHeight};
        ScopedGdiObject brush(CreateSolidBrush(colors[i]));
        FillRect(dc, &band, static_cast<HBRUSH>(brush.object));
    }

    const int cardWidth = std::min(width - 48, 560);
    const int cardHeight = std::min(height - 48, 230);
    const int cardLeft = client.left + (width - cardWidth) / 2;
    const int cardTop = client.top + (height - cardHeight) / 2;
    RECT card{cardLeft, cardTop, cardLeft + cardWidth, cardTop + cardHeight};
    ScopedGdiObject cardBrush(CreateSolidBrush(RGB(17, 20, 24)));
    ScopedGdiObject cardPen(CreatePen(PS_SOLID, 1, RGB(72, 78, 86)));
    const auto oldBrush = SelectObject(dc, cardBrush.object);
    const auto oldPen = SelectObject(dc, cardPen.object);
    RoundRect(dc, card.left, card.top, card.right, card.bottom, 18, 18);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);

    const int iconCx = card.left + 70;
    const int iconCy = card.top + 74;
    RECT screen{iconCx - 34, iconCy - 24, iconCx + 34, iconCy + 20};
    ScopedGdiObject iconPen(CreatePen(PS_SOLID, 3, RGB(230, 235, 240)));
    ScopedGdiObject iconBrush(CreateSolidBrush(RGB(28, 32, 38)));
    const auto oldIconPen = SelectObject(dc, iconPen.object);
    const auto oldIconBrush = SelectObject(dc, iconBrush.object);
    RoundRect(dc, screen.left, screen.top, screen.right, screen.bottom, 8, 8);
    MoveToEx(dc, iconCx - 14, screen.bottom + 12, nullptr);
    LineTo(dc, iconCx + 14, screen.bottom + 12);
    MoveToEx(dc, iconCx, screen.bottom, nullptr);
    LineTo(dc, iconCx, screen.bottom + 12);
    SelectObject(dc, oldIconBrush);
    SelectObject(dc, oldIconPen);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(244, 247, 250));
    RECT titleRect{card.left + 126, card.top + 42, card.right - 34, card.top + 84};
    const auto title = widen("NearCast Receiver");
    DrawTextW(dc, title.c_str(), -1, &titleRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SetTextColor(dc, RGB(174, 184, 195));
    RECT bodyRect{card.left + 126, card.top + 88, card.right - 34, card.bottom - 32};
    std::string body(statusText);
    if (body.empty()) {
        body = "Casting is stopped. AXTP session stays connected.";
    }
    body += "\nWaiting for the next device source event.";
    const auto wideBody = widen(body);
    DrawTextW(dc, wideBody.c_str(), -1, &bodyRect, DT_LEFT | DT_TOP | DT_WORDBREAK);

    RECT footer{client.left + 24, client.bottom - 38, client.right - 24, client.bottom - 12};
    SetTextColor(dc, RGB(100, 112, 126));
    const auto footerText = widen("Receiver idle screen");
    DrawTextW(dc, footerText.c_str(), -1, &footer, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

struct D3DVideoPresentTiming {
    bool slow = false;
    bool busy = false;
    bool busyRecovered = false;
    std::uint64_t totalMs = 0;
    std::uint64_t bltMs = 0;
    std::uint64_t presentMs = 0;
    std::uint64_t attempts = 0;
    std::uint64_t slowPresents = 0;
    std::uint64_t busySkips = 0;
    std::uint64_t busyRecoveredPresents = 0;
};

struct H264DecoderOutputTiming {
    std::uint64_t processOutputMs = 0;
    std::uint64_t outputPoll = 0;
    std::uint64_t outputSample = 0;
};

struct H264DecoderDrainStats {
    std::uint64_t processOutputCalls = 0;
    std::uint64_t maxProcessOutputMs = 0;
    std::uint64_t outputSamples = 0;
};

struct H264DecoderSlowEvent {
    std::uint64_t cursor = 0;
    std::uint64_t accessUnitBytes = 0;
    std::uint64_t drainMs = 0;
    std::uint64_t maxProcessOutputMs = 0;
    std::uint64_t processOutputCalls = 0;
    std::uint64_t outputSamples = 0;
    std::uint64_t slowDrains = 0;
};

struct D3DVideoPresenterDebugStats {
    std::uint64_t presentAttempts = 0;
    std::uint64_t presentBusySkips = 0;
    std::uint64_t slowPresents = 0;
    std::uint64_t presentBusyRecovered = 0;
};

struct H264DecoderDebugStats {
    std::uint64_t inputCount = 0;
    std::uint64_t outputPollCount = 0;
    std::uint64_t outputSampleCount = 0;
    std::uint64_t needMoreInputCount = 0;
    std::uint64_t streamChangeCount = 0;
    std::uint64_t notAcceptingCount = 0;
    std::uint64_t slowProcessInputs = 0;
    std::uint64_t slowProcessOutputs = 0;
    std::uint64_t slowOutputDrains = 0;
};

class D3DVideoPresenter {
public:
    explicit D3DVideoPresenter(LogFn log) : _log(std::move(log)) {}

    void setMediaDiagnostics(bool enabled) {
        _mediaDiagnostics = enabled;
    }

    bool initialize(HWND hwnd) {
        std::lock_guard<std::mutex> lock(_mutex);
        resetLocked();
        _hwnd = hwnd;

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
#if defined(_DEBUG)
        flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
        static constexpr D3D_FEATURE_LEVEL kFeatureLevels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };
        D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;
        HRESULT hr = D3D11CreateDevice(nullptr,
                                       D3D_DRIVER_TYPE_HARDWARE,
                                       nullptr,
                                       flags,
                                       kFeatureLevels,
                                       static_cast<UINT>(std::size(kFeatureLevels)),
                                       D3D11_SDK_VERSION,
                                       &_device,
                                       &featureLevel,
                                       &_context);
        if (FAILED(hr)) {
            logLine(_log, "D3D11 hardware device failed; trying WARP: " + hresultToString(hr));
            hr = D3D11CreateDevice(nullptr,
                                   D3D_DRIVER_TYPE_WARP,
                                   nullptr,
                                   flags,
                                   kFeatureLevels,
                                   static_cast<UINT>(std::size(kFeatureLevels)),
                                   D3D11_SDK_VERSION,
                                   &_device,
                                   &featureLevel,
                                   &_context);
        }
        if (failed(hr, _log, "D3D11CreateDevice")) {
            return false;
        }
        ComPtr<ID3D10Multithread> multithread;
        hr = _device.As(&multithread);
        if (SUCCEEDED(hr) && multithread != nullptr) {
            multithread->SetMultithreadProtected(TRUE);
            logLine(_log, "renderer init: D3D11 multithread protection enabled");
        } else {
            logLine(_log,
                    "renderer init: D3D11 multithread protection unavailable: " +
                        hresultToString(hr));
        }

        UINT resetToken = 0;
        hr = MFCreateDXGIDeviceManager(&resetToken, &_deviceManager);
        if (failed(hr, _log, "MFCreateDXGIDeviceManager")) {
            return false;
        }
        _resetToken = resetToken;
        hr = _deviceManager->ResetDevice(_device.Get(), _resetToken);
        if (failed(hr, _log, "IMFDXGIDeviceManager::ResetDevice")) {
            return false;
        }

        ComPtr<IDXGIDevice> dxgiDevice;
        hr = _device.As(&dxgiDevice);
        if (failed(hr, _log, "ID3D11Device as IDXGIDevice")) {
            return false;
        }
        ComPtr<IDXGIDevice1> latencyDevice;
        if (SUCCEEDED(dxgiDevice.As(&latencyDevice)) && latencyDevice != nullptr) {
            const HRESULT latencyHr = latencyDevice->SetMaximumFrameLatency(1);
            if (SUCCEEDED(latencyHr)) {
                logLine(_log, "renderer init: DXGI maximum frame latency=1");
            } else {
                logLine(_log,
                        "renderer init: DXGI maximum frame latency unsupported: " +
                            hresultToString(latencyHr));
            }
        }
        ComPtr<IDXGIAdapter> adapter;
        hr = dxgiDevice->GetAdapter(&adapter);
        if (failed(hr, _log, "IDXGIDevice::GetAdapter")) {
            return false;
        }
        DXGI_ADAPTER_DESC adapterDesc = {};
        if (SUCCEEDED(adapter->GetDesc(&adapterDesc))) {
            std::ostringstream adapterLog;
            adapterLog << "renderer init: DXGI adapter vendor=0x"
                       << std::hex << std::uppercase << adapterDesc.VendorId
                       << " device=0x" << adapterDesc.DeviceId
                       << " luid=0x"
                       << (static_cast<std::uint64_t>(static_cast<std::uint32_t>(adapterDesc.AdapterLuid.HighPart)) << 32U |
                           static_cast<std::uint64_t>(adapterDesc.AdapterLuid.LowPart))
                       << std::dec
                       << " dedicatedMiB="
                       << adapterDesc.DedicatedVideoMemory / (1024ULL * 1024ULL)
                       << " sharedMiB="
                       << adapterDesc.SharedSystemMemory / (1024ULL * 1024ULL);
            ComPtr<IDXGIAdapter3> adapter3;
            if (SUCCEEDED(adapter.As(&adapter3))) {
                DXGI_QUERY_VIDEO_MEMORY_INFO memoryInfo = {};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(
                        0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memoryInfo))) {
                    adapterLog << " budgetMiB="
                               << memoryInfo.Budget / (1024ULL * 1024ULL)
                               << " usageMiB="
                               << memoryInfo.CurrentUsage / (1024ULL * 1024ULL);
                }
            }
            logLine(_log, adapterLog.str());
        }
        logLine(_log,
                "renderer init: D3D11 device removed reason=" +
                    hresultToString(_device->GetDeviceRemovedReason()));
        hr = adapter->GetParent(IID_PPV_ARGS(&_factory));
        if (failed(hr, _log, "IDXGIAdapter::GetParent(IDXGIFactory2)")) {
            return false;
        }
        hr = _device.As(&_videoDevice);
        if (failed(hr, _log, "ID3D11Device as ID3D11VideoDevice")) {
            return false;
        }
        hr = _context.As(&_videoContext);
        if (failed(hr, _log, "ID3D11DeviceContext as ID3D11VideoContext")) {
            return false;
        }

        RECT rect = {};
        GetClientRect(_hwnd, &rect);
        const auto width = std::max<UINT>(1, static_cast<UINT>(rect.right - rect.left));
        const auto height = std::max<UINT>(1, static_cast<UINT>(rect.bottom - rect.top));

        DXGI_SWAP_CHAIN_DESC1 desc = {};
        desc.Width = width;
        desc.Height = height;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Stereo = FALSE;
        desc.SampleDesc.Count = 1;
        desc.SampleDesc.Quality = 0;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

        hr = _factory->CreateSwapChainForHwnd(
            _device.Get(), _hwnd, &desc, nullptr, nullptr, &_swapChain);
        if (failed(hr, _log, "IDXGIFactory2::CreateSwapChainForHwnd")) {
            return false;
        }
        _outputWidth = width;
        _outputHeight = height;
        logLine(_log, "renderer init: D3D11/DXGI ready");
        return true;
    }

    IMFDXGIDeviceManager* deviceManager() const {
        return _deviceManager.Get();
    }

    D3DVideoPresenterDebugStats debugStats() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return D3DVideoPresenterDebugStats{
            _presentAttempts,
            _presentBusySkips,
            _slowPresents,
            _presentBusyRecovered,
        };
    }

    void resize() {
        std::lock_guard<std::mutex> lock(_mutex);
        resizeLocked();
    }

    void reset() {
        std::lock_guard<std::mutex> lock(_mutex);
        resetLocked();
    }

    bool present(IMFSample* sample,
                 UINT visibleWidth,
                 UINT visibleHeight,
                 D3DVideoPresentTiming* timing = nullptr) {
        const auto presentStart = std::chrono::steady_clock::now();
        if (timing != nullptr) {
            *timing = {};
        }
        std::lock_guard<std::mutex> lock(_mutex);
        if (_swapChain == nullptr || _videoDevice == nullptr || _videoContext == nullptr) {
            logLine(_log, "renderer present failed: D3D11 swap chain is not ready");
            return false;
        }

        ComPtr<IMFMediaBuffer> buffer;
        HRESULT hr = sample->GetBufferByIndex(0, &buffer);
        if (failed(hr, _log, "IMFSample::GetBufferByIndex")) {
            return false;
        }
        ComPtr<IMFDXGIBuffer> dxgiBuffer;
        hr = buffer.As(&dxgiBuffer);
        if (FAILED(hr)) {
            logLine(_log,
                    "renderer decode produced system-memory sample; DXGI-backed NV12 is "
                    "required for mf-d3d11");
            return false;
        }

        ComPtr<ID3D11Texture2D> inputTexture;
        hr = dxgiBuffer->GetResource(IID_PPV_ARGS(&inputTexture));
        if (failed(hr, _log, "IMFDXGIBuffer::GetResource")) {
            return false;
        }
        UINT subresource = 0;
        dxgiBuffer->GetSubresourceIndex(&subresource);

        D3D11_TEXTURE2D_DESC inputDesc = {};
        inputTexture->GetDesc(&inputDesc);
        if (!ensureVideoProcessorLocked(inputDesc.Width, inputDesc.Height)) {
            return false;
        }
        if (visibleWidth == 0 || visibleWidth > inputDesc.Width) {
            visibleWidth = inputDesc.Width;
        }
        if (visibleHeight == 0 || visibleHeight > inputDesc.Height) {
            visibleHeight = inputDesc.Height;
        }

        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputViewDesc = {};
        inputViewDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        inputViewDesc.Texture2D.MipSlice = 0;
        inputViewDesc.Texture2D.ArraySlice = subresource;
        ComPtr<ID3D11VideoProcessorInputView> inputView;
        hr = _videoDevice->CreateVideoProcessorInputView(
            inputTexture.Get(), _processorEnumerator.Get(), &inputViewDesc, &inputView);
        if (failed(hr, _log, "CreateVideoProcessorInputView")) {
            return false;
        }
        if (!ensureOutputViewLocked()) {
            return false;
        }

        RECT client = {};
        GetClientRect(_hwnd, &client);
        const UINT targetWidth =
            std::max<UINT>(1, static_cast<UINT>(client.right - client.left));
        const UINT targetHeight =
            std::max<UINT>(1, static_cast<UINT>(client.bottom - client.top));
        const RECT dest =
            calculateAspectFitRect(visibleWidth, visibleHeight, targetWidth, targetHeight);
        if (rectNeedsLetterboxClear(dest, targetWidth, targetHeight) &&
            _renderTargetView != nullptr) {
            constexpr float black[] = {0.0f, 0.0f, 0.0f, 1.0f};
            _context->ClearRenderTargetView(_renderTargetView.Get(), black);
        }
        const RECT source = {
            0,
            0,
            static_cast<LONG>(visibleWidth),
            static_cast<LONG>(visibleHeight),
        };
        D3D11_VIDEO_PROCESSOR_STREAM stream = {};
        stream.Enable = TRUE;
        stream.OutputIndex = 0;
        stream.InputFrameOrField = 0;
        stream.PastFrames = 0;
        stream.FutureFrames = 0;
        stream.pInputSurface = inputView.Get();
        const RECT output = {
            0,
            0,
            static_cast<LONG>(targetWidth),
            static_cast<LONG>(targetHeight),
        };
        _videoContext->VideoProcessorSetOutputTargetRect(_processor.Get(), TRUE, &output);
        _videoContext->VideoProcessorSetStreamFrameFormat(
            _processor.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        _videoContext->VideoProcessorSetStreamSourceRect(_processor.Get(), 0, TRUE, &source);
        _videoContext->VideoProcessorSetStreamDestRect(_processor.Get(), 0, TRUE, &dest);
        const auto bltStart = std::chrono::steady_clock::now();
        hr = _videoContext->VideoProcessorBlt(_processor.Get(), _outputView.Get(), 0, 1, &stream);
        const auto bltMs = elapsedMsSince(bltStart);
        if (failed(hr, _log, "ID3D11VideoContext::VideoProcessorBlt")) {
            return false;
        }
        const auto swapPresentStart = std::chrono::steady_clock::now();
        hr = _swapChain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
        bool busyRecovered = false;
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
            Sleep(1);
            hr = _swapChain->Present(0, 0);
            if (SUCCEEDED(hr)) {
                busyRecovered = true;
            }
        }
        const auto swapPresentMs = elapsedMsSince(swapPresentStart);
        const auto totalMs = elapsedMsSince(presentStart);
        ++_presentAttempts;
        if (timing != nullptr) {
            timing->totalMs = totalMs;
            timing->bltMs = bltMs;
            timing->presentMs = swapPresentMs;
            timing->attempts = _presentAttempts;
        }
        if (busyRecovered) {
            ++_presentBusyRecovered;
            if (timing != nullptr) {
                timing->busyRecovered = true;
                timing->busyRecoveredPresents = _presentBusyRecovered;
            }
            if (_mediaDiagnostics && shouldLogCounter(_presentBusyRecovered)) {
                logLine(_log,
                        "renderer present recovered after dxgi busy recovered=" +
                            std::to_string(_presentBusyRecovered) +
                            " attempts=" + std::to_string(_presentAttempts) +
                            " bltMs=" + std::to_string(bltMs) +
                            " presentMs=" + std::to_string(swapPresentMs) +
                            " totalMs=" + std::to_string(totalMs));
            }
        } else if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
            ++_presentBusySkips;
            if (timing != nullptr) {
                timing->busy = true;
                timing->busySkips = _presentBusySkips;
            }
            if (_mediaDiagnostics && shouldLogCounter(_presentBusySkips)) {
                logLine(_log,
                        "renderer present skipped: dxgi busy skips=" +
                            std::to_string(_presentBusySkips) +
                            " attempts=" + std::to_string(_presentAttempts) +
                            " bltMs=" + std::to_string(bltMs) +
                            " presentMs=" + std::to_string(swapPresentMs) +
                            " totalMs=" + std::to_string(totalMs));
            }
            return false;
        }
        if (failed(hr, _log, "IDXGISwapChain1::Present")) {
            return false;
        }
        if (totalMs >= kSlowPresentMs || bltMs >= kSlowPresentStageMs ||
            swapPresentMs >= kSlowPresentStageMs) {
            ++_slowPresents;
            if (timing != nullptr) {
                timing->slow = true;
                timing->slowPresents = _slowPresents;
            }
            if (_mediaDiagnostics) {
                logLine(_log,
                        "renderer slow present totalMs=" + std::to_string(totalMs) +
                            " bltMs=" + std::to_string(bltMs) +
                            " presentMs=" + std::to_string(swapPresentMs) +
                            " slowPresents=" + std::to_string(_slowPresents) +
                            " attempts=" + std::to_string(_presentAttempts));
            }
        }
        return true;
    }

private:
    static RECT calculateAspectFitRect(UINT sourceWidth,
                                       UINT sourceHeight,
                                       UINT targetWidth,
                                       UINT targetHeight) {
        RECT rect = {};
        if (sourceWidth == 0 || sourceHeight == 0 || targetWidth == 0 || targetHeight == 0) {
            return rect;
        }

        const double scaleX = static_cast<double>(targetWidth) / static_cast<double>(sourceWidth);
        const double scaleY = static_cast<double>(targetHeight) / static_cast<double>(sourceHeight);
        const double scale = std::min(scaleX, scaleY);
        const LONG width = std::min<LONG>(
            static_cast<LONG>(targetWidth),
            std::max<LONG>(1, static_cast<LONG>(
                                   std::lround(static_cast<double>(sourceWidth) * scale))));
        const LONG height = std::min<LONG>(
            static_cast<LONG>(targetHeight),
            std::max<LONG>(1, static_cast<LONG>(
                                   std::lround(static_cast<double>(sourceHeight) * scale))));
        const LONG left = (static_cast<LONG>(targetWidth) - width) / 2;
        const LONG top = (static_cast<LONG>(targetHeight) - height) / 2;

        rect.left = left;
        rect.top = top;
        rect.right = left + width;
        rect.bottom = top + height;
        return rect;
    }

    static bool rectNeedsLetterboxClear(const RECT& dest, UINT targetWidth, UINT targetHeight) {
        return dest.left > 0 || dest.top > 0 ||
               dest.right < static_cast<LONG>(targetWidth) ||
               dest.bottom < static_cast<LONG>(targetHeight);
    }

    void resetLocked() {
        _processor.Reset();
        _processorEnumerator.Reset();
        _outputView.Reset();
        _renderTargetView.Reset();
        _swapChain.Reset();
        _videoContext.Reset();
        _videoDevice.Reset();
        _factory.Reset();
        _deviceManager.Reset();
        _context.Reset();
        _device.Reset();
        _hwnd = nullptr;
        _resetToken = 0;
        _inputWidth = 0;
        _inputHeight = 0;
        _outputWidth = 0;
        _outputHeight = 0;
        _outputViewWidth = 0;
        _outputViewHeight = 0;
        _presentAttempts = 0;
        _presentBusySkips = 0;
        _presentBusyRecovered = 0;
        _slowPresents = 0;
    }

    void resizeLocked() {
        if (_swapChain == nullptr || _hwnd == nullptr) {
            return;
        }
        RECT rect = {};
        GetClientRect(_hwnd, &rect);
        const auto width = std::max<UINT>(1, static_cast<UINT>(rect.right - rect.left));
        const auto height = std::max<UINT>(1, static_cast<UINT>(rect.bottom - rect.top));
        if (width == _outputWidth && height == _outputHeight) {
            return;
        }
        _processor.Reset();
        _processorEnumerator.Reset();
        _outputView.Reset();
        _renderTargetView.Reset();
        _outputViewWidth = 0;
        _outputViewHeight = 0;
        HRESULT hr = _swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) {
            logLine(_log, "DXGI ResizeBuffers failed: " + hresultToString(hr));
            return;
        }
        _outputWidth = width;
        _outputHeight = height;
    }

    bool ensureVideoProcessorLocked(UINT inputWidth, UINT inputHeight) {
        resizeLocked();
        if (_processor != nullptr && _processorEnumerator != nullptr && _inputWidth == inputWidth &&
            _inputHeight == inputHeight) {
            return true;
        }

        _processor.Reset();
        _processorEnumerator.Reset();
        _outputView.Reset();
        _renderTargetView.Reset();
        _outputViewWidth = 0;
        _outputViewHeight = 0;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content = {};
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputWidth = inputWidth;
        content.InputHeight = inputHeight;
        content.OutputWidth = _outputWidth;
        content.OutputHeight = _outputHeight;
        content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        content.InputFrameRate.Numerator = 60;
        content.InputFrameRate.Denominator = 1;
        content.OutputFrameRate.Numerator = 60;
        content.OutputFrameRate.Denominator = 1;

        HRESULT hr = _videoDevice->CreateVideoProcessorEnumerator(&content, &_processorEnumerator);
        if (failed(hr, _log, "CreateVideoProcessorEnumerator")) {
            return false;
        }
        hr = _videoDevice->CreateVideoProcessor(_processorEnumerator.Get(), 0, &_processor);
        if (failed(hr, _log, "CreateVideoProcessor")) {
            return false;
        }
        configureVideoProcessorLocked();
        _inputWidth = inputWidth;
        _inputHeight = inputHeight;
        std::ostringstream out;
        out << "renderer init: D3D11 video processor created input=" << inputWidth << "x"
            << inputHeight << " output=" << _outputWidth << "x" << _outputHeight;
        logLine(_log, out.str());
        return true;
    }

    void configureVideoProcessorLocked() {
        if (_processor == nullptr || _videoContext == nullptr) {
            return;
        }
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE inputColor = {};
        inputColor.Usage = 0; // Playback video.
        inputColor.RGB_Range = 0;
        inputColor.YCbCr_Matrix = 1; // BT.709 for 1080p HID streams.
        inputColor.YCbCr_xvYCC = 0;
        inputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;

        D3D11_VIDEO_PROCESSOR_COLOR_SPACE outputColor = {};
        outputColor.Usage = 0;
        outputColor.RGB_Range = 0; // Full-range RGB output.
        outputColor.YCbCr_Matrix = 1;
        outputColor.YCbCr_xvYCC = 0;
        outputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;

        _videoContext->VideoProcessorSetStreamAutoProcessingMode(_processor.Get(), 0, FALSE);
        _videoContext->VideoProcessorSetStreamColorSpace(_processor.Get(), 0, &inputColor);
        _videoContext->VideoProcessorSetOutputColorSpace(_processor.Get(), &outputColor);

        D3D11_VIDEO_COLOR background = {};
        background.RGBA.A = 1.0f;
        _videoContext->VideoProcessorSetOutputBackgroundColor(_processor.Get(), FALSE, &background);
        logLine(_log,
                "renderer init: D3D11 video processor auto processing disabled; "
                "colorSpace=input BT.709 limited, output RGB full");
    }

    bool ensureOutputViewLocked() {
        if (_outputView != nullptr && _outputViewWidth == _outputWidth &&
            _outputViewHeight == _outputHeight && _renderTargetView != nullptr) {
            return true;
        }
        _outputView.Reset();
        _renderTargetView.Reset();

        ComPtr<ID3D11Texture2D> backBuffer;
        HRESULT hr = _swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
        if (failed(hr, _log, "IDXGISwapChain1::GetBuffer")) {
            return false;
        }

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputViewDesc = {};
        outputViewDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        outputViewDesc.Texture2D.MipSlice = 0;
        hr = _videoDevice->CreateVideoProcessorOutputView(
            backBuffer.Get(), _processorEnumerator.Get(), &outputViewDesc, &_outputView);
        if (failed(hr, _log, "CreateVideoProcessorOutputView")) {
            return false;
        }
        hr = _device->CreateRenderTargetView(backBuffer.Get(), nullptr, &_renderTargetView);
        if (failed(hr, _log, "CreateRenderTargetView(video back buffer)")) {
            return false;
        }
        _outputViewWidth = _outputWidth;
        _outputViewHeight = _outputHeight;
        return true;
    }

    LogFn _log;
    mutable std::mutex _mutex;
    HWND _hwnd = nullptr;
    UINT _resetToken = 0;
    UINT _inputWidth = 0;
    UINT _inputHeight = 0;
    UINT _outputWidth = 0;
    UINT _outputHeight = 0;
    UINT _outputViewWidth = 0;
    UINT _outputViewHeight = 0;
    ComPtr<ID3D11Device> _device;
    ComPtr<ID3D11DeviceContext> _context;
    ComPtr<IMFDXGIDeviceManager> _deviceManager;
    ComPtr<IDXGIFactory2> _factory;
    ComPtr<IDXGISwapChain1> _swapChain;
    ComPtr<ID3D11VideoDevice> _videoDevice;
    ComPtr<ID3D11VideoContext> _videoContext;
    ComPtr<ID3D11VideoProcessorEnumerator> _processorEnumerator;
    ComPtr<ID3D11VideoProcessor> _processor;
    ComPtr<ID3D11VideoProcessorOutputView> _outputView;
    ComPtr<ID3D11RenderTargetView> _renderTargetView;
    std::uint64_t _presentAttempts = 0;
    std::uint64_t _presentBusySkips = 0;
    std::uint64_t _presentBusyRecovered = 0;
    std::uint64_t _slowPresents = 0;
    bool _mediaDiagnostics = false;
    static constexpr std::uint64_t kSlowPresentMs = 24;
    static constexpr std::uint64_t kSlowPresentStageMs = 16;
};

class H264MftDecoder {
public:
    explicit H264MftDecoder(LogFn log) : _log(std::move(log)) {}

    void setTraceMediaFrames(bool enabled) {
        _traceMediaFrames = enabled;
    }

    void setMediaDiagnostics(bool enabled) {
        _mediaDiagnostics = enabled;
    }

    void reset() {
        _decoder.Reset();
        _outputTypeSet = false;
        _beginStreamingSent = false;
        _streamStarted = false;
        _markNextDiscontinuity = false;
        _mfLowLatencyEnabled = false;
        _codecLowLatencyEnabled = false;
        _width = 0;
        _height = 0;
        _inputCount = 0;
        _outputPollCount = 0;
        _outputSampleCount = 0;
        _needMoreInputCount = 0;
        _streamChangeCount = 0;
        _notAcceptingCount = 0;
        _slowProcessInputs = 0;
        _slowProcessOutputs = 0;
        _slowOutputDrains = 0;
    }

    bool
    initialize(IMFDXGIDeviceManager* deviceManager, std::uint32_t width, std::uint32_t height) {
        if (_decoder != nullptr && (width == 0 || width == _width) &&
            (height == 0 || height == _height)) {
            return true;
        }
        reset();
        _width = width;
        _height = height;

        HRESULT hr = CoCreateInstance(
            CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&_decoder));
        if (failed(hr, _log, "CoCreateInstance(CMSH264DecoderMFT)")) {
            return false;
        }
        ComPtr<IMFAttributes> decoderAttributes;
        if (SUCCEEDED(_decoder.As(&decoderAttributes)) && decoderAttributes != nullptr &&
            SUCCEEDED(decoderAttributes->SetUINT32(MF_LOW_LATENCY, TRUE))) {
            _mfLowLatencyEnabled = true;
        }
        ComPtr<ICodecAPI> codecApi;
        if (SUCCEEDED(_decoder.As(&codecApi)) && codecApi != nullptr) {
            VARIANT value;
            VariantInit(&value);
            value.vt = VT_BOOL;
            value.boolVal = VARIANT_TRUE;
            if (SUCCEEDED(codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &value))) {
                _codecLowLatencyEnabled = true;
            }
            VariantClear(&value);
        }
        logLine(_log,
                std::string("renderer init: H264 low latency mf=") +
                    (_mfLowLatencyEnabled ? "enabled" : "unsupported") +
                    " codecapi=" + (_codecLowLatencyEnabled ? "enabled" : "unsupported"));
        if (deviceManager != nullptr) {
            hr = _decoder->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                          reinterpret_cast<ULONG_PTR>(deviceManager));
            if (FAILED(hr)) {
                logLine(_log, "H264 decoder rejected D3D manager: " + hresultToString(hr));
            }
        }

        ComPtr<IMFMediaType> inputType;
        hr = MFCreateMediaType(&inputType);
        if (failed(hr, _log, "MFCreateMediaType(video input)")) {
            return false;
        }
        inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        inputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (_width != 0 && _height != 0) {
            MFSetAttributeSize(inputType.Get(), MF_MT_FRAME_SIZE, _width, _height);
        }
        hr = _decoder->SetInputType(0, inputType.Get(), 0);
        if (failed(hr, _log, "H264 decoder SetInputType")) {
            return false;
        }
        return setOutputType();
    }

    bool initialized() const {
        return _decoder != nullptr;
    }

    bool flushForDiscontinuity() {
        if (_decoder == nullptr) {
            return false;
        }
        const HRESULT hr = _decoder->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        if (FAILED(hr)) {
            logLine(_log, "H264 decoder flush failed: " + hresultToString(hr));
            return false;
        }
        _streamStarted = false;
        _markNextDiscontinuity = true;
        logLine(_log, "H264 decoder flushed for discontinuity");
        return true;
    }

    void markNextDiscontinuity() {
        _markNextDiscontinuity = true;
    }

    bool mfLowLatencyEnabled() const {
        return _mfLowLatencyEnabled;
    }

    bool codecLowLatencyEnabled() const {
        return _codecLowLatencyEnabled;
    }

    H264DecoderDebugStats debugStats() const {
        return H264DecoderDebugStats{
            _inputCount,
            _outputPollCount,
            _outputSampleCount,
            _needMoreInputCount,
            _streamChangeCount,
            _notAcceptingCount,
            _slowProcessInputs,
            _slowProcessOutputs,
            _slowOutputDrains,
        };
    }

    template <typename Callback, typename SlowDrainCallback>
    bool processAccessUnit(const Bytes& accessUnit,
                           std::uint64_t cursor,
                           bool keyframe,
                           Callback&& onSample,
                           SlowDrainCallback&& onSlowDrain) {
        if (_decoder == nullptr || accessUnit.empty()) {
            return false;
        }
        ++_inputCount;
        const bool logInput = _traceMediaFrames && shouldLog(_inputCount);
        if (logInput) {
            std::ostringstream out;
            out << "H264 decoder input index=" << _inputCount
                << " bytes=" << accessUnit.size()
                << " cursor=" << cursor;
            logLine(_log, out.str());
        }
        ComPtr<IMFSample> sample;
        HRESULT hr = MFCreateSample(&sample);
        if (failed(hr, _log, "MFCreateSample(video input)")) {
            return false;
        }
        ComPtr<IMFMediaBuffer> buffer;
        hr = MFCreateMemoryBuffer(static_cast<DWORD>(accessUnit.size()), &buffer);
        if (failed(hr, _log, "MFCreateMemoryBuffer(video input)")) {
            return false;
        }
        Byte* data = nullptr;
        DWORD maxLength = 0;
        DWORD currentLength = 0;
        hr = buffer->Lock(&data, &maxLength, &currentLength);
        if (failed(hr, _log, "IMFMediaBuffer::Lock(video input)")) {
            return false;
        }
        std::memcpy(data, accessUnit.data(), accessUnit.size());
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(accessUnit.size()));
        sample->AddBuffer(buffer.Get());
        sample->SetSampleTime(static_cast<LONGLONG>(cursor * 10ULL));
        if (_markNextDiscontinuity) {
            sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
            _markNextDiscontinuity = false;
        }
        if (keyframe) {
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
        }

        if (!_beginStreamingSent) {
            _decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
            _beginStreamingSent = true;
        }
        if (!_streamStarted) {
            _decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
            _streamStarted = true;
        }

        const auto processInputStart = std::chrono::steady_clock::now();
        hr = _decoder->ProcessInput(0, sample.Get(), 0);
        auto processInputMs = elapsedMsSince(processInputStart);
        if (hr == MF_E_NOTACCEPTING) {
            ++_notAcceptingCount;
            if (_mediaDiagnostics) {
                logLine(_log,
                        "H264 decoder input backpressure: MF_E_NOTACCEPTING, draining output");
            }
            drainOutput(cursor, onSample);
            const auto retryInputStart = std::chrono::steady_clock::now();
            hr = _decoder->ProcessInput(0, sample.Get(), 0);
            processInputMs += elapsedMsSince(retryInputStart);
        }
        if (FAILED(hr)) {
            logLine(_log, "H264 decoder ProcessInput failed: " + hresultToString(hr));
            return false;
        }
        if (processInputMs >= kSlowDecoderStageMs) {
            ++_slowProcessInputs;
            if (_mediaDiagnostics) {
                logLine(_log,
                        "H264 decoder slow ProcessInput ms=" +
                            std::to_string(processInputMs) +
                            " bytes=" + std::to_string(accessUnit.size()) +
                            " slowInputs=" + std::to_string(_slowProcessInputs));
            }
        }
        if (logInput) {
            logLine(_log, "H264 decoder input accepted index=" + std::to_string(_inputCount));
        }
        const auto drainStart = std::chrono::steady_clock::now();
        const auto drainStats = drainOutput(cursor, std::forward<Callback>(onSample));
        const auto drainMs = elapsedMsSince(drainStart);
        if (drainMs >= kSlowDecoderDrainMs) {
            ++_slowOutputDrains;
            if (_mediaDiagnostics) {
                logLine(_log,
                        "H264 decoder slow output drain ms=" + std::to_string(drainMs) +
                            " slowDrains=" + std::to_string(_slowOutputDrains));
            }
            H264DecoderSlowEvent event;
            event.cursor = cursor;
            event.accessUnitBytes = static_cast<std::uint64_t>(accessUnit.size());
            event.drainMs = drainMs;
            event.maxProcessOutputMs = drainStats.maxProcessOutputMs;
            event.processOutputCalls = drainStats.processOutputCalls;
            event.outputSamples = drainStats.outputSamples;
            event.slowDrains = _slowOutputDrains;
            onSlowDrain(event);
        }
        return true;
    }

private:
    static bool shouldLog(std::uint64_t count) {
        return count <= 50 || (count % 100) == 0;
    }

    bool setOutputType() {
        if (_decoder == nullptr) {
            return false;
        }
        ComPtr<IMFMediaType> outputType;
        HRESULT hr = MFCreateMediaType(&outputType);
        if (failed(hr, _log, "MFCreateMediaType(video output)")) {
            return false;
        }
        outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        outputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        outputType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        outputType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        if (_width != 0 && _height != 0) {
            MFSetAttributeSize(outputType.Get(), MF_MT_FRAME_SIZE, _width, _height);
        }
        hr = _decoder->SetOutputType(0, outputType.Get(), 0);
        if (FAILED(hr)) {
            for (DWORD i = 0; SUCCEEDED(_decoder->GetOutputAvailableType(0, i, &outputType)); ++i) {
                GUID subtype = {};
                if (SUCCEEDED(outputType->GetGUID(MF_MT_SUBTYPE, &subtype)) &&
                    subtype == MFVideoFormat_NV12 &&
                    SUCCEEDED(_decoder->SetOutputType(0, outputType.Get(), 0))) {
                    _outputTypeSet = true;
                    logLine(_log, "renderer init: H264 decoder output type NV12 selected");
                    return true;
                }
                outputType.Reset();
            }
            logLine(_log, "H264 decoder SetOutputType(NV12) failed: " + hresultToString(hr));
            return false;
        }
        _outputTypeSet = true;
        logLine(_log, "renderer init: H264 decoder output type NV12 selected");
        return true;
    }

    static std::uint64_t sampleCursorUs(IMFSample* sample, std::uint64_t fallbackCursorUs) {
        LONGLONG sampleTime = 0;
        if (sample != nullptr && SUCCEEDED(sample->GetSampleTime(&sampleTime)) &&
            sampleTime >= 0) {
            return static_cast<std::uint64_t>(sampleTime / 10);
        }
        return fallbackCursorUs;
    }

    template <typename Callback>
    H264DecoderDrainStats drainOutput(std::uint64_t fallbackCursorUs, Callback&& onSample) {
        H264DecoderDrainStats stats;
        if (!_outputTypeSet) {
            return stats;
        }
        MFT_OUTPUT_STREAM_INFO streamInfo = {};
        _decoder->GetOutputStreamInfo(0, &streamInfo);
        while (true) {
            ComPtr<IMFSample> outputSample;
            MFT_OUTPUT_DATA_BUFFER output = {};
            output.dwStreamID = 0;
            const bool callerProvidesSample =
                (streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) == 0;
            if (callerProvidesSample) {
                HRESULT hr = MFCreateSample(&outputSample);
                if (failed(hr, _log, "MFCreateSample(video output)")) {
                    return stats;
                }
                ComPtr<IMFMediaBuffer> outputBuffer;
                hr = MFCreateMemoryBuffer(
                    streamInfo.cbSize == 0 ? 4 * 1024 * 1024 : streamInfo.cbSize, &outputBuffer);
                if (failed(hr, _log, "MFCreateMemoryBuffer(video output)")) {
                    return stats;
                }
                outputSample->AddBuffer(outputBuffer.Get());
                output.pSample = outputSample.Get();
            }

            DWORD status = 0;
            const auto processOutputStart = std::chrono::steady_clock::now();
            HRESULT hr = _decoder->ProcessOutput(0, 1, &output, &status);
            const auto processOutputMs = elapsedMsSince(processOutputStart);
            ++_outputPollCount;
            ++stats.processOutputCalls;
            stats.maxProcessOutputMs = std::max(stats.maxProcessOutputMs, processOutputMs);
            if (output.pEvents != nullptr) {
                output.pEvents->Release();
            }
            if (processOutputMs >= kSlowDecoderStageMs) {
                ++_slowProcessOutputs;
                if (_mediaDiagnostics) {
                    logLine(_log,
                            "H264 decoder slow ProcessOutput ms=" +
                                std::to_string(processOutputMs) +
                                " outputPoll=" + std::to_string(_outputPollCount) +
                                " slowOutputs=" + std::to_string(_slowProcessOutputs));
                }
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
                ++_needMoreInputCount;
                if (_traceMediaFrames && shouldLog(_needMoreInputCount)) {
                    std::ostringstream out;
                    out << "H264 decoder needs more input"
                        << " count=" << _needMoreInputCount
                        << " outputPoll=" << _outputPollCount;
                    logLine(_log, out.str());
                }
                return stats;
            }
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                ++_streamChangeCount;
                std::ostringstream out;
                out << "H264 decoder stream change"
                    << " count=" << _streamChangeCount
                    << " outputPoll=" << _outputPollCount;
                logLine(_log, out.str());
                setOutputType();
                continue;
            }
            if (FAILED(hr)) {
                logLine(_log, "H264 decoder ProcessOutput failed: " + hresultToString(hr));
                return stats;
            }
            if (output.pSample != nullptr) {
                ++_outputSampleCount;
                ++stats.outputSamples;
                if (_traceMediaFrames && shouldLog(_outputSampleCount)) {
                    std::ostringstream out;
                    out << "H264 decoder output sample index=" << _outputSampleCount
                        << " outputPoll=" << _outputPollCount
                        << " outputStatus=0x" << std::hex << std::uppercase
                        << output.dwStatus
                        << " transformStatus=0x" << status;
                    logLine(_log, out.str());
                }
                const H264DecoderOutputTiming timing{
                    processOutputMs,
                    _outputPollCount,
                    _outputSampleCount,
                };
                onSample(output.pSample, sampleCursorUs(output.pSample, fallbackCursorUs), timing);
                if (!callerProvidesSample) {
                    output.pSample->Release();
                    output.pSample = nullptr;
                }
            }
        }
    }

    LogFn _log;
    ComPtr<IMFTransform> _decoder;
    bool _outputTypeSet = false;
    bool _beginStreamingSent = false;
    bool _streamStarted = false;
    bool _markNextDiscontinuity = false;
    bool _mfLowLatencyEnabled = false;
    bool _codecLowLatencyEnabled = false;
    std::uint32_t _width = 0;
    std::uint32_t _height = 0;
    std::uint64_t _inputCount = 0;
    std::uint64_t _outputPollCount = 0;
    std::uint64_t _outputSampleCount = 0;
    std::uint64_t _needMoreInputCount = 0;
    std::uint64_t _streamChangeCount = 0;
    std::uint64_t _notAcceptingCount = 0;
    std::uint64_t _slowProcessInputs = 0;
    std::uint64_t _slowProcessOutputs = 0;
    std::uint64_t _slowOutputDrains = 0;
    bool _traceMediaFrames = false;
    bool _mediaDiagnostics = false;
    static constexpr std::uint64_t kSlowDecoderStageMs = 16;
    static constexpr std::uint64_t kSlowDecoderDrainMs = 24;
};
