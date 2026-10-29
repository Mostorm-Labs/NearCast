#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace nearcast::media::gstreamer::presentation {

// Private, local diagnostic data. Never sent over the control plane.
struct AudioCaptureRecord
{
    std::string stage, format, layout = "interleaved", detail, pipelineId;
    std::uint64_t presentationClockEpoch = 0;
    std::uint64_t hostNs = 0, pipelineEpoch = 0, branchId = 0;
    std::uint64_t sessionGeneration = 0, trackGeneration = 0, branchGeneration = 0;
    std::uint64_t pts = UINT64_MAX, dts = UINT64_MAX, duration = UINT64_MAX;
    std::uint64_t runningTime = UINT64_MAX, segmentRevision = 0;
    std::uint64_t frames = 0, deviceFrame = UINT64_MAX;
    std::uint64_t appsrcBuffers = 0, appsrcBytes = 0, appsrcTime = 0;
    std::uint64_t queueBuffers = 0, queueBytes = 0, queueTime = 0;
    std::uint64_t ingressBuffers = 0, ingressBytes = 0, ingressWouldBlock = 0;
    std::int64_t inputFrames = 0, outputFrames = 0;
    std::uint32_t rate = 0, channels = 0, flags = 0;
    bool skipped = false;
};

struct AudioCaptureOptions
{
    std::filesystem::path directory;
    std::uint32_t seconds = 60; // wall-clock limit, including idle
    std::uint64_t maxBytes = 256U * 1024U * 1024U;
    std::size_t queueBytes = 8U * 1024U * 1024U;
    std::size_t queueBlocks = 512;
};

class AudioDiagnosticCapture
{
  public:
    static std::shared_ptr<AudioDiagnosticCapture> FromEnvironment(const std::string& label);
    static std::shared_ptr<AudioDiagnosticCapture> Create(const AudioCaptureOptions& options,
                                                         const std::string& label);
    ~AudioDiagnosticCapture();
    // Nonblocking admission. No disk I/O on a media or graph thread.
    bool Record(AudioCaptureRecord record, const std::uint8_t* bytes = nullptr,
                std::size_t size = 0) noexcept;
    bool Active() const noexcept;
    void Stop();
    const std::filesystem::path& Directory() const noexcept;

  private:
    struct Impl;
    explicit AudioDiagnosticCapture(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::media::gstreamer::presentation
