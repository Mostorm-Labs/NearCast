#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
#include <dxgi1_4.h>
#include <gst/gst.h>
#include <windows.h>

#include <algorithm>
#include <memory>
#endif

namespace nearcast::media::gstreamer::presentation {

std::optional<std::uint32_t> ParseUnifiedPresentationCapacity(std::string_view value)
{
    if (value.empty() || value == "1") {
        return 1;
    }
    if (value == "2") {
        return 2;
    }
    if (value == "4") {
        return 4;
    }
    if (value == "9") {
        return 9;
    }
    if (value == "16") {
        return 16;
    }
    return std::nullopt;
}

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
namespace {

bool hasFactory(const char* name)
{
    GstElementFactory* factory = gst_element_factory_find(name);
    if (factory == nullptr) {
        return false;
    }
    gst_object_unref(factory);
    return true;
}

bool factoryHasProperty(const char* factoryName, const char* property)
{
    GstElement* element = gst_element_factory_make(factoryName, nullptr);
    if (element == nullptr) {
        return false;
    }
    const bool result =
        g_object_class_find_property(G_OBJECT_GET_CLASS(element), property) != nullptr;
    gst_object_unref(element);
    return result;
}

bool factoryEnumPropertySupports(const char* factoryName, const char* property, const char* nick)
{
    GstElement* element = gst_element_factory_make(factoryName, nullptr);
    if (element == nullptr)
        return false;
    auto* spec = g_object_class_find_property(G_OBJECT_GET_CLASS(element), property);
    bool supported = false;
    if (spec != nullptr && G_TYPE_IS_ENUM(G_PARAM_SPEC_VALUE_TYPE(spec))) {
        auto* values = G_ENUM_CLASS(g_type_class_ref(G_PARAM_SPEC_VALUE_TYPE(spec)));
        if (values != nullptr) {
            for (guint index = 0; index < values->n_values; ++index) {
                if (values->values[index].value_nick != nullptr &&
                    std::string(values->values[index].value_nick) == nick) {
                    supported = true;
                    break;
                }
            }
            g_type_class_unref(values);
        }
    }
    gst_object_unref(element);
    return supported;
}

bool compositorSupportsD3D11Memory()
{
    GstElementFactory* factory = gst_element_factory_find("d3d11compositor");
    if (factory == nullptr) {
        return false;
    }
    bool found = false;
    const GList* templates = gst_element_factory_get_static_pad_templates(factory);
    for (const GList* item = templates; item != nullptr && !found; item = item->next) {
        const auto* padTemplate = static_cast<const GstStaticPadTemplate*>(item->data);
        if (padTemplate == nullptr || padTemplate->direction != GST_PAD_SINK) {
            continue;
        }
        GstCaps* caps = gst_static_caps_get(const_cast<GstStaticCaps*>(&padTemplate->static_caps));
        for (guint index = 0; caps != nullptr && index < gst_caps_get_size(caps); ++index) {
            const GstCapsFeatures* features = gst_caps_get_features(caps, index);
            if (features != nullptr && gst_caps_features_contains(features, "memory:D3D11Memory")) {
                found = true;
                break;
            }
        }
        if (caps != nullptr) {
            gst_caps_unref(caps);
        }
    }
    gst_object_unref(factory);
    return found;
}

std::string wideToUtf8(const wchar_t* value)
{
    if (value == nullptr || *value == L'\0') {
        return {};
    }
    const int sourceLength = static_cast<int>(wcslen(value));
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, value, sourceLength, nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(length), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, value, sourceLength, result.data(), length, nullptr,
                            nullptr) != length) {
        return {};
    }
    return result;
}

D3D11DomainIdentity probeAdapter()
{
    D3D11DomainIdentity result;
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        return result;
    }
    IDXGIAdapter1* adapter = nullptr;
    if (SUCCEEDED(factory->EnumAdapters1(0, &adapter))) {
        DXGI_ADAPTER_DESC1 description{};
        if (SUCCEEDED(adapter->GetDesc1(&description))) {
            result.adapterName = wideToUtf8(description.Description);
            result.adapterLuid = (static_cast<std::uint64_t>(
                                      static_cast<std::uint32_t>(description.AdapterLuid.HighPart))
                                  << 32U) |
                                 static_cast<std::uint32_t>(description.AdapterLuid.LowPart);
            result.adapterIndex = 0;
            result.available = !result.adapterName.empty() && result.adapterLuid != 0;
        }
        IDXGIAdapter3* adapter3 = nullptr;
        if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3),
                                              reinterpret_cast<void**>(&adapter3)))) {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (SUCCEEDED(
                    adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                result.memoryBudgetBytes = info.Budget;
            }
            adapter3->Release();
        }
        adapter->Release();
    }
    factory->Release();
    return result;
}

} // namespace
#endif

UnifiedPresentationCapabilities ProbeUnifiedPresentationCapabilities()
{
    UnifiedPresentationCapabilities result;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    if (!gst_is_initialized()) {
        result.availability = FoundationAvailability::RuntimeUnavailable;
        result.unavailableReason = "gstreamer-runtime-not-initialized";
        return result;
    }
    guint major = 0, minor = 0, micro = 0, nano = 0;
    gst_version(&major, &minor, &micro, &nano);
    result.gstreamerVersionAtLeast124 = major > 1 || (major == 1 && minor >= 24);
    result.appsrcAvailable = hasFactory("appsrc");
    result.queueAvailable = hasFactory("queue");
    result.d3d11CompositorAvailable = hasFactory("d3d11compositor");
    result.d3d11CompositorIgnoreInactivePads =
        factoryHasProperty("d3d11compositor", "ignore-inactive-pads");
    result.d3d11CompositorAdapterSelectable = factoryHasProperty("d3d11compositor", "adapter");
    result.d3d11MemoryCompositionAvailable = compositorSupportsD3D11Memory();
    result.d3d11VideoSinkAvailable = hasFactory("d3d11videosink");
    result.d3d11VideoSinkAdapterSelectable = factoryHasProperty("d3d11videosink", "adapter");
    result.audioMixerAvailable = hasFactory("audiomixer");
    result.audioMixerIgnoreInactivePads = factoryHasProperty("audiomixer", "ignore-inactive-pads");
    for (const char* candidate : {"wasapi2sink", "wasapisink"}) {
        if (hasFactory(candidate) && factoryHasProperty(candidate, "sync") &&
            factoryHasProperty(candidate, "provide-clock") &&
            factoryEnumPropertySupports(candidate, "slave-method", "none") &&
            factoryEnumPropertySupports(candidate, "slave-method", "resample")) {
            result.audioSinkFactory = candidate;
            break;
        }
    }
    result.d3d11Domain = probeAdapter();
    result.unifiedPresentationAvailable =
        result.gstreamerVersionAtLeast124 && result.appsrcAvailable && result.queueAvailable &&
        result.d3d11CompositorAvailable && result.d3d11CompositorIgnoreInactivePads &&
        result.d3d11CompositorAdapterSelectable && result.d3d11MemoryCompositionAvailable &&
        result.d3d11VideoSinkAvailable && result.d3d11VideoSinkAdapterSelectable &&
        result.audioMixerAvailable && result.audioMixerIgnoreInactivePads &&
        !result.audioSinkFactory.empty() && result.d3d11Domain.available;
    result.availability = result.unifiedPresentationAvailable
                              ? FoundationAvailability::Available
                              : FoundationAvailability::CapabilityUnavailable;
    if (!result.unifiedPresentationAvailable) {
        result.unavailableReason = "required-unified-presentation-capability-unavailable";
    }
#else
    result.availability = FoundationAvailability::BuildDisabled;
    result.unavailableReason = "optional-gstreamer-runtime-disabled-at-build-time";
#endif
    return result;
}

VideoInputDomainDecision
EvaluateVideoInputDomain(const UnifiedPresentationCapabilities& capabilities,
                         const VideoInputDomain& input)
{
    if (!capabilities.unifiedPresentationAvailable || !capabilities.d3d11Domain.available) {
        return VideoInputDomainDecision::CapabilityUnavailable;
    }
    if (!input.d3d11Memory) {
        return VideoInputDomainDecision::ExplicitSystemMemoryFallbackRequired;
    }
    return input.adapterLuid == capabilities.d3d11Domain.adapterLuid
               ? VideoInputDomainDecision::AcceptedSelectedD3D11Domain
               : VideoInputDomainDecision::RejectedCrossAdapter;
}

} // namespace nearcast::media::gstreamer::presentation
