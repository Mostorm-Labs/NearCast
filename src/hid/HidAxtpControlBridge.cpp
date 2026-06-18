#include "hid/HidAxtpControlBridge.h"

#include <exception>
#include <string>
#include <string_view>
#include <utility>

namespace hid {
namespace {

axtp::Bytes BytesFromString(std::string_view text)
{
    return axtp::Bytes(text.begin(), text.end());
}

nlohmann::json JsonFromBytesOrObject(const axtp::Bytes& bytes)
{
    if (bytes.empty()) {
        return nlohmann::json::object();
    }
    try {
        auto parsed = nlohmann::json::parse(std::string(bytes.begin(), bytes.end()));
        return parsed.is_object() ? parsed : nlohmann::json::object();
    } catch (const std::exception&) {
        return nlohmann::json::object();
    }
}

HidAxtpControlResult NotSupportedResult()
{
    return {axtp::ErrorCode::NotSupported, nlohmann::json::object()};
}

axtp::RpcResponseData MakeResponse(const HidAxtpControlResult& result)
{
    axtp::RpcResponseData response;
    response.encoding = axtp::RpcEncoding::Json;
    response.overrideEncoding = true;
    response.statusCode = result.status;
    response.overrideStatus = true;
    if (!result.body.is_null()) {
        response.body = BytesFromString(result.body.dump());
    }
    return response;
}

void RegisterHandler(
    axtp::BasicBroker<>& broker,
    axtp::MethodId id,
    const char* name,
    HidAxtpControlCallbacks callbacks)
{
    broker.registerRawMethod(static_cast<std::uint16_t>(id),
        [id, name, callbacks = std::move(callbacks)](
            const axtp::RpcContext&,
            const axtp::RpcRequestView& request) {
            const auto params = JsonFromBytesOrObject(request.body);
            HidAxtpControlResult result;
            switch (id) {
            case axtp::MethodId::VideoOpenStream:
                result = callbacks.openStream
                    ? callbacks.openStream(axtp::mediahost::MediaKind::Video, params)
                    : NotSupportedResult();
                break;
            case axtp::MethodId::AudioOpenStream:
                result = callbacks.openStream
                    ? callbacks.openStream(axtp::mediahost::MediaKind::Audio, params)
                    : NotSupportedResult();
                break;
            case axtp::MethodId::VideoCloseStream:
                result = callbacks.closeStream
                    ? callbacks.closeStream(axtp::mediahost::MediaKind::Video, params)
                    : NotSupportedResult();
                break;
            case axtp::MethodId::AudioCloseStream:
                result = callbacks.closeStream
                    ? callbacks.closeStream(axtp::mediahost::MediaKind::Audio, params)
                    : NotSupportedResult();
                break;
            case axtp::MethodId::VideoRequestKeyFrame:
                result = callbacks.requestKeyFrame ? callbacks.requestKeyFrame(params) : NotSupportedResult();
                break;
            default:
                result = callbacks.forwardRpc
                    ? callbacks.forwardRpc(static_cast<std::uint16_t>(id), name, params)
                    : NotSupportedResult();
                break;
            }
            return MakeResponse(result);
        });
}

} // namespace

void RegisterHidAxtpControlMethods(
    axtp::BasicBroker<>& broker,
    HidAxtpControlCallbacks callbacks)
{
    RegisterHandler(broker, axtp::MethodId::DeviceGetInfo, "device.getInfo", callbacks);
    RegisterHandler(broker, axtp::MethodId::VideoOpenStream, "video.openStream", callbacks);
    RegisterHandler(broker, axtp::MethodId::AudioOpenStream, "audio.openStream", callbacks);
    RegisterHandler(broker, axtp::MethodId::VideoCloseStream, "video.closeStream", callbacks);
    RegisterHandler(broker, axtp::MethodId::AudioCloseStream, "audio.closeStream", callbacks);
    RegisterHandler(broker, axtp::MethodId::VideoGetStreamState, "video.getStreamState", callbacks);
    RegisterHandler(broker, axtp::MethodId::AudioGetStreamState, "audio.getStreamState", callbacks);
    RegisterHandler(broker, axtp::MethodId::VideoGetStreamCapabilities, "video.getStreamCapabilities", callbacks);
    RegisterHandler(broker, axtp::MethodId::AudioGetStreamCapabilities, "audio.getStreamCapabilities", callbacks);
    RegisterHandler(broker, axtp::MethodId::VideoRequestKeyFrame, "video.requestKeyFrame", std::move(callbacks));
}

} // namespace hid
