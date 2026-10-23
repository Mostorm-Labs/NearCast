#include "media/gstreamer/presentation/AudioDiagnosticCapture.h"

#include <windows.h>
#include <sddl.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace nearcast::media::gstreamer::presentation {
namespace {
std::mutex registryMutex;
std::weak_ptr<AudioDiagnosticCapture> processCapture;
std::filesystem::path processCaptureRoot;
std::uint64_t NowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::string Quote(const std::string& value)
{
    std::string result = "\"";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') { result += '\\'; result += static_cast<char>(c); }
        else if (c >= 32 && c < 127) result += static_cast<char>(c);
        else result += '?';
    }
    return result + '"';
}
void CreatePrivateDirectory(const std::filesystem::path& path)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        throw std::runtime_error("audio capture token unavailable");
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<std::uint8_t> storage(size);
    const bool ok = GetTokenInformation(token, TokenUser, storage.data(), size, &size) != FALSE;
    CloseHandle(token);
    LPWSTR sid = nullptr;
    if (!ok || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid, &sid))
        throw std::runtime_error("audio capture ACL unavailable");
    const auto sddl = std::wstring(L"D:P(A;;FA;;;SY)(A;;FA;;;") + sid + L")";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                              &descriptor, nullptr))
        throw std::runtime_error("audio capture ACL invalid");
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    const bool created = CreateDirectoryW(path.c_str(), &attributes) != FALSE;
    LocalFree(descriptor);
    if (!created) throw std::runtime_error("audio capture directory exists or cannot be created");
}
std::wstring Environment(const wchar_t* name)
{
    const auto size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) return {};
    std::wstring value(size, L'\0');
    SetLastError(ERROR_SUCCESS);
    const auto used = GetEnvironmentVariableW(name, value.data(), size);
    // A present empty Win32 value needs one code unit but copies zero
    // characters successfully. PowerShell/.NET may retain it when clearing.
    if (!used && size == 1 && GetLastError() == ERROR_SUCCESS) return {};
    if (!used || used >= size) throw std::runtime_error("audio capture environment changed");
    value.resize(used); return value;
}
}

struct AudioDiagnosticCapture::Impl
{
    struct Block { AudioCaptureRecord record; std::vector<std::uint8_t> bytes; };
    struct Slot { std::atomic<std::uint64_t> sequence{0}; Block block; };
    AudioCaptureOptions options;
    std::filesystem::path directory;
    std::ofstream records, pcm;
    std::mutex waitMutex, stopMutex;
    std::condition_variable wake;
    std::unique_ptr<Slot[]> queue;
    std::thread writer;
    // Bounded sequence-number queue. Producers never acquire a mutex or wait
    // for the file writer. A publication is fenced before Stop can finish.
    std::atomic<unsigned> reason{0}; // active/stopped/time/bytes/I/O
    std::atomic<std::uint64_t> enqueue{0}, inFlight{0}, queuedBytes{0}, admittedBytes{0};
    std::uint64_t dequeue = 0;
    std::atomic<std::uint64_t> rejected{0};
    std::atomic<std::uint64_t> rejectedInvalid{0}, rejectedBytes{0}, rejectedSlots{0}, rejectedException{0};
    std::uint64_t start = NowNs(), deadline = 0, writtenBytes = 0, writtenBlocks = 0;
    bool ioFailed = false;

    void Close(unsigned value) { unsigned expected = 0; reason.compare_exchange_strong(expected, value); wake.notify_one(); }
    static bool Reserve(std::atomic<std::uint64_t>& value, std::uint64_t amount, std::uint64_t maximum)
    {
        auto previous = value.load(std::memory_order_relaxed);
        for (unsigned n = 0; n < 128; ++n) {
            if (amount > maximum - previous) return false;
            if (value.compare_exchange_weak(previous, previous + amount, std::memory_order_relaxed)) return true;
        }
        return false;
    }
    Slot* Claim(std::uint64_t& position)
    {
        position = enqueue.load(std::memory_order_relaxed);
        for (unsigned n = 0; n < 128; ++n) {
            auto& slot = queue[position % options.queueBlocks];
            const auto sequence = slot.sequence.load(std::memory_order_acquire);
            const auto difference = static_cast<std::int64_t>(sequence) - static_cast<std::int64_t>(position);
            if (difference == 0) {
                if (enqueue.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) return &slot;
            } else if (difference < 0) return nullptr;
            else position = enqueue.load(std::memory_order_relaxed);
        }
        return nullptr;
    }
    bool Pop(Block& block)
    {
        auto& slot = queue[dequeue % options.queueBlocks];
        if (slot.sequence.load(std::memory_order_acquire) != dequeue + 1) return false;
        block = std::move(slot.block);
        slot.sequence.store(dequeue + options.queueBlocks, std::memory_order_release); ++dequeue;
        queuedBytes.fetch_sub(block.bytes.size(), std::memory_order_relaxed); return true;
    }

    void Run()
    {
        for (;;) {
            Block block;
            if (NowNs() >= deadline) Close(2);
            if (!Pop(block)) {
                // Recheck the head after observing no publishers: a producer
                // may have published between our first Pop and this acquire.
                if (reason.load() && inFlight.load() == 0) { if (!Pop(block)) break; }
                else {
                    std::unique_lock<std::mutex> lock(waitMutex);
                    wake.wait_for(lock, std::chrono::milliseconds(5)); continue;
                }
            }
            if (ioFailed) { ++rejected; continue; }
            const auto& r = block.record;
            if (!block.bytes.empty()) pcm.write(reinterpret_cast<const char*>(block.bytes.data()), block.bytes.size());
            records << "{\"stage\":" << Quote(r.stage) << ",\"format\":" << Quote(r.format)
                << ",\"layout\":" << Quote(r.layout) << ",\"detail\":" << Quote(r.detail)
                << ",\"pipelineId\":" << Quote(r.pipelineId) << ",\"presentationClockEpoch\":" << r.presentationClockEpoch
                << ",\"hostNs\":" << r.hostNs << ",\"pipelineEpoch\":" << r.pipelineEpoch
                << ",\"branchId\":" << r.branchId << ",\"sessionGeneration\":" << r.sessionGeneration
                << ",\"trackGeneration\":" << r.trackGeneration << ",\"branchGeneration\":" << r.branchGeneration
                << ",\"pts\":" << r.pts << ",\"dts\":" << r.dts << ",\"duration\":" << r.duration
                << ",\"runningTime\":" << r.runningTime << ",\"segmentRevision\":" << r.segmentRevision
                << ",\"rate\":" << r.rate << ",\"channels\":" << r.channels << ",\"frames\":" << r.frames
                << ",\"flags\":" << r.flags << ",\"deviceFrame\":" << r.deviceFrame
                << ",\"inputFrames\":" << r.inputFrames << ",\"outputFrames\":" << r.outputFrames
                << ",\"skipped\":" << (r.skipped ? "true" : "false")
                << ",\"appsrcBuffers\":" << r.appsrcBuffers << ",\"appsrcBytes\":" << r.appsrcBytes
                << ",\"appsrcTime\":" << r.appsrcTime << ",\"queueBuffers\":" << r.queueBuffers
                << ",\"queueBytes\":" << r.queueBytes << ",\"queueTime\":" << r.queueTime
                << ",\"ingressBuffers\":" << r.ingressBuffers << ",\"ingressBytes\":" << r.ingressBytes
                << ",\"ingressWouldBlock\":" << r.ingressWouldBlock
                << ",\"pcmOffset\":" << writtenBytes << ",\"pcmBytes\":" << block.bytes.size() << "}\n";
            if (!pcm || !records) {
                ioFailed = true; reason = 4; ++rejected; continue;
            }
            writtenBytes += block.bytes.size(); ++writtenBlocks;
        }
        pcm.flush(); records.flush();
        if (!pcm || !records) { ioFailed = true; reason = 4; }
        static const char* reasons[] = {"active", "stopped", "time-limit", "byte-limit", "io-failure"};
        std::ofstream summary(directory / "summary.json", std::ios::binary);
        summary << "{\"schemaVersion\":1,\"reason\":" << Quote(reasons[reason.load()])
            << ",\"closed\":true,\"ioFailed\":" << (ioFailed ? "true" : "false")
            << ",\"startHostNs\":" << start << ",\"endHostNs\":" << NowNs()
            << ",\"writtenBlocks\":" << writtenBlocks << ",\"writtenPcmBytes\":" << writtenBytes
            << ",\"rejectedBlocks\":" << rejected.load()
            << ",\"rejectedInvalid\":" << rejectedInvalid.load() << ",\"rejectedQueueBytes\":" << rejectedBytes.load()
            << ",\"rejectedQueueSlots\":" << rejectedSlots.load() << ",\"rejectedException\":" << rejectedException.load() << "}\n";
    }
};

AudioDiagnosticCapture::AudioDiagnosticCapture(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AudioDiagnosticCapture::~AudioDiagnosticCapture() { Stop(); }

std::shared_ptr<AudioDiagnosticCapture> AudioDiagnosticCapture::Create(const AudioCaptureOptions& options,
                                                                     const std::string& label)
{
    if (!options.directory.is_absolute() || !options.seconds || options.seconds > 120 ||
        options.maxBytes < 4096 || options.maxBytes > 512ULL * 1024 * 1024 ||
        options.queueBlocks < 2 || options.queueBlocks > 1024 || options.queueBytes < 4096 ||
        options.queueBytes > 16U * 1024 * 1024)
        throw std::invalid_argument("invalid bounded audio capture options");
    if (label.empty() || label.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos)
        throw std::invalid_argument("invalid capture label");
    auto impl = std::make_unique<Impl>(); impl->options = options;
    impl->queue = std::make_unique<Impl::Slot[]>(options.queueBlocks);
    for (std::size_t n = 0; n < options.queueBlocks; ++n) impl->queue[n].sequence = n;
    std::filesystem::create_directories(options.directory);
    impl->directory = options.directory / (label + "-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(impl->start));
    CreatePrivateDirectory(impl->directory);
    impl->deadline = impl->start + options.seconds * 1'000'000'000ULL;
    impl->records.open(impl->directory / "records.jsonl", std::ios::binary);
    impl->pcm.open(impl->directory / "audio.pcm", std::ios::binary);
    if (!impl->records || !impl->pcm) throw std::runtime_error("audio capture output unavailable");
    // A killed process leaves this marker without summary.json: never call that a complete capture.
    std::ofstream(impl->directory / "capture.json") << "{\"schemaVersion\":1,\"seconds\":" << options.seconds
        << ",\"maxBytes\":" << options.maxBytes << ",\"scope\":\"local-product-audio\",\"sensitivePcm\":true}\n";
    auto result = std::shared_ptr<AudioDiagnosticCapture>(new AudioDiagnosticCapture(std::move(impl)));
    result->impl_->writer = std::thread([p = result->impl_.get()] { p->Run(); });
    return result;
}
std::shared_ptr<AudioDiagnosticCapture> AudioDiagnosticCapture::FromEnvironment(const std::string& label)
{
    const auto directory = Environment(L"NEARCAST_AUDIO_CAPTURE_DIR");
    if (directory.empty()) return {};
    AudioCaptureOptions options; options.directory = directory;
    const auto seconds = Environment(L"NEARCAST_AUDIO_CAPTURE_SECONDS");
    if (!seconds.empty()) {
        if (seconds.find_first_not_of(L"0123456789") != std::wstring::npos || seconds.size() > 3)
            throw std::invalid_argument("invalid capture seconds");
        options.seconds = static_cast<std::uint32_t>(std::stoul(seconds));
    }
    std::lock_guard<std::mutex> lock(registryMutex);
    // One budget and wall-clock deadline for the shared product graph and its
    // WebRTC decoder helpers. Rebuilding/rejoining must not rearm the capture.
    if (processCaptureRoot == options.directory) if (auto existing = processCapture.lock()) return existing;
    auto result = Create(options, label);
    processCaptureRoot = options.directory; processCapture = result;
    return result;
}
bool AudioDiagnosticCapture::Active() const noexcept { return impl_->reason.load() == 0; }
const std::filesystem::path& AudioDiagnosticCapture::Directory() const noexcept { return impl_->directory; }
bool AudioDiagnosticCapture::Record(AudioCaptureRecord record, const std::uint8_t* bytes, std::size_t size) noexcept
{
    if (!Active()) return false;
    ++impl_->inFlight;
    struct Admission {
        Impl& impl; std::uint64_t cost = 0, memory = 0; bool published = false;
        ~Admission() {
            if (!published) { impl.admittedBytes.fetch_sub(cost); impl.queuedBytes.fetch_sub(memory); }
            --impl.inFlight; impl.wake.notify_one();
        }
    } admission{*impl_};
    try {
        if (!Active()) return false;
        if (size > 256U * 1024 || (size && !bytes) || record.stage.size() > 64 ||
            record.format.size() > 32 || record.layout.size() > 16 || record.detail.size() > 512 || record.pipelineId.size() > 64) {
            ++impl_->rejected; ++impl_->rejectedInvalid; return false;
        }
        if (NowNs() >= impl_->deadline) {
            impl_->Close(2); return false;
        }
        // Include a conservative metadata allowance so zero-byte events are bounded too.
        const auto cost = size + 4096;
        if (!Impl::Reserve(impl_->admittedBytes, cost, impl_->options.maxBytes)) {
            impl_->Close(3); return false;
        }
        admission.cost = cost;
        if (!Impl::Reserve(impl_->queuedBytes, size, impl_->options.queueBytes)) {
            ++impl_->rejected; ++impl_->rejectedBytes; return false;
        }
        admission.memory = size;
        if (!record.hostNs) record.hostNs = NowNs();
        Impl::Block block; block.record = std::move(record);
        if (size) block.bytes.assign(bytes, bytes + size);
        std::uint64_t position = 0; auto* slot = impl_->Claim(position);
        if (!slot) { ++impl_->rejected; ++impl_->rejectedSlots; return false; }
        slot->block = std::move(block);
        slot->sequence.store(position + 1, std::memory_order_release); admission.published = true;
        return true;
    } catch (...) { ++impl_->rejected; ++impl_->rejectedException; return false; }
}
void AudioDiagnosticCapture::Stop()
{
    std::lock_guard<std::mutex> join(impl_->stopMutex);
    impl_->Close(1);
    if (impl_->writer.joinable()) impl_->writer.join();
}
} // namespace nearcast::media::gstreamer::presentation
