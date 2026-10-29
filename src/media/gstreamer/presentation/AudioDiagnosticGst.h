#pragma once
#include "media/gstreamer/presentation/AudioDiagnosticCapture.h"
#include <gst/gst.h>

namespace nearcast::media::gstreamer::presentation {
// Probes own their immutable context until their pad/signal is destroyed.
void InstallAudioDiagnosticTap(GstPad* pad, std::shared_ptr<AudioDiagnosticCapture> capture,
                               AudioCaptureRecord identity, GstElement* appsrc = nullptr,
                               GstElement* queue = nullptr);
void InstallAudioMixerDiagnostic(GstElement* mixer, std::shared_ptr<AudioDiagnosticCapture> capture,
                                 std::uint64_t pipelineEpoch, std::string pipelineId, std::uint64_t clockEpoch);
void TagAudioDiagnosticBranch(GstPad* mixerPad, std::uint64_t branchId);
// Called at sink input, before render. False explicitly means native post-slave
// PCM is unavailable; sink-input data must never be relabeled device output.
bool AttachAudioDeviceDiagnostic(GstElement* sink, std::shared_ptr<AudioDiagnosticCapture> capture,
                                 std::uint64_t pipelineEpoch, std::string pipelineId, std::uint64_t clockEpoch);
} // namespace nearcast::media::gstreamer::presentation
