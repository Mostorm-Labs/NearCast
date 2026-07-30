std::uint32_t defaultChannelMask(const PcmFormat& format) {
    if (format.channels == 1) {
        return SPEAKER_FRONT_CENTER;
    }
    if (format.channels == 2) {
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    }
    return 0;
}

bool supportedPcmForRenderConversion(const PcmFormat& format) {
    return format.sampleRate != 0 && format.channels != 0 && format.blockAlign != 0 &&
           ((format.floatingPoint && format.bitsPerSample == 32) ||
            (!format.floatingPoint &&
             (format.bitsPerSample == 16 || format.bitsPerSample == 32))) &&
           bytesPerSample(format) != 0;
}

HRESULT createPcmMediaType(const PcmFormat& format, IMFMediaType** mediaType) {
    if (mediaType == nullptr) {
        return E_POINTER;
    }
    *mediaType = nullptr;
    if (!supportedPcmForRenderConversion(format)) {
        return MF_E_INVALIDMEDIATYPE;
    }

    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr)) {
        return hr;
    }
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    type->SetGUID(MF_MT_SUBTYPE,
                  format.floatingPoint ? MFAudioFormat_Float : MFAudioFormat_PCM);
    type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, format.sampleRate);
    type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, format.channels);
    type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, format.bitsPerSample);
    type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, format.blockAlign);
    type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, format.sampleRate * format.blockAlign);
    type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    if (const auto channelMask = defaultChannelMask(format); channelMask != 0) {
        type->SetUINT32(MF_MT_AUDIO_CHANNEL_MASK, channelMask);
    }

    *mediaType = type.Detach();
    return S_OK;
}

HRESULT createPcmSample(const Byte* data,
                        std::size_t size,
                        const PcmFormat& format,
                        IMFSample** sample) {
    if (sample == nullptr) {
        return E_POINTER;
    }
    *sample = nullptr;
    if (data == nullptr || size == 0 || size > 0xFFFFFFFFULL) {
        return E_INVALIDARG;
    }

    ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr = MFCreateMemoryBuffer(static_cast<DWORD>(size), &buffer);
    if (FAILED(hr)) {
        return hr;
    }
    Byte* destination = nullptr;
    DWORD maxLength = 0;
    hr = buffer->Lock(&destination, &maxLength, nullptr);
    if (FAILED(hr)) {
        return hr;
    }
    if (size > maxLength) {
        buffer->Unlock();
        return E_UNEXPECTED;
    }
    std::memcpy(destination, data, size);
    buffer->Unlock();
    hr = buffer->SetCurrentLength(static_cast<DWORD>(size));
    if (FAILED(hr)) {
        return hr;
    }

    ComPtr<IMFSample> createdSample;
    hr = MFCreateSample(&createdSample);
    if (FAILED(hr)) {
        return hr;
    }
    hr = createdSample->AddBuffer(buffer.Get());
    if (FAILED(hr)) {
        return hr;
    }
    if (format.blockAlign != 0 && format.sampleRate != 0) {
        const auto frames = size / format.blockAlign;
        const auto duration =
            static_cast<LONGLONG>((frames * 10000000ULL) / format.sampleRate);
        createdSample->SetSampleDuration(duration);
    }

    *sample = createdSample.Detach();
    return S_OK;
}

HRESULT appendSampleBytes(IMFSample* sample, std::vector<Byte>& output) {
    if (sample == nullptr) {
        return E_POINTER;
    }
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr = sample->ConvertToContiguousBuffer(&buffer);
    if (FAILED(hr)) {
        return hr;
    }
    Byte* data = nullptr;
    DWORD maxLength = 0;
    DWORD currentLength = 0;
    hr = buffer->Lock(&data, &maxLength, &currentLength);
    if (FAILED(hr)) {
        return hr;
    }
    const auto originalSize = output.size();
    output.resize(originalSize + currentLength);
    if (currentLength != 0) {
        std::memcpy(output.data() + originalSize, data, currentLength);
    }
    buffer->Unlock();
    return S_OK;
}

class PcmResampler {
public:
    bool initialize(const PcmFormat& inputFormat, const PcmFormat& outputFormat, LogFn log) {
        reset();
        if (!supportedPcmForRenderConversion(inputFormat) ||
            !supportedPcmForRenderConversion(outputFormat)) {
            logLine(log,
                    "WASAPI resampler unsupported format source=" +
                        describePcmFormat(inputFormat) +
                        " mix=" + describePcmFormat(outputFormat));
            return false;
        }

        ComPtr<IUnknown> unknown;
        HRESULT hr = CoCreateInstance(
            CLSID_CResamplerMediaObject, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&unknown));
        if (failed(hr, log, "CoCreateInstance(CResamplerMediaObject)")) {
            return false;
        }
        ComPtr<IWMResamplerProps> resamplerProps;
        if (SUCCEEDED(unknown.As(&resamplerProps))) {
            resamplerProps->SetHalfFilterLength(60);
        }
        hr = unknown.As(&_transform);
        if (failed(hr, log, "Query IMFTransform(CResamplerMediaObject)")) {
            return false;
        }

        ComPtr<IMFMediaType> inputType;
        ComPtr<IMFMediaType> outputType;
        hr = createPcmMediaType(inputFormat, &inputType);
        if (failed(hr, log, "createPcmMediaType(resampler input)")) {
            return false;
        }
        hr = createPcmMediaType(outputFormat, &outputType);
        if (failed(hr, log, "createPcmMediaType(resampler output)")) {
            return false;
        }
        hr = _transform->SetInputType(0, inputType.Get(), 0);
        if (failed(hr, log, "IMFTransform::SetInputType(resampler)")) {
            return false;
        }
        hr = _transform->SetOutputType(0, outputType.Get(), 0);
        if (failed(hr, log, "IMFTransform::SetOutputType(resampler)")) {
            return false;
        }
        hr = _transform->GetOutputStreamInfo(0, &_outputInfo);
        if (failed(hr, log, "IMFTransform::GetOutputStreamInfo(resampler)")) {
            return false;
        }
        _transform->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        hr = _transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        if (failed(hr, log, "IMFTransform::BEGIN_STREAMING(resampler)")) {
            return false;
        }
        hr = _transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        if (failed(hr, log, "IMFTransform::START_OF_STREAM(resampler)")) {
            return false;
        }

        _inputFormat = inputFormat;
        _outputFormat = outputFormat;
        _valid = true;
        logLine(log,
                "WASAPI PCM resampler enabled source=" +
                    describePcmFormat(inputFormat) +
                    " mix=" + describePcmFormat(outputFormat));
        return true;
    }

    void reset() {
        _transform.Reset();
        _outputInfo = {};
        _inputFormat = {};
        _outputFormat = {};
        _valid = false;
    }

    bool matches(const PcmFormat& inputFormat, const PcmFormat& outputFormat) const {
        return _valid && samePcmFormat(_inputFormat, inputFormat) &&
               samePcmFormat(_outputFormat, outputFormat);
    }

    bool process(const Byte* data, std::size_t size, std::vector<Byte>& output, LogFn log) {
        output.clear();
        if (!_valid || _transform == nullptr || data == nullptr || size == 0) {
            return false;
        }

        ComPtr<IMFSample> inputSample;
        HRESULT hr = createPcmSample(data, size, _inputFormat, &inputSample);
        if (failed(hr, log, "createPcmSample(resampler input)")) {
            return false;
        }
        hr = _transform->ProcessInput(0, inputSample.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) {
            if (!drain(output, log)) {
                return false;
            }
            hr = _transform->ProcessInput(0, inputSample.Get(), 0);
        }
        if (failed(hr, log, "IMFTransform::ProcessInput(resampler)")) {
            return false;
        }
        return drain(output, log);
    }

private:
    bool drain(std::vector<Byte>& output, LogFn log) {
        while (true) {
            const DWORD estimatedBytes = std::max<DWORD>(
                _outputFormat.blockAlign * 1024U,
                ((_outputFormat.sampleRate * _outputFormat.blockAlign) / 10U +
                 _outputFormat.blockAlign - 1U) /
                    _outputFormat.blockAlign * _outputFormat.blockAlign);
            const DWORD bufferBytes = std::max<DWORD>(_outputInfo.cbSize, estimatedBytes);

            ComPtr<IMFMediaBuffer> outputBuffer;
            HRESULT hr = MFCreateMemoryBuffer(bufferBytes, &outputBuffer);
            if (failed(hr, log, "MFCreateMemoryBuffer(resampler output)")) {
                return false;
            }
            ComPtr<IMFSample> outputSample;
            hr = MFCreateSample(&outputSample);
            if (failed(hr, log, "MFCreateSample(resampler output)")) {
                return false;
            }
            outputSample->AddBuffer(outputBuffer.Get());

            MFT_OUTPUT_DATA_BUFFER outputData = {};
            outputData.dwStreamID = 0;
            outputData.pSample = outputSample.Get();
            DWORD status = 0;
            hr = _transform->ProcessOutput(0, 1, &outputData, &status);
            if (outputData.pEvents != nullptr) {
                outputData.pEvents->Release();
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
                return true;
            }
            if (failed(hr, log, "IMFTransform::ProcessOutput(resampler)")) {
                return false;
            }
            hr = appendSampleBytes(outputSample.Get(), output);
            if (failed(hr, log, "appendSampleBytes(resampler output)")) {
                return false;
            }
        }
    }

    ComPtr<IMFTransform> _transform;
    MFT_OUTPUT_STREAM_INFO _outputInfo = {};
    PcmFormat _inputFormat;
    PcmFormat _outputFormat;
    bool _valid = false;
};

class DefaultRenderDeviceNotifier final : public IMMNotificationClient {
public:
    explicit DefaultRenderDeviceNotifier(std::atomic_bool& changed) : _changed(changed) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) {
            *object = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++_refs;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const auto refs = --_refs;
        if (refs == 0) {
            delete this;
        }
        return refs;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow,
                                                     ERole,
                                                     LPCWSTR) override {
        if (flow == eRender) {
            _changed.store(true);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
        _changed.store(true);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
        return S_OK;
    }

private:
    std::atomic_ulong _refs{1};
    std::atomic_bool& _changed;
};

class WasapiRenderer {
public:
    explicit WasapiRenderer(LogFn log) : _log(std::move(log)) {}

    ~WasapiRenderer() {
        stop();
    }

    bool initialize() {
        if (_audioClient != nullptr && !_endpointChangeRequested.load()) {
            return true;
        }
        if (_audioClient != nullptr) {
            logLine(_log, "WASAPI default render endpoint changed; reopening audio client");
            stopEndpoint();
            _endpointChangeRequested.store(false);
        }

        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
        if (failed(hr, _log, "CoCreateInstance(MMDeviceEnumerator)")) {
            return false;
        }
        ComPtr<IMMDevice> device;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (failed(hr, _log, "GetDefaultAudioEndpoint(render)")) {
            return false;
        }
        std::wstring endpointId;
        LPWSTR rawEndpointId = nullptr;
        if (SUCCEEDED(device->GetId(&rawEndpointId)) && rawEndpointId != nullptr) {
            endpointId = rawEndpointId;
            CoTaskMemFree(rawEndpointId);
        }
        hr = device->Activate(__uuidof(IAudioClient),
                              CLSCTX_ALL,
                              nullptr,
                              reinterpret_cast<void**>(_audioClient.GetAddressOf()));
        if (failed(hr, _log, "IMMDevice::Activate(IAudioClient)")) {
            return false;
        }
        WAVEFORMATEX* mixFormat = nullptr;
        hr = _audioClient->GetMixFormat(&mixFormat);
        if (failed(hr, _log, "IAudioClient::GetMixFormat")) {
            return false;
        }
        _mixFormat.reset(mixFormat);
        _mixPcmFormatValid = pcmFormatFromWaveFormat(*_mixFormat, _mixPcmFormat);
        if (!_mixPcmFormatValid) {
            logLine(_log, "WASAPI mix format is not PCM/float; audio playback disabled");
            return false;
        }
        hr = _audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED, 0, kAudioBufferDuration, 0, _mixFormat.get(), nullptr);
        if (failed(hr, _log, "IAudioClient::Initialize")) {
            return false;
        }
        hr = _audioClient->GetService(IID_PPV_ARGS(&_renderClient));
        if (failed(hr, _log, "IAudioClient::GetService(IAudioRenderClient)")) {
            return false;
        }
        hr = _audioClient->GetBufferSize(&_bufferFrames);
        if (failed(hr, _log, "IAudioClient::GetBufferSize")) {
            return false;
        }
        std::ostringstream out;
        out << "renderer init: WASAPI render endpoint ready sampleRate="
            << _mixFormat->nSamplesPerSec << " channels=" << _mixFormat->nChannels
            << " blockAlign=" << _mixFormat->nBlockAlign
            << " format=" << describePcmFormat(_mixPcmFormat);
        logLine(_log, out.str());

        _deviceEnumerator = enumerator;
        _deviceNotifier.Attach(new DefaultRenderDeviceNotifier(_endpointChangeRequested));
        hr = _deviceEnumerator->RegisterEndpointNotificationCallback(_deviceNotifier.Get());
        if (FAILED(hr)) {
            logLine(_log, "WASAPI endpoint notification registration failed: " + hresultToString(hr));
            _deviceNotifier.Reset();
            _deviceEnumerator.Reset();
        }
        _endpointId = std::move(endpointId);
        return true;
    }

    WAVEFORMATEX* mixFormat() const {
        return _mixFormat.get();
    }

    void setMuted(bool muted) {
        const bool previous = _muted.exchange(muted);
        if (previous != muted) {
            logLine(_log, std::string("WASAPI mute state=") + (muted ? "muted" : "unmuted"));
        }
    }

    void setMediaDiagnostics(bool enabled) {
        _mediaDiagnostics = enabled;
    }

    void setAudioDelayMs(std::uint32_t delayMs) {
        constexpr std::uint32_t kMaxAudioDelayMs = 1000;
        const auto clamped = std::min(delayMs, kMaxAudioDelayMs);
        const auto previous = _audioDelayMs.exchange(clamped);
        if (previous == clamped) {
            return;
        }
        resetDelayBuffer();
        logLine(_log,
                "WASAPI audio delay changed previous=" + std::to_string(previous) +
                    " audioDelayMs=" + std::to_string(clamped));
    }

    std::uint32_t audioDelayMs() const {
        return _audioDelayMs.load();
    }

    AudioDelayBufferStats audioDelayBufferStats() const {
        std::lock_guard<std::mutex> lock(_delayMutex);
        AudioDelayBufferStats stats;
        stats.audioDelayMs = _audioDelayMs.load();
        stats.bufferedBytes = _delayBuffer.size();
        stats.bufferedMs = pcmBytesToMs(stats.bufferedBytes);
        stats.actualMs = stats.bufferedMs;
        stats.targetBytes = delayBytesForMs(stats.audioDelayMs);
        stats.targetMs = stats.audioDelayMs;
        stats.backlogBytes = stats.bufferedBytes > stats.targetBytes
            ? stats.bufferedBytes - stats.targetBytes
            : 0;
        stats.backlogMs = pcmBytesToMs(stats.backlogBytes);
        stats.maxBufferedBytes = maxDelayBufferBytes(stats.targetBytes);
        stats.maxBufferedMs = pcmBytesToMs(stats.maxBufferedBytes);
        stats.queueCapBytes = stats.maxBufferedBytes;
        stats.queueCapMs = stats.maxBufferedMs;
        stats.maxObservedBufferedBytes = _delayMaxObservedBufferedBytes;
        stats.maxObservedBufferedMs = pcmBytesToMs(stats.maxObservedBufferedBytes);
        stats.trimDrops = _delayTrimDrops;
        stats.trimmedBytes = _delayTrimmedBytes;
        stats.primed = _delayPrimed;
        stats.backlogActive = stats.backlogBytes != 0;
        stats.wasapiOverflowActive = _overflowActive;
        stats.wasapiOverflowDropsTotal = _overflowDropsTotal;
        return stats;
    }

    AudioPlaybackClockStats audioPlaybackClockStats() const {
        AudioPlaybackClockStats stats;
        if (_audioClient == nullptr || _mixFormat == nullptr || _mixFormat->nSamplesPerSec == 0) {
            return stats;
        }

        UINT32 padding = 0;
        const HRESULT hr = _audioClient->GetCurrentPadding(&padding);
        if (FAILED(hr)) {
            return stats;
        }

        stats.valid = _started;
        stats.anchorValid = _playbackAnchorValid;
        stats.anchorCursorUs = _playbackAnchorCursorUs;
        stats.submittedFrames = _submittedFrames;
        stats.paddingFrames = padding;
        stats.playedFramesEstimate = _submittedFrames > padding ? _submittedFrames - padding : 0;
        stats.sampleRate = _mixFormat->nSamplesPerSec;
        return stats;
    }

    void stop() {
        stopEndpoint();
        _endpointChangeRequested.store(false);
    }

    void writePcmConverted(const Byte* data,
                           std::size_t size,
                           const PcmFormat& sourceFormat,
                           std::uint64_t cursor) {
        if (data == nullptr || size == 0) {
            return;
        }
        if (!initialize() || !_mixPcmFormatValid) {
            return;
        }
        if (samePcmFormat(sourceFormat, _mixPcmFormat)) {
            writePcm(data, size, cursor);
            return;
        }
        if (!supportedPcmForRenderConversion(sourceFormat) ||
            !supportedPcmForRenderConversion(_mixPcmFormat)) {
            if (!_formatMismatchLogged) {
                _formatMismatchLogged = true;
                logLine(_log,
                        "WASAPI PCM conversion unsupported source=" +
                            describePcmFormat(sourceFormat) +
                            " mix=" + describePcmFormat(_mixPcmFormat));
            }
            return;
        }

        std::vector<Byte> converted;
        if (!_resampler.matches(sourceFormat, _mixPcmFormat) &&
            !_resampler.initialize(sourceFormat, _mixPcmFormat, _log)) {
            manualConvertAndWrite(data, size, sourceFormat, cursor);
            return;
        }
        if (!_resampler.process(data, size, converted, _log)) {
            if (!_resamplerProcessFailureLogged) {
                _resamplerProcessFailureLogged = true;
                logLine(_log,
                        "WASAPI PCM resampler failed during processing source=" +
                            describePcmFormat(sourceFormat) +
                            " mix=" + describePcmFormat(_mixPcmFormat));
            }
            _resampler.reset();
            manualConvertAndWrite(data, size, sourceFormat, cursor);
            return;
        }
        _resamplerProcessFailureLogged = false;
        if (!converted.empty()) {
            writePcm(converted.data(), converted.size(), cursor);
        }
    }

    void writePcm(const Byte* data, std::size_t size, std::uint64_t cursor) {
        writePcmWithDelay(data, size, cursor);
    }

private:
    struct WaveFormatDeleter {
        void operator()(WAVEFORMATEX* value) const {
            if (value != nullptr) {
                CoTaskMemFree(value);
            }
        }
    };

    void writePcmWithDelay(const Byte* data, std::size_t size, std::uint64_t cursor) {
        if (data == nullptr || size == 0) {
            return;
        }
        if (_endpointChangeRequested.load()) {
            initialize();
        }
        if (_audioClient == nullptr || _renderClient == nullptr || _mixFormat == nullptr) {
            return;
        }
        const auto blockAlign = _mixFormat->nBlockAlign;
        if (blockAlign == 0) {
            return;
        }
        const auto alignedSize = (size / blockAlign) * blockAlign;
        if (alignedSize == 0) {
            return;
        }

        const auto delayMs = _audioDelayMs.load();
        if (delayMs == 0) {
            resetDelayBuffer();
            writePcmImmediate(data, alignedSize, cursor);
            return;
        }

        const auto delayBytes = delayBytesForMs(delayMs);
        if (delayBytes == 0) {
            resetDelayBuffer();
            writePcmImmediate(data, alignedSize, cursor);
            return;
        }

        std::lock_guard<std::mutex> lock(_delayMutex);
        _delayBuffer.insert(_delayBuffer.end(), data, data + alignedSize);
        _delayMaxObservedBufferedBytes = std::max<std::uint64_t>(
            _delayMaxObservedBufferedBytes,
            _delayBuffer.size());
        trimDelayBufferIfNeeded(delayBytes, cursor);
        if (_delayBuffer.size() <= delayBytes) {
            return;
        }

        if (!_delayPrimed) {
            _delayPrimed = true;
            logLine(_log,
                    "WASAPI audio delay primed audioDelayMs=" + std::to_string(delayMs) +
                        " bufferedBytes=" + std::to_string(_delayBuffer.size()));
        }

        drainDelayBufferPlayableBytes(delayBytes, cursor);
        trimDelayBufferIfNeeded(delayBytes, cursor);
    }

    void drainDelayBufferPlayableBytes(std::size_t delayBytes, std::uint64_t cursor) {
        if (_mixFormat == nullptr || _mixFormat->nBlockAlign == 0) {
            return;
        }
        const auto blockAlign = static_cast<std::size_t>(_mixFormat->nBlockAlign);
        auto maxChunkBytes = maxDelayWriteChunkBytes();
        maxChunkBytes -= maxChunkBytes % blockAlign;
        if (maxChunkBytes == 0) {
            return;
        }

        while (_delayBuffer.size() > delayBytes) {
            auto playableBytes = _delayBuffer.size() - delayBytes;
            playableBytes -= playableBytes % blockAlign;
            if (playableBytes == 0) {
                return;
            }

            const auto chunkBytes = std::min(playableBytes, maxChunkBytes);
            const auto consumed = writePcmImmediate(_delayBuffer.data(), chunkBytes, cursor);
            if (consumed == 0) {
                return;
            }
            _delayBuffer.erase(_delayBuffer.begin(), _delayBuffer.begin() + consumed);
            if (consumed < chunkBytes) {
                return;
            }
        }
    }

    std::size_t writePcmImmediate(const Byte* data, std::size_t size, std::uint64_t cursor) {
        if (_audioClient == nullptr || _renderClient == nullptr || _mixFormat == nullptr ||
            size == 0) {
            return 0;
        }
        const auto blockAlign = _mixFormat->nBlockAlign;
        if (blockAlign == 0) {
            return 0;
        }
        UINT32 frames = static_cast<UINT32>(size / blockAlign);
        if (frames == 0) {
            return 0;
        }
        UINT32 padding = 0;
        HRESULT hr = _audioClient->GetCurrentPadding(&padding);
        if (FAILED(hr)) {
            logLine(_log, "WASAPI GetCurrentPadding failed: " + hresultToString(hr));
            requestEndpointReopenIfNeeded(hr);
            return 0;
        }
        const UINT32 available = _bufferFrames > padding ? _bufferFrames - padding : 0;
        if (available == 0) {
            noteOverflowDrop(_bufferFrames, padding, available, frames, cursor);
            return 0;
        }
        noteOverflowRecovered();
        if (frames > available) {
            frames = available;
        }
        BYTE* output = nullptr;
        hr = _renderClient->GetBuffer(frames, &output);
        if (FAILED(hr)) {
            logLine(_log, "WASAPI GetBuffer failed: " + hresultToString(hr));
            requestEndpointReopenIfNeeded(hr);
            return 0;
        }
        const auto bytesToWrite = static_cast<std::size_t>(frames) * blockAlign;
        if (_submittedFrames == 0) {
            // A mute, endpoint change, or audio-pipeline reset restarts the
            // WASAPI submitted-frame counter.  Keep the corresponding media
            // cursor so AudioMaster never maps the restarted counter onto an
            // old stream-open anchor.
            _playbackAnchorCursorUs = cursor;
            _playbackAnchorValid = true;
        }
        if (_muted.load()) {
            std::memset(output, 0, bytesToWrite);
        } else {
            std::memcpy(output, data, bytesToWrite);
        }
        hr = _renderClient->ReleaseBuffer(frames, 0);
        if (FAILED(hr)) {
            logLine(_log, "WASAPI ReleaseBuffer failed: " + hresultToString(hr));
            requestEndpointReopenIfNeeded(hr);
            return 0;
        }
        _submittedFrames += frames;
        if (!_started) {
            hr = _audioClient->Start();
            if (FAILED(hr)) {
                logLine(_log, "WASAPI start failed: " + hresultToString(hr));
                requestEndpointReopenIfNeeded(hr);
                return 0;
            }
            _started = true;
            logLine(_log, "WASAPI start");
        }
        return bytesToWrite;
    }

    void stopEndpoint() {
        if (_deviceEnumerator != nullptr && _deviceNotifier != nullptr) {
            _deviceEnumerator->UnregisterEndpointNotificationCallback(_deviceNotifier.Get());
        }
        _deviceNotifier.Reset();
        _deviceEnumerator.Reset();
        if (_audioClient != nullptr && _started) {
            _audioClient->Stop();
        }
        _started = false;
        _renderClient.Reset();
        _audioClient.Reset();
        _mixFormat.reset();
        _mixPcmFormat = {};
        _mixPcmFormatValid = false;
        _endpointId.clear();
        _resampler.reset();
        resetDelayBuffer();
        _conversionLogged = false;
        _formatMismatchLogged = false;
        _resamplerProcessFailureLogged = false;
        _overflowActive = false;
        _overflowDropsSinceSummary = 0;
        _overflowDropsTotal = 0;
        _submittedFrames = 0;
        _playbackAnchorCursorUs = 0;
        _playbackAnchorValid = false;
        _bufferFrames = 0;
    }

    void resetDelayBuffer() {
        std::lock_guard<std::mutex> lock(_delayMutex);
        resetDelayBufferLocked();
    }

    void resetDelayBufferLocked() {
        _delayBuffer.clear();
        _delayPrimed = false;
    }

    std::size_t delayBytesForMs(std::uint32_t delayMs) const {
        return pcmBytesForMs(delayMs);
    }

    std::size_t pcmBytesForMs(std::uint32_t delayMs) const {
        if (_mixFormat == nullptr || _mixFormat->nSamplesPerSec == 0 ||
            _mixFormat->nBlockAlign == 0) {
            return 0;
        }
        const auto frames =
            (static_cast<std::uint64_t>(_mixFormat->nSamplesPerSec) * delayMs + 999ULL) / 1000ULL;
        return static_cast<std::size_t>(frames * _mixFormat->nBlockAlign);
    }

    std::uint64_t pcmBytesToMs(std::uint64_t bytes) const {
        if (_mixFormat == nullptr || _mixFormat->nSamplesPerSec == 0 ||
            _mixFormat->nBlockAlign == 0) {
            return 0;
        }
        const auto bytesPerSecond =
            static_cast<std::uint64_t>(_mixFormat->nSamplesPerSec) * _mixFormat->nBlockAlign;
        if (bytesPerSecond == 0) {
            return 0;
        }
        return (bytes * 1000ULL) / bytesPerSecond;
    }

    std::size_t maxDelayWriteChunkBytes() const {
        return pcmBytesForMs(kDelayWriteChunkMs);
    }

    std::size_t maxDelayBufferBytes(std::size_t delayBytes) const {
        const auto backlogBytes = pcmBytesForMs(kDelayBacklogBudgetMs);
        if (backlogBytes == 0) {
            return 0;
        }
        return delayBytes + backlogBytes;
    }

    void trimDelayBufferIfNeeded(std::size_t delayBytes, std::uint64_t cursor) {
        if (_mixFormat == nullptr || _mixFormat->nSamplesPerSec == 0 ||
            _mixFormat->nBlockAlign == 0) {
            return;
        }
        const auto maxBufferedBytes = maxDelayBufferBytes(delayBytes);
        if (_delayBuffer.size() <= maxBufferedBytes) {
            return;
        }

        auto dropBytes = _delayBuffer.size() - maxBufferedBytes;
        dropBytes -= dropBytes % _mixFormat->nBlockAlign;
        if (dropBytes == 0) {
            return;
        }
        _delayBuffer.erase(_delayBuffer.begin(), _delayBuffer.begin() + dropBytes);
        ++_delayTrimDrops;
        _delayTrimmedBytes += dropBytes;
        if (_mediaDiagnostics && shouldLogCounter(_delayTrimDrops)) {
            logLine(_log,
                    "WASAPI audio delay buffer trimmed dropBytes=" +
                        std::to_string(dropBytes) +
                        " bufferedBytes=" + std::to_string(_delayBuffer.size()) +
                        " cursor=" + std::to_string(cursor) +
                        " trims=" + std::to_string(_delayTrimDrops));
        }
    }

    void noteOverflowDrop(UINT32 bufferFrames,
                          UINT32 padding,
                          UINT32 available,
                          UINT32 frames,
                          std::uint64_t cursor) {
        ++_overflowDropsTotal;
        ++_overflowDropsSinceSummary;
        const auto now = std::chrono::steady_clock::now();
        if (!_overflowActive) {
            _overflowActive = true;
            _overflowStarted = now;
            _overflowLastSummary = now;
            if (_mediaDiagnostics) {
                logLine(_log,
                        "WASAPI render buffer full started; dropping PCM chunks"
                        " bufferFrames=" +
                            std::to_string(bufferFrames) +
                            " padding=" + std::to_string(padding) +
                            " available=" + std::to_string(available) +
                            " frames=" + std::to_string(frames) +
                            " cursor=" + std::to_string(cursor));
            }
            return;
        }
        if (_mediaDiagnostics && now - _overflowLastSummary >= std::chrono::seconds(5)) {
            const auto activeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - _overflowStarted).count();
            logLine(_log,
                    "WASAPI render buffer full summary activeMs=" +
                        std::to_string(activeMs) +
                        " dropsSinceSummary=" +
                        std::to_string(_overflowDropsSinceSummary) +
                        " totalDrops=" + std::to_string(_overflowDropsTotal));
            _overflowDropsSinceSummary = 0;
            _overflowLastSummary = now;
        }
    }

    void noteOverflowRecovered() {
        if (!_overflowActive) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        const auto activeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - _overflowStarted).count();
        if (_mediaDiagnostics) {
            logLine(_log,
                    "WASAPI render buffer full recovered activeMs=" +
                        std::to_string(activeMs) +
                        " dropsSinceSummary=" +
                        std::to_string(_overflowDropsSinceSummary) +
                        " totalDrops=" + std::to_string(_overflowDropsTotal));
        }
        _overflowActive = false;
        _overflowDropsSinceSummary = 0;
    }

    void manualConvertAndWrite(const Byte* data,
                               std::size_t size,
                               const PcmFormat& sourceFormat,
                               std::uint64_t cursor) {
        const auto inputBytesPerSample = bytesPerSample(sourceFormat);
        const auto outputBytesPerSample = bytesPerSample(_mixPcmFormat);
        if (sourceFormat.sampleRate != _mixPcmFormat.sampleRate ||
            sourceFormat.channels == 0 || _mixPcmFormat.channels == 0 ||
            sourceFormat.blockAlign == 0 || _mixPcmFormat.blockAlign == 0 ||
            inputBytesPerSample == 0 || outputBytesPerSample == 0 ||
            !supportedPcmForRenderConversion(sourceFormat) ||
            !supportedPcmForRenderConversion(_mixPcmFormat)) {
            if (!_formatMismatchLogged) {
                _formatMismatchLogged = true;
                logLine(_log,
                        "WASAPI PCM conversion unsupported source=" +
                            describePcmFormat(sourceFormat) +
                            " mix=" + describePcmFormat(_mixPcmFormat));
            }
            return;
        }
        if (!_conversionLogged) {
            _conversionLogged = true;
            logLine(_log,
                    "WASAPI PCM conversion enabled source=" +
                        describePcmFormat(sourceFormat) + " mix=" +
                        describePcmFormat(_mixPcmFormat));
        }
        const auto frames = size / sourceFormat.blockAlign;
        if (frames == 0) {
            return;
        }
        std::vector<Byte> converted(frames * _mixPcmFormat.blockAlign);
        for (std::size_t frameIndex = 0; frameIndex < frames; ++frameIndex) {
            const Byte* inputFrame =
                data + frameIndex * static_cast<std::size_t>(sourceFormat.blockAlign);
            Byte* outputFrame =
                converted.data() + frameIndex * static_cast<std::size_t>(_mixPcmFormat.blockAlign);
            for (std::uint32_t outChannel = 0; outChannel < _mixPcmFormat.channels; ++outChannel) {
                float sample = 0.0f;
                if (_mixPcmFormat.channels == 1 && sourceFormat.channels > 1) {
                    for (std::uint32_t inChannel = 0; inChannel < sourceFormat.channels;
                         ++inChannel) {
                        sample += readPcmSampleAsFloat(inputFrame, sourceFormat, inChannel);
                    }
                    sample /= static_cast<float>(sourceFormat.channels);
                } else {
                    const auto inChannel =
                        sourceFormat.channels == 1
                            ? 0U
                            : std::min<std::uint32_t>(outChannel, sourceFormat.channels - 1U);
                    sample = readPcmSampleAsFloat(inputFrame, sourceFormat, inChannel);
                }
                writeFloatToPcmSample(outputFrame, _mixPcmFormat, outChannel, sample);
            }
        }
        writePcm(converted.data(), converted.size(), cursor);
    }

    void requestEndpointReopenIfNeeded(HRESULT hr) {
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING
#ifdef AUDCLNT_E_RESOURCES_INVALIDATED
            || hr == AUDCLNT_E_RESOURCES_INVALIDATED
#endif
        ) {
            _endpointChangeRequested.store(true);
        }
    }

    LogFn _log;
    std::atomic_bool _muted{false};
    std::atomic_bool _endpointChangeRequested{false};
    bool _mediaDiagnostics = false;
    std::atomic<std::uint32_t> _audioDelayMs{250};
    mutable std::mutex _delayMutex;
    bool _started = false;
    UINT32 _bufferFrames = 0;
    std::wstring _endpointId;
    std::unique_ptr<WAVEFORMATEX, WaveFormatDeleter> _mixFormat;
    PcmFormat _mixPcmFormat;
    bool _mixPcmFormatValid = false;
    bool _conversionLogged = false;
    bool _formatMismatchLogged = false;
    bool _resamplerProcessFailureLogged = false;
    bool _overflowActive = false;
    std::uint64_t _overflowDropsSinceSummary = 0;
    std::uint64_t _overflowDropsTotal = 0;
    std::uint64_t _submittedFrames = 0;
    std::uint64_t _playbackAnchorCursorUs = 0;
    bool _playbackAnchorValid = false;
    std::chrono::steady_clock::time_point _overflowStarted;
    std::chrono::steady_clock::time_point _overflowLastSummary;
    std::vector<Byte> _delayBuffer;
    bool _delayPrimed = false;
    std::uint64_t _delayTrimDrops = 0;
    std::uint64_t _delayTrimmedBytes = 0;
    std::uint64_t _delayMaxObservedBufferedBytes = 0;
    static constexpr std::uint32_t kDelayWriteChunkMs = 20;
    static constexpr std::uint32_t kDelayBacklogBudgetMs = 250;
    PcmResampler _resampler;
    ComPtr<IMMDeviceEnumerator> _deviceEnumerator;
    ComPtr<DefaultRenderDeviceNotifier> _deviceNotifier;
    ComPtr<IAudioClient> _audioClient;
    ComPtr<IAudioRenderClient> _renderClient;
};

class AacMftDecoder {
public:
    explicit AacMftDecoder(LogFn log) : _log(std::move(log)) {}

    void reset() {
        _decoder.Reset();
        _streamingStarted = false;
        _sampleRate = 0;
        _channels = 0;
        _samplingIndex = 0;
        _profile = 0;
        _feedFullAdtsFrames = false;
        _inputModeName = "none";
        _outputFormat = {};
    }

    bool initialize(const AdtsConfig& config, const WAVEFORMATEX& outputFormat) {
        if (_decoder != nullptr && _sampleRate == config.sampleRate &&
            _channels == config.channels && _samplingIndex == config.samplingIndex &&
            _profile == config.profile) {
            return true;
        }
        reset();
        _sampleRate = config.sampleRate;
        _channels = config.channels;
        _samplingIndex = config.samplingIndex;
        _profile = config.profile;

        static const std::array<InputAttempt, 4> kAttempts = {{
            {"aac/adts", MFAudioFormat_AAC, 1, UserDataKind::HeAac, true},
            {"adts-subtype", MFAudioFormat_ADTS, 1, UserDataKind::None, true},
            {"aac/raw", MFAudioFormat_AAC, 0, UserDataKind::HeAac, false},
            {"raw-aac1", MEDIASUBTYPE_RAW_AAC1, 0, UserDataKind::AscOnly, false},
        }};
        for (const auto& attempt : kAttempts) {
            if (tryInitializeAttempt(config, outputFormat, attempt)) {
                return true;
            }
            _decoder.Reset();
            _streamingStarted = false;
        }
        logLine(_log,
                "AAC decoder input config rejected by all modes sampleRate=" +
                    std::to_string(_sampleRate) + " channels=" + std::to_string(_channels) +
                    " profile=" + std::to_string(_profile) +
                    " samplingIndex=" + std::to_string(_samplingIndex));
        reset();
        return false;
    }

    bool expectsFullAdtsFrames() const {
        return _feedFullAdtsFrames;
    }

    template <typename Callback>
    void
    processFrame(const Byte* frame, std::size_t frameSize, std::uint64_t cursor, Callback&& onPcm) {
        if (_decoder == nullptr || frame == nullptr || frameSize == 0) {
            return;
        }
        ComPtr<IMFSample> sample;
        HRESULT hr = MFCreateSample(&sample);
        if (failed(hr, _log, "MFCreateSample(AAC input)")) {
            return;
        }
        ComPtr<IMFMediaBuffer> buffer;
        hr = MFCreateMemoryBuffer(static_cast<DWORD>(frameSize), &buffer);
        if (failed(hr, _log, "MFCreateMemoryBuffer(AAC input)")) {
            return;
        }
        Byte* data = nullptr;
        DWORD maxLength = 0;
        DWORD currentLength = 0;
        hr = buffer->Lock(&data, &maxLength, &currentLength);
        if (failed(hr, _log, "AAC input buffer Lock")) {
            return;
        }
        std::memcpy(data, frame, frameSize);
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(frameSize));
        sample->AddBuffer(buffer.Get());
        sample->SetSampleTime(static_cast<LONGLONG>(cursor * 10ULL));

        if (!_streamingStarted) {
            _decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
            _decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
            _streamingStarted = true;
        }
        hr = _decoder->ProcessInput(0, sample.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) {
            drainOutput(onPcm);
            hr = _decoder->ProcessInput(0, sample.Get(), 0);
        }
        if (FAILED(hr)) {
            logLine(_log, "AAC decoder ProcessInput failed: " + hresultToString(hr));
            return;
        }
        drainOutput(std::forward<Callback>(onPcm));
    }

private:
    enum class UserDataKind {
        None,
        AscOnly,
        HeAac,
    };

    struct InputAttempt {
        const char* name;
        GUID subtype;
        std::uint32_t payloadType;
        UserDataKind userDataKind;
        bool feedFullAdtsFrames;
    };

    static void appendLe16(Bytes& out, std::uint16_t value) {
        out.push_back(static_cast<Byte>(value & 0xFFU));
        out.push_back(static_cast<Byte>((value >> 8U) & 0xFFU));
    }

    static void appendLe32(Bytes& out, std::uint32_t value) {
        out.push_back(static_cast<Byte>(value & 0xFFU));
        out.push_back(static_cast<Byte>((value >> 8U) & 0xFFU));
        out.push_back(static_cast<Byte>((value >> 16U) & 0xFFU));
        out.push_back(static_cast<Byte>((value >> 24U) & 0xFFU));
    }

    static Bytes audioSpecificConfig(const AdtsConfig& config) {
        const std::uint32_t objectType = std::max<std::uint32_t>(1, config.profile + 1U);
        const std::uint32_t samplingIndex = config.samplingIndex & 0x0FU;
        const std::uint32_t channelConfig = config.channelConfig & 0x0FU;
        return Bytes{
            static_cast<Byte>((objectType << 3U) | (samplingIndex >> 1U)),
            static_cast<Byte>(((samplingIndex & 0x01U) << 7U) | (channelConfig << 3U)),
        };
    }

    static Bytes heAacUserData(const AdtsConfig& config, std::uint32_t payloadType) {
        Bytes out;
        out.reserve(12 + 2);
        appendLe16(out, static_cast<std::uint16_t>(payloadType));
        appendLe16(out, 0x00FEU);
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe32(out, 0);
        const auto asc = audioSpecificConfig(config);
        out.insert(out.end(), asc.begin(), asc.end());
        return out;
    }

    bool tryInitializeAttempt(const AdtsConfig& config,
                              const WAVEFORMATEX& outputFormat,
                              const InputAttempt& attempt) {
        HRESULT hr = CoCreateInstance(
            CLSID_CMSAACDecMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&_decoder));
        if (failed(hr, _log, "CoCreateInstance(CMSAACDecMFT)")) {
            return false;
        }

        ComPtr<IMFMediaType> inputType;
        hr = MFCreateMediaType(&inputType);
        if (failed(hr, _log, "MFCreateMediaType(AAC input)")) {
            return false;
        }
        inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        inputType->SetGUID(MF_MT_SUBTYPE, attempt.subtype);
        inputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, _sampleRate);
        inputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, _channels);
        inputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        inputType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
        inputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 0);
        inputType->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, attempt.payloadType);
        inputType->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0xFE);

        Bytes userData;
        if (attempt.userDataKind == UserDataKind::HeAac) {
            userData = heAacUserData(config, attempt.payloadType);
        } else if (attempt.userDataKind == UserDataKind::AscOnly) {
            userData = audioSpecificConfig(config);
        }
        if (!userData.empty()) {
            inputType->SetBlob(MF_MT_USER_DATA,
                               userData.data(),
                               static_cast<UINT32>(userData.size()));
        }

        std::ostringstream inputLog;
        inputLog << "AAC decoder trying input mode=" << attempt.name
                 << " sampleRate=" << _sampleRate << " channels=" << _channels
                 << " payloadType=" << attempt.payloadType
                 << " userDataBytes=" << userData.size()
                 << " feed=" << (attempt.feedFullAdtsFrames ? "full-adts" : "raw-aac");
        logLine(_log, inputLog.str());

        hr = _decoder->SetInputType(0, inputType.Get(), 0);
        if (FAILED(hr)) {
            logLine(_log,
                    "AAC decoder SetInputType rejected mode=" + std::string(attempt.name) +
                        ": " + hresultToString(hr));
            return false;
        }
        _inputModeName = attempt.name;
        _feedFullAdtsFrames = attempt.feedFullAdtsFrames;
        if (!selectOutputType(outputFormat)) {
            return false;
        }
        std::ostringstream out;
        out << "renderer init: AAC decoder ready mode=" << _inputModeName
            << " input=" << _sampleRate << "Hz/" << _channels
            << "ch output=" << describePcmFormat(_outputFormat)
            << " feed=" << (_feedFullAdtsFrames ? "full-adts" : "raw-aac");
        logLine(_log, out.str());
        return true;
    }

    bool selectOutputType(const WAVEFORMATEX& outputFormat) {
        std::vector<PcmFormat> candidates;
        PcmFormat mixFormat;
        if (pcmFormatFromWaveFormat(outputFormat, mixFormat)) {
            candidates.push_back(mixFormat);
            PcmFormat decodedLikeMix = mixFormat;
            decodedLikeMix.sampleRate = _sampleRate;
            decodedLikeMix.channels = _channels;
            decodedLikeMix.blockAlign =
                decodedLikeMix.channels * (decodedLikeMix.bitsPerSample / 8U);
            if (decodedLikeMix.blockAlign != 0) {
                candidates.push_back(decodedLikeMix);
            }
        }
        candidates.push_back(PcmFormat{_sampleRate, _channels, 16, _channels * 2U, false});
        candidates.push_back(PcmFormat{_sampleRate, _channels, 32, _channels * 4U, true});

        std::vector<PcmFormat> uniqueCandidates;
        for (const auto& candidate : candidates) {
            if (candidate.sampleRate == 0 || candidate.channels == 0 ||
                candidate.bitsPerSample == 0 || candidate.blockAlign == 0) {
                continue;
            }
            const auto duplicate =
                std::find_if(uniqueCandidates.begin(),
                             uniqueCandidates.end(),
                             [&candidate](const PcmFormat& existing) {
                                 return samePcmFormat(candidate, existing);
                             });
            if (duplicate == uniqueCandidates.end()) {
                uniqueCandidates.push_back(candidate);
            }
        }

        for (const auto& candidate : uniqueCandidates) {
            ComPtr<IMFMediaType> outputType;
            HRESULT hr = MFCreateMediaType(&outputType);
            if (failed(hr, _log, "MFCreateMediaType(AAC output)")) {
                return false;
            }
            outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            outputType->SetGUID(MF_MT_SUBTYPE,
                                candidate.floatingPoint ? MFAudioFormat_Float
                                                        : MFAudioFormat_PCM);
            outputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, candidate.sampleRate);
            outputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, candidate.channels);
            outputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, candidate.bitsPerSample);
            outputType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, candidate.blockAlign);
            outputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                                  candidate.sampleRate * candidate.blockAlign);
            hr = _decoder->SetOutputType(0, outputType.Get(), 0);
            if (SUCCEEDED(hr)) {
                _outputFormat = candidate;
                return true;
            }
            logLine(_log,
                    "AAC decoder SetOutputType rejected output=" +
                        describePcmFormat(candidate) + ": " + hresultToString(hr));
        }
        return false;
    }

    template <typename Callback> void drainOutput(Callback&& onPcm) {
        MFT_OUTPUT_STREAM_INFO streamInfo = {};
        _decoder->GetOutputStreamInfo(0, &streamInfo);
        while (true) {
            ComPtr<IMFSample> outputSample;
            HRESULT hr = MFCreateSample(&outputSample);
            if (failed(hr, _log, "MFCreateSample(AAC output)")) {
                return;
            }
            ComPtr<IMFMediaBuffer> outputBuffer;
            hr = MFCreateMemoryBuffer(streamInfo.cbSize == 0 ? 256 * 1024 : streamInfo.cbSize,
                                      &outputBuffer);
            if (failed(hr, _log, "MFCreateMemoryBuffer(AAC output)")) {
                return;
            }
            outputSample->AddBuffer(outputBuffer.Get());

            MFT_OUTPUT_DATA_BUFFER output = {};
            output.dwStreamID = 0;
            output.pSample = outputSample.Get();
            DWORD status = 0;
            hr = _decoder->ProcessOutput(0, 1, &output, &status);
            if (output.pEvents != nullptr) {
                output.pEvents->Release();
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
                return;
            }
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                logLine(_log, "AAC decoder stream change; continuing with negotiated output");
                continue;
            }
            if (FAILED(hr)) {
                logLine(_log, "AAC decoder ProcessOutput failed: " + hresultToString(hr));
                return;
            }

            ComPtr<IMFMediaBuffer> contiguous;
            hr = outputSample->ConvertToContiguousBuffer(&contiguous);
            if (failed(hr, _log, "AAC output ConvertToContiguousBuffer")) {
                return;
            }
            Byte* data = nullptr;
            DWORD maxLength = 0;
            DWORD currentLength = 0;
            hr = contiguous->Lock(&data, &maxLength, &currentLength);
            if (failed(hr, _log, "AAC output buffer Lock")) {
                return;
            }
            onPcm(data, currentLength, _outputFormat);
            contiguous->Unlock();
        }
    }

    LogFn _log;
    ComPtr<IMFTransform> _decoder;
    bool _streamingStarted = false;
    std::uint32_t _sampleRate = 0;
    std::uint32_t _channels = 0;
    std::uint32_t _samplingIndex = 0;
    std::uint32_t _profile = 0;
    bool _feedFullAdtsFrames = false;
    std::string _inputModeName = "none";
    PcmFormat _outputFormat;
};
