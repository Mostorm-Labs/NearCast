#include "media/render/win32/MediaRenderHost.h"
#include "media/gstreamer/GStreamerAvBackend.h"
#include "WindowIconTheme.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <windowsx.h>

#include <audioclient.h>
#include <codecapi.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_4.h>
#include <gdiplus.h>
#include <ksmedia.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <deque>
#include <functional>
#include <iomanip>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <vector>

namespace nearcast::media {

using Byte = EncodedMediaByte;
using Bytes = EncodedMediaBytes;
using LogFn = EncodedMediaLogFn;
using MediaKind = EncodedMediaKind;
using MediaStreamInfo = EncodedMediaDescriptor;
using StreamPayload = EncodedMediaChunk;

namespace {

std::string toHexU32(std::uint32_t value)
{
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex
        << std::setw(8) << std::setfill('0') << value;
    return out.str();
}

#include "media/render/win32/common/media_render_common.inc"
#include "media/render/win32/ui/overlay_controls.inc"
#include "media/render/win32/video/h264_bitstream.inc"
#include "media/render/win32/audio/adts_parser.inc"
#include "media/render/win32/video/d3d_h264_renderer.inc"
#include "media/render/win32/audio/wasapi_aac_renderer.inc"

} // namespace
} // namespace nearcast::media

namespace nearcast::media {

#include "media/render/win32/audio/nearcast_audio_renderer.inc"
#include "media/render/win32/video/nearcast_video_renderer.inc"
#include "media/render/win32/common/media_render_host_impl.inc"

} // namespace nearcast::media
