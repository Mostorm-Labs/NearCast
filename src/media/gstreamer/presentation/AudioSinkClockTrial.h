#pragma once

#include <gst/audio/gstaudiobasesink.h>
#include <cstring>

namespace nearcast::media::gstreamer::presentation {

// Preserve output PCM by default. The prior RESAMPLE policy remains an explicit
// local A/B option; shared clock ownership and sink scheduling stay fixed.
inline bool ConfigureAudioSinkClockTrial(GstElement* sink)
{
    const char* trial = g_getenv("NEARCAST_AUDIO_CLOCK_TRIAL");
    auto method = GST_AUDIO_BASE_SINK_SLAVE_NONE;
    if (trial != nullptr && *trial != '\0') {
        if (std::strcmp(trial, "none") == 0) {
            method = GST_AUDIO_BASE_SINK_SLAVE_NONE;
        } else if (std::strcmp(trial, "resample") == 0) {
            method = GST_AUDIO_BASE_SINK_SLAVE_RESAMPLE;
        } else {
            return false; // A misspelled override must not silently use the default.
        }
    }
    g_object_set(sink, "sync", TRUE, "provide-clock", FALSE,
                 "slave-method", method, nullptr);
    return true;
}

} // namespace nearcast::media::gstreamer::presentation
