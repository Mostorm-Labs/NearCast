#pragma once

#include <gst/audio/gstaudiobasesink.h>
#include <cstring>

namespace nearcast::media::gstreamer::presentation {

// Explicit local A/B diagnostic only. Keep the product clock and scheduling
// policy fixed; do not make an unqualified clock-drift workaround the default.
inline bool ConfigureAudioSinkClockTrial(GstElement* sink)
{
    const char* trial = g_getenv("NEARCAST_AUDIO_CLOCK_TRIAL");
    auto method = GST_AUDIO_BASE_SINK_SLAVE_RESAMPLE;
    if (trial != nullptr && *trial != '\0') {
        if (std::strcmp(trial, "none") == 0) {
            method = GST_AUDIO_BASE_SINK_SLAVE_NONE;
        } else if (std::strcmp(trial, "resample") != 0) {
            return false; // A misspelled trial must not silently run the baseline.
        }
    }
    g_object_set(sink, "sync", TRUE, "provide-clock", FALSE,
                 "slave-method", method, nullptr);
    return true;
}

} // namespace nearcast::media::gstreamer::presentation
