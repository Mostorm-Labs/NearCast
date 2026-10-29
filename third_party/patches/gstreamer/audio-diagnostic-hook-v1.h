/* Private opt-in diagnostic extension, not an upstream GStreamer API.
 * Applied only to an isolated 1.28.4 diagnostic library. No exported symbols,
 * class layout, timing, buffering, or sample conversion changes.
 * qdata remains attached until the ringbuffer dies; callback data must outlive
 * all rendering calls. A stopped recorder must silently reject late calls. */
#ifndef GST_AUDIO_DIAGNOSTIC_HOOK_V1_H
#define GST_AUDIO_DIAGNOSTIC_HOOK_V1_H
#include <gst/audio/gstaudioringbuffer.h>
#define GST_AUDIO_DIAGNOSTIC_KEY "gst-audio-diagnostic-hook-v1"
#define GST_AUDIO_DIAGNOSTIC_ABI 0x41443101U
typedef struct {
  guint abi;
  void (*record) (GstAudioRingBuffer *ring, const gchar *stage,
      const guint8 *bytes, gsize size, guint64 frame,
      gint input_frames, gint output_frames, gboolean skipped, gpointer user);
  gpointer user;
} GstAudioDiagnosticHookV1;
#endif
