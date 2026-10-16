#include "media/gstreamer/GStreamerAudioCaps.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

using nearcast::media::EncodedMediaDescriptor;
using nearcast::media::EncodedMediaKind;
using nearcast::media::gstreamer::ResolveAudioInputCaps;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

EncodedMediaDescriptor audioDescriptor()
{
    EncodedMediaDescriptor descriptor;
    descriptor.kind = EncodedMediaKind::Audio;
    descriptor.codec = "aac";
    descriptor.transportFormat = "adts";
    descriptor.sampleRate = 48000;
    descriptor.channels = 1;
    return descriptor;
}

void testAdtsUsesDescriptorValues()
{
    auto descriptor = audioDescriptor();
    descriptor.sampleRate = 44100;
    descriptor.channels = 2;
    const auto caps = ResolveAudioInputCaps(descriptor);
    require(caps.supported, "ADTS AAC should be supported");
    require(caps.mediaType == "audio/mpeg", "AAC media type should be audio/mpeg");
    require(caps.mpegVersion == 4, "AAC MPEG version should be 4");
    require(caps.streamFormat == "adts", "ADTS transport should be explicit in caps");
    require(caps.sampleRate == 44100, "descriptor sample rate should be preserved");
    require(caps.channels == 2, "descriptor channels should be preserved");
}

void testLegacyDefaultsRemainAdts48kMono()
{
    auto descriptor = audioDescriptor();
    descriptor.transportFormat.clear();
    descriptor.sampleRate = 0;
    descriptor.channels = 0;
    const auto caps = ResolveAudioInputCaps(descriptor);
    require(caps.supported, "legacy descriptor should retain the established defaults");
    require(caps.streamFormat == "adts", "empty legacy transport should mean ADTS");
    require(caps.sampleRate == 48000, "legacy sample rate should default to 48 kHz");
    require(caps.channels == 1, "legacy channel count should default to mono");
}

void testLoasIsExplicitlySupported()
{
    auto descriptor = audioDescriptor();
    descriptor.codec = "AAC";
    descriptor.transportFormat = "LOAS";
    const auto caps = ResolveAudioInputCaps(descriptor);
    require(caps.supported, "LOAS AAC should be supported");
    require(caps.streamFormat == "loas", "LOAS caps value should be normalized");
}

void testRawRequiresCodecData()
{
    auto descriptor = audioDescriptor();
    descriptor.transportFormat = "raw";
    const auto caps = ResolveAudioInputCaps(descriptor);
    require(!caps.supported, "raw AAC without codec_data must be rejected");
    require(caps.failureReason == "aac-raw-requires-codec-data",
            "raw AAC rejection should explain the missing contract field");
}

void testUnsupportedContractsAreRejected()
{
    auto descriptor = audioDescriptor();
    descriptor.codec = "pcm";
    require(!ResolveAudioInputCaps(descriptor).supported, "non-AAC codec must be rejected");

    descriptor = audioDescriptor();
    descriptor.codec.clear();
    require(!ResolveAudioInputCaps(descriptor).supported,
            "missing codec must not be guessed from an audio stream kind");

    descriptor = audioDescriptor();
    descriptor.transportFormat = "latm";
    require(!ResolveAudioInputCaps(descriptor).supported,
            "LATM without an explicit LOAS transport must be rejected");

    descriptor = audioDescriptor();
    descriptor.sampleRate = 384001;
    require(!ResolveAudioInputCaps(descriptor).supported,
            "sample rates outside NearCast's supported range must be rejected");

    descriptor = audioDescriptor();
    descriptor.channels = 17;
    require(!ResolveAudioInputCaps(descriptor).supported,
            "channel counts outside NearCast's supported range must be rejected");

    descriptor = audioDescriptor();
    descriptor.kind = EncodedMediaKind::Video;
    require(!ResolveAudioInputCaps(descriptor).supported,
            "a video descriptor must not be accepted as audio caps");
}

} // namespace

int main()
{
    auto pcm = audioDescriptor();
    pcm.codec = "pcm"; pcm.transportFormat = "s16le";
    pcm.sampleRate = 44100; pcm.channels = 2;
    const auto pcmCaps = ResolveAudioInputCaps(pcm);
    require(pcmCaps.supported && pcmCaps.mediaType == "audio/x-raw" &&
            pcmCaps.sampleRate == 44100 && pcmCaps.channels == 2,
            "explicit negotiated AirPlay PCM must enter shared audio without an AAC decoder");
    auto eld = audioDescriptor(); eld.transportFormat = "raw";
    eld.sampleRate = 44100; eld.channels = 2; eld.codecData = {0xf8,0xe8,0x50,0x00};
    const auto eldCaps = ResolveAudioInputCaps(eld);
    require(eldCaps.supported && eldCaps.streamFormat == "raw" && eldCaps.codecData == eld.codecData,
            "explicit AAC-ELD config is retained rather than relabeled ADTS");
    auto alac = eld; alac.codec = "alac"; alac.codecData.assign(36, 0);
    require(ResolveAudioInputCaps(alac).supported && ResolveAudioInputCaps(alac).mediaType == "audio/x-alac",
            "explicit ALAC cookie selects ALAC rather than AAC");
    alac.codecData.clear(); require(!ResolveAudioInputCaps(alac), "ALAC without config fails closed");
    testAdtsUsesDescriptorValues();
    testLegacyDefaultsRemainAdts48kMono();
    testLoasIsExplicitlySupported();
    testRawRequiresCodecData();
    testUnsupportedContractsAreRejected();
    std::cout << "gstreamer audio caps tests passed\n";
    return 0;
}
