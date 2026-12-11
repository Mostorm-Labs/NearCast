#include "sources/UnifiedHidReceiverHost.h"
#include "sources/AxentInputProducer.h"
#include "sources/Na20TouchbackPolicy.h"
#include <algorithm>
#include <chrono>
#include <set>
#include <tuple>
#include <objbase.h>

namespace nearcast::sources {
namespace {
constexpr auto castInfoTimeout = std::chrono::milliseconds(500);

std::string ReadNa20FirmwareVersion(const axent::ControlResult& result)
{
    if (result.status != axent::ControlStatus::Ok) return {};
    const auto state = result.body.find("state");
    const auto& info = state != result.body.end() && state->is_object() ? *state : result.body;
    const auto readVersion = [](const nlohmann::json& object, const char* field) -> std::string {
        const auto value = object.find(field);
        if (value == object.end() || !value->is_string()) return {};
        const auto& version = value->get_ref<const std::string&>();
        return ParseTouchbackFirmwareVersion(version) ? version : std::string{};
    };
    if (auto version = readVersion(info, "firmwareVersion"); !version.empty()) return version;
    const auto software = info.find("software");
    if (software == info.end() || !software->is_object()) return {};
    const auto components = software->find("components");
    if (components == software->end() || !components->is_array()) return {};
    for (const auto& component : *components) {
        const auto id = component.find("id");
        if (id != component.end() && (*id == "firmware" || *id == "na20" || *id == "na20-firmware")) {
            if (auto version = readVersion(component, "version"); !version.empty()) return version;
        }
    }
    return {};
}

std::optional<Nt10SourceInfo> ReadNt10SourceInfo(const axent::ControlResult& result)
{
    if (result.status != axent::ControlStatus::Ok) return {};
    const auto state = result.body.find("state");
    if (state == result.body.end()) return {};
    const auto children = state->find("children");
    if (children == state->end() || !children->is_array()) return {};
    for (const auto& child : *children) {
        const auto id = child.find("childId");
        if (id == child.end() || *id != "tail") continue;
        const auto type = child.find("type");
        if (type != child.end() && *type != "tail") continue;
        const auto online = child.find("online");
        if (online != child.end() && *online != true) continue;
        const auto stringField = [&child](const char* key) {
            const auto field = child.find(key);
            return field != child.end() && field->is_string() ? field->get<std::string>() : std::string{};
        };
        Nt10SourceInfo info{stringField("firmwareVersion"), stringField("model"), stringField("usbHostOs")};
        if (!info.firmwareVersion.empty() || !info.model.empty() || !info.usbHostOs.empty()) return info;
    }
    return {};
}
}

UnifiedHidReceiverOptions DefaultUnifiedHidReceiverOptions(bool synthetic) {
    UnifiedHidReceiverOptions o;
    o.host.enable_mock_adapter = false;
    o.host.enable_axtp_adapter = !synthetic;
    o.host.axtp = axent::AxtpAdapter::na20_defaults();
    o.host.axtp.audio_sample_rate = 48000;
    o.host.axtp.audio_channels = 1;
    o.host.axtp.video_codec_preferences = {axent::MediaCodec::H265};
    o.host.axtp.video_open_codec_override = axent::MediaCodec::H264;
    o.host.axtp.video_decode_codec_override = axent::MediaCodec::H265;
    o.host.axtp.session_probe_mode = axent::SessionProbeMode::Auto;
    o.host.axtp.requested_heartbeat_interval_ms = 5000;
    o.host.axtp.session_health_probe_interval_ms = 5000;
    o.host.axtp.session_health_probe_timeout_ms = 500;
    o.host.axtp.session_health_failure_threshold = 3;
    o.assumeNa20Touchback = !synthetic;
    return o;
}
struct UnifiedHidReceiverHost::Impl {
    std::shared_ptr<Runtime> runtime;
    UnifiedHidReceiverOptions options;
    axent::AxentHost host;
    AxentDeviceInventory inventory{std::filesystem::path{}};
    std::unique_ptr<HidReceiverProvider> provider;
    struct CastInfoQuery {
        std::uint64_t castGeneration = 0;
        axent::ControlOperationPtr na20Operation, nt10Operation;
        bool na20Requested = false;
        Na20CastSourceInfo sourceInfo;

        std::string Platform() const {
            return sourceInfo.nt10 ? NormalizeNa20UsbHostOs(sourceInfo.nt10->usbHostOs) : std::string{};
        }
        void CollectTailInfo(std::chrono::milliseconds wait = {}) {
            if (!nt10Operation) return;
            const auto result = wait.count() ? nt10Operation->wait_for(wait) : nt10Operation->try_result();
            if (!result) return;
            nt10Operation.reset();
            if (auto info = ReadNt10SourceInfo(*result)) {
                if (!sourceInfo.nt10) sourceInfo.nt10.emplace();
                auto& saved = *sourceInfo.nt10;
                if (!info->firmwareVersion.empty()) saved.firmwareVersion = std::move(info->firmwareVersion);
                if (!info->model.empty()) saved.model = std::move(info->model);
                if (!info->usbHostOs.empty()) saved.usbHostOs = std::move(info->usbHostOs);
            }
        }
        void Cancel() const {
            if (na20Operation) na20Operation->cancel();
            if (nt10Operation) nt10Operation->cancel();
        }
    };
    std::map<std::string, CastInfoQuery> castInfoQueries;
    struct InputRoute {
        presentation::PresentationControlTarget target;
        axent::input::SourceDescriptor source;
        std::unique_ptr<AxentInputProducer> producer;
        std::unique_ptr<UnifiedInputStreamOwner> owner;
    };
    std::map<std::string, InputRoute> inputRoutes;
    struct DefaultSource {
        std::string targetKey;
        media::gstreamer::presentation::PresentationBranchHandle video;
        axent::input::SourceDescriptor source;
        bool retiring = false;
    };
    std::map<std::string, DefaultSource> defaultSources;
    static bool SameSource(const axent::input::SourceDescriptor& a, const axent::input::SourceDescriptor& b)
    {
        const auto limits = [](const auto& v) {
            return std::make_tuple(v.max_data_bytes, v.max_contacts, v.allow_touch, v.allow_mouse,
                v.buttons_mask, v.modifier_mask, v.allow_chords, v.allow_detent_wheel, v.allow_continuous_wheel);
        };
        const auto& x = a.capability; const auto& y = b.capability;
        return a.physical_generation == b.physical_generation && x.format == y.format &&
            x.input_types == y.input_types && x.max_frame_bytes == y.max_frame_bytes &&
            x.authenticated_session == y.authenticated_session && x.source_binding_id == y.source_binding_id &&
            x.route_ready == y.route_ready && limits(x.limits) == limits(y.limits);
    }
    Impl(std::shared_ptr<Runtime> r, UnifiedHidReceiverOptions o)
        : runtime(std::move(r)), options(std::move(o)) {}

    static std::string Key(const presentation::PresentationControlTarget& target)
    {
        return target.session.id + ":" + std::to_string(target.session.generation) + ":" +
            std::to_string(target.slotId) + ":" + std::to_string(target.bindingGeneration) + ":" +
            std::to_string(target.lifecycleGeneration);
    }
    bool IsNa20Projection(const HidReceiverProjectionSnapshot& projection) const
    {
        const auto found = inventory.contexts().find(projection.inventoryKey);
        if (found == inventory.contexts().end()) return false;
        const auto& device = found->second;
        return device.online && device.eligible && !device.ambiguous &&
            device.snapshot.id == projection.deviceId && IsNa20DesktopInputDevice(device.snapshot);
    }
    axent::ControlOperationPtr QueryTail(const std::string& sessionId)
    {
        axent::ControlCallOptions options;
        options.timeout = castInfoTimeout;
        return host.call_async(sessionId, "device.getChildInfo", {{"target", "tail"}}, options);
    }
    CastInfoQuery& TrackCastInfo(const HidReceiverProjectionSnapshot& projection)
    {
        auto& query = castInfoQueries[projection.axentSessionId];
        if (query.castGeneration == projection.videoCastGeneration) return query;
        query.Cancel();
        query = {};
        query.castGeneration = projection.videoCastGeneration;
        const auto& version = inventory.contexts().at(projection.inventoryKey).snapshot.identity.firmware_version;
        if (ParseTouchbackFirmwareVersion(version)) query.sourceInfo.firmwareVersion = version;
        query.nt10Operation = QueryTail(projection.axentSessionId);
        return query;
    }
    void ReconcileCastInfoQueries(const HidReceiverProviderSnapshot& snapshot)
    {
        std::set<std::string> current;
        axent::ControlCallOptions callOptions;
        callOptions.timeout = castInfoTimeout;
        for (const auto& projection : snapshot.projections) {
            if (!projection.videoCastGeneration || !IsNa20Projection(projection)) continue;
            current.insert(projection.axentSessionId);
            auto& query = TrackCastInfo(projection);
            query.CollectTailInfo();
            // Send the platform query first. Both optional queries share the HID control lane.
            if (!query.nt10Operation && !query.na20Requested && query.sourceInfo.firmwareVersion.empty()) {
                query.na20Requested = true;
                query.na20Operation = host.call_async(projection.axentSessionId, "device.getInfo",
                                                     {{"includeCapabilitySummary", false}}, callOptions);
            }
            if (query.na20Operation) {
                if (const auto result = query.na20Operation->try_result()) {
                    query.sourceInfo.firmwareVersion = ReadNa20FirmwareVersion(*result);
                    query.na20Operation.reset();
                }
            }
        }
        for (auto it = castInfoQueries.begin(); it != castInfoQueries.end();) {
            if (current.count(it->first)) { ++it; continue; }
            it->second.Cancel();
            it = castInfoQueries.erase(it);
        }
    }
    const Na20CastSourceInfo* CastInfoFor(const HidReceiverProjectionSnapshot& projection) const
    {
        const auto found = castInfoQueries.find(projection.axentSessionId);
        if (found != castInfoQueries.end() && found->second.castGeneration == projection.videoCastGeneration)
            return &found->second.sourceInfo;
        return nullptr;
    }
    std::optional<presentation::PresentationControlTarget> TargetFor(
        const HidReceiverProjectionSnapshot& projection) const
    {
        const auto state = runtime->Snapshot();
        for (const auto& slot : state.slots) {
            if (!slot.occupant || *slot.occupant != projection.presentationSession) continue;
            return presentation::PresentationControlTarget{
                *slot.occupant, slot.slotId, slot.bindingGeneration, state.lifecycleGeneration};
        }
        return {};
    }
    void ReconcileDefaultSources(const HidReceiverProviderSnapshot& snapshot)
    {
        if (!options.assumeNa20Touchback) return;
        std::set<std::string> retained;
        for (const auto& projection : snapshot.projections) {
            const auto target = TargetFor(projection);
            const auto state = runtime->SessionSnapshot(projection.presentationSession);
            if (!target || !state || !state->model.videoTrackOpen || !state->videoBranchHandle ||
                state->semantic.receiverState != presentation::ReceiverSessionState::MediaActive ||
                state->semantic.eligibility != presentation::PresentationEligibility::Presented) continue;
            const auto generation = host.input_session_generation(projection.axentSessionId);
            if (!generation) continue;
            const auto key = Key(*target);
            auto existing = defaultSources.find(projection.axentSessionId);
            const auto advertised = host.input_source(projection.axentSessionId);
            // A real device report takes precedence over the compatibility policy.
            if (advertised && (existing == defaultSources.end() ||
                advertised->capability.source_binding_id != existing->second.source.capability.source_binding_id)) continue;
            retained.insert(projection.axentSessionId);
            if (existing != defaultSources.end()) {
                if (!existing->second.retiring && existing->second.targetKey == key && existing->second.video == *state->videoBranchHandle &&
                    existing->second.source.physical_generation == generation) continue;
                // Withdraw/close below before installing a replacement on the next poll.
                retained.erase(projection.axentSessionId);
                continue;
            }
            GUID guid{}; wchar_t text[40]{};
            if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, 40)) continue;
            std::string binding = "na20-default-";
            for (const auto c : text) { if (!c) break; binding.push_back(static_cast<char>(c)); }
            axent::input::SourceDescriptor source;
            source.physical_generation = generation;
            auto& capability = source.capability;
            capability.authenticated_session = projection.axentSessionId;
            capability.source_binding_id = std::move(binding);
            capability.route_ready = true;
            // Product compatibility assumption, not a device capability report.
            // Offer Mouse for RX gesture conversion on the desktop route.
            // The same-session open response remains authoritative.
            capability.input_types = {axent::input::Type::Mouse};
            capability.limits.allow_touch = false;
            capability.limits.allow_mouse = true;
            capability.limits.max_contacts = 0;
            capability.limits.buttons_mask = 3;
            capability.limits.modifier_mask = 0;
            capability.limits.allow_chords = false;
            capability.limits.allow_detent_wheel = true;
            capability.limits.allow_continuous_wheel = false;
            capability.limits.max_data_bytes = 4096;
            if (host.set_input_source(projection.axentSessionId, source))
                defaultSources.emplace(projection.axentSessionId, DefaultSource{key, *state->videoBranchHandle, std::move(source)});
        }
        for (auto it = defaultSources.begin(); it != defaultSources.end();) {
            if (retained.count(it->first)) { ++it; continue; }
            it->second.retiring = true;
            const auto current = host.input_source(it->first);
            if (current && current->physical_generation == it->second.source.physical_generation &&
                current->capability.source_binding_id == it->second.source.capability.source_binding_id) {
                auto withdrawn = it->second.source; withdrawn.capability.route_ready = false;
                host.set_input_source(it->first, std::move(withdrawn));
            }
            bool released = true;
            for (auto route = inputRoutes.begin(); route != inputRoutes.end();) {
                if (route->second.source.capability.authenticated_session != it->first ||
                    route->second.source.capability.source_binding_id != it->second.source.capability.source_binding_id) { ++route; continue; }
                if (!route->second.owner->Retire()) { released = false; ++route; }
                else route = inputRoutes.erase(route);
            }
            if (released) it = defaultSources.erase(it);
            else ++it;
        }
    }
    void ReconcileInputs(const HidReceiverProviderSnapshot& snapshot)
    {
        ReconcileDefaultSources(snapshot);
        std::set<std::string> current;
        for (const auto& projection : snapshot.projections) {
            const auto target = TargetFor(projection);
            if (!target) continue;
            const auto source = host.input_source(projection.axentSessionId);
            if (!source) continue;
            auto descriptor = UnifiedInputStreamOwner::SourceFromCapability(
                source->capability, source->physical_generation);
            if (!descriptor || descriptor->capability.authenticated_session != projection.axentSessionId ||
                host.input_session_generation(projection.axentSessionId) != source->physical_generation) continue;
            const auto key = Key(*target); current.insert(key);
            auto found = inputRoutes.find(key);
            if (found != inputRoutes.end()) {
                if (found->second.owner->State() != UnifiedInputState::Retired &&
                    SameSource(found->second.source, *source))
                    continue;
                if (!found->second.owner->Retire()) continue;
                inputRoutes.erase(found);
            }
            UnifiedInputBinding binding;
            binding.target = *target;
            binding.authenticatedSession = descriptor->capability.authenticated_session;
            binding.sourceBindingId = descriptor->capability.source_binding_id;
            binding.runtimeInstanceId = options.runtimeInstanceId;
            auto producer = std::make_unique<AxentInputProducer>(host, projection.axentSessionId, *source);
            auto owner = std::make_unique<UnifiedInputStreamOwner>(*producer);
            if (owner->Bind(std::move(binding)))
                inputRoutes.emplace(key, Impl::InputRoute{*target, *source, std::move(producer), std::move(owner)});
        }
        for (auto it = inputRoutes.begin(); it != inputRoutes.end();) {
            if (current.count(it->first)) { ++it; continue; }
            if (it->second.owner->Retire()) it = inputRoutes.erase(it);
            else ++it;
        }
    }
};
UnifiedHidReceiverHost::UnifiedHidReceiverHost(std::shared_ptr<Runtime> r, UnifiedHidReceiverOptions o)
    : impl_(std::make_unique<Impl>(std::move(r), std::move(o))) {}
UnifiedHidReceiverHost::~UnifiedHidReceiverHost() { Stop(); }
bool UnifiedHidReceiverHost::Start() {
    if (impl_->provider || !impl_->runtime || !impl_->runtime->Snapshot().started) return false;
    if (!impl_->host.start(impl_->options.host)) return false;
    try {
        impl_->inventory.SetEligibleAdapter(impl_->options.eligibleAdapter);
        impl_->options.media.observeSourceRestartAfterRetire = true;
        impl_->provider = std::make_unique<HidReceiverProvider>(impl_->host, impl_->runtime, impl_->options.media);
        Poll();
        return true;
    } catch (...) { Stop(); throw; }
}
void UnifiedHidReceiverHost::Poll() {
    if (!impl_->provider) return;
    // Refresh updates AXTP discovery; its return is empty when no AXTP adapter
    // is enabled. The host registry remains the common inventory for all adapters.
    impl_->host.refresh_devices();
    impl_->inventory.Reconcile(impl_->host.discover_devices());
    std::vector<HidReceiverProjectionRequest> requests;
    for (const auto& entry : impl_->inventory.contexts()) {
        const auto& c = entry.second;
        if (!c.online || !c.eligible || c.ambiguous) continue;
        HidReceiverProjectionRequest request;
        request.inventoryKey = c.key;
        request.acquire = {"nearcast-unified-mixed", c.snapshot.id, true};
        request.receiverGeneration = std::max<std::uint64_t>(1, c.online_generation);
        requests.push_back(std::move(request));
    }
    impl_->provider->Reconcile(requests);
    const auto snapshot = impl_->provider->Snapshot();
    impl_->ReconcileInputs(snapshot);
    impl_->ReconcileCastInfoQueries(snapshot);
}
bool UnifiedHidReceiverHost::ApplyRetention(const nearcast::presentation::RetentionRequest& request) {
    if (!impl_->provider || request.action != nearcast::presentation::RetentionAction::Disconnect) return false;
    for (auto it = impl_->inputRoutes.begin(); it != impl_->inputRoutes.end();) {
        if (it->second.target.session == request.session && it->second.owner->Retire())
            it = impl_->inputRoutes.erase(it);
        else ++it;
    }
    return impl_->provider->ApplyRetentionRequest(request);
}
bool UnifiedHidReceiverHost::QuiesceCurrent(){return !impl_->provider||impl_->provider->QuiescePresentation();}
void UnifiedHidReceiverHost::Stop() {
    for (auto& entry : impl_->castInfoQueries) entry.second.Cancel();
    impl_->castInfoQueries.clear();
    for (auto& entry : impl_->inputRoutes) entry.second.owner->Retire();
    impl_->inputRoutes.clear();
    impl_->defaultSources.clear();
    if (impl_->provider) { impl_->provider->Stop(); impl_->provider.reset(); }
    if (impl_->host.running()) impl_->host.stop();
}
UnifiedHidReceiverSnapshot UnifiedHidReceiverHost::Snapshot() const {
    UnifiedHidReceiverSnapshot s;
    s.axentRunning = impl_->host.running();
    if (impl_->provider) {
        s.provider = impl_->provider->Snapshot();
        for (auto& projection : s.provider.projections) {
            if (const auto* info = impl_->CastInfoFor(projection)) {
                projection.na20FirmwareVersion = info->firmwareVersion;
                projection.nt10SourceInfo = info->nt10;
            }
        }
    }
    for (const auto& entry : impl_->inventory.contexts()) s.inventory.push_back(entry.second);
    return s;
}
axent::AxentHost* UnifiedHidReceiverHost::ControlHost() noexcept { return &impl_->host; }

bool UnifiedHidReceiverHost::SetTouchbackEnabled(
    const presentation::PresentationControlTarget& target, bool enabled,ui::TouchbackInputMode mode)
{
    const auto found = impl_->inputRoutes.find(Impl::Key(target));
    if (found == impl_->inputRoutes.end()) return !enabled;
    auto& owner = *found->second.owner;
    if (enabled) {
        if (owner.State() == UnifiedInputState::Active) return true;
        return owner.Enable(mode);
    }
    if (owner.State() == UnifiedInputState::Paused) return true;
    return owner.Pause("receiver_disabled");
}

std::optional<UnifiedInputSnapshot> UnifiedHidReceiverHost::InputSnapshot(
    const presentation::PresentationControlTarget& target) const
{
    const auto found = impl_->inputRoutes.find(Impl::Key(target));
    if(found!=impl_->inputRoutes.end()&&found->second.owner->State()!=UnifiedInputState::Retired)return found->second.owner->Snapshot();
    // Preserve blocked cleanup diagnostics across presentation replacement on
    // the same physical session. The new target must never address/send the
    // previous owner's input or report that it is merely missing a source.
    if(impl_->provider)for(const auto& projection:impl_->provider->Snapshot().projections)if(projection.presentationSession==target.session){
        for(const auto& route:impl_->inputRoutes)if(route.second.source.capability.authenticated_session==projection.axentSessionId){
            const auto previous=route.second.owner->Snapshot();
            if(previous.state==UnifiedInputState::Blocked||previous.state==UnifiedInputState::Closing){
                auto blocked=previous;blocked.state=UnifiedInputState::Blocked;blocked.streamId=0;blocked.inputTypes.clear();
                blocked.diagnosticReason="INPUT_PREVIOUS_CONTEXT_CLEANUP_PENDING";return blocked;
            }
        }
    }
    return {};
}
bool UnifiedHidReceiverHost::SupportsInputMode(const presentation::PresentationControlTarget& target,ui::TouchbackInputMode mode)const{
    const auto found=impl_->inputRoutes.find(Impl::Key(target));if(found==impl_->inputRoutes.end())return false;
    const auto& cap=found->second.source.capability;
    if(mode==ui::TouchbackInputMode::Native)return !cap.input_types.empty();
    return std::find(cap.input_types.begin(),cap.input_types.end(),axent::input::Type::Mouse)!=cap.input_types.end()&&
        cap.limits.allow_mouse&&(cap.limits.buttons_mask&3)==3&&cap.limits.allow_detent_wheel&&cap.limits.max_data_bytes>=22;
}

bool UnifiedHidReceiverHost::SendTouch(const nearcast::ui::PresentationTouchSample& sample)
{
    const auto found = impl_->inputRoutes.find(Impl::Key(sample.target));
    return found != impl_->inputRoutes.end() && found->second.owner->Send(sample);
}
std::optional<Na20CastSourceInfo> UnifiedHidReceiverHost::Na20SourceFor(const presentation::SessionKey& session) const
{
    if (impl_->provider) {
        for (const auto& projection : impl_->provider->Snapshot().projections) {
            if (projection.presentationSession != session) continue;
            if (const auto* info = impl_->CastInfoFor(projection)) return *info;
            return {};
        }
    }
    return {};
}
std::optional<std::string> UnifiedHidReceiverHost::ResolveNa20TouchbackPlatform(const presentation::SessionKey& session)
{
    if (!impl_->provider) return {};
    for (const auto& projection : impl_->provider->Snapshot().projections) {
        if (projection.presentationSession != session || !projection.videoCastGeneration ||
            !impl_->IsNa20Projection(projection)) continue;
        auto& query = impl_->TrackCastInfo(projection);
        query.CollectTailInfo();
        auto platform = query.Platform();
        if (!platform.empty() || query.sourceInfo.platformCheckedForTouchback) return platform;
        query.sourceInfo.platformCheckedForTouchback = true;
        if (!query.nt10Operation) query.nt10Operation = impl_->QueryTail(projection.axentSessionId);
        query.CollectTailInfo(castInfoTimeout);
        const auto current = impl_->provider->Snapshot();
        for (const auto& cast : current.projections) {
            if (cast.axentSessionId == projection.axentSessionId && cast.presentationSession == session &&
                cast.videoCastGeneration == projection.videoCastGeneration) return query.Platform();
        }
        return {};
    }
    return std::string{};
}
bool UnifiedHidReceiverHost::SupportsDesktopTouchback(const presentation::PresentationControlTarget& target)const{
    if(!impl_->provider)return false;
    for(const auto& projection:impl_->provider->Snapshot().projections)
        if(projection.presentationSession==target.session)return impl_->IsNa20Projection(projection);
    return false;
}
}
