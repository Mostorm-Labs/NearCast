#include "media/gstreamer/GStreamerAudioCaps.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

namespace nearcast::media::gstreamer {
namespace {

constexpr std::uint32_t kLegacySampleRate = 48000;
constexpr std::uint32_t kLegacyChannels = 1;
constexpr std::uint32_t kMaxSupportedSampleRate = 384000;
constexpr std::uint32_t kMaxSupportedChannels = 16;

std::string asciiLower(std::string_view value)
{
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return result;
}

std::string printableValue(std::string_view value)
{
    return value.empty() ? "<empty>" : std::string(value);
}

AudioInputCapsSpec reject(std::string reason)
{
    AudioInputCapsSpec result;
    result.failureReason = std::move(reason);
    return result;
}

} // namespace

AudioInputCapsSpec ResolveAudioInputCaps(const EncodedMediaDescriptor& descriptor)
{
    if (descriptor.kind != EncodedMediaKind::Audio) {
        return reject("audio-descriptor-kind-not-audio");
    }

    const auto codec = asciiLower(descriptor.codec);
    if (codec != "aac") {
        return reject("unsupported-audio-codec:" + printableValue(descriptor.codec));
    }

    const auto transport = asciiLower(descriptor.transportFormat);
    std::string streamFormat;
    if (transport.empty() || transport == "adts") {
        streamFormat = "adts";
    } else if (transport == "loas") {
        streamFormat = "loas";
    } else if (transport == "raw") {
        // A raw MPEG-4 AAC stream requires AudioSpecificConfig/codec_data.
        // EncodedMediaDescriptor intentionally has no such field today, so
        // accepting it would make decoder negotiation depend on guesswork.
        return reject("aac-raw-requires-codec-data");
    } else {
        return reject(
            "unsupported-aac-transport:" + printableValue(descriptor.transportFormat));
    }

    const auto sampleRate = descriptor.sampleRate == 0
        ? kLegacySampleRate
        : descriptor.sampleRate;
    const auto channels = descriptor.channels == 0
        ? kLegacyChannels
        : descriptor.channels;
    if (sampleRate > kMaxSupportedSampleRate) {
        return reject("unsupported-audio-sample-rate:" + std::to_string(sampleRate));
    }
    if (channels > kMaxSupportedChannels) {
        return reject("unsupported-audio-channels:" + std::to_string(channels));
    }

    AudioInputCapsSpec result;
    result.supported = true;
    result.mediaType = "audio/mpeg";
    result.mpegVersion = 4;
    result.streamFormat = std::move(streamFormat);
    result.sampleRate = sampleRate;
    result.channels = channels;
    return result;
}

} // namespace nearcast::media::gstreamer
