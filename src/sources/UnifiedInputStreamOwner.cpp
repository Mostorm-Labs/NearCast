#include "sources/UnifiedInputStreamOwner.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace nearcast::sources {
namespace {

std::atomic<std::uint64_t> nextCommand{1};

std::uint16_t normalize(double value)
{
    if (!std::isfinite(value)) return 0;
    value = std::clamp(value, 0.0, 1.0);
    return static_cast<std::uint16_t>(std::lround(value * 65535.0));
}

} // namespace

UnifiedInputProducerAdapter::UnifiedInputProducerAdapter(axent::input::InputStreamProducer& producer)
    : producer_(producer) {}

const axent::input::StreamCapability& UnifiedInputProducerAdapter::Capability() const noexcept { return producer_.capability(); }
axent::input::StreamOpenResult UnifiedInputProducerAdapter::Open(const axent::input::StreamOpenRequest& request) { return producer_.open(request); }
axent::input::StreamResult UnifiedInputProducerAdapter::Send(const axent::input::Packet& packet, std::string* reason) { return producer_.send(packet, reason); }
axent::input::StreamResult UnifiedInputProducerAdapter::Close(std::string reason) { return producer_.close(std::move(reason)); }
axent::input::StreamRouteSnapshot UnifiedInputProducerAdapter::Snapshot() const { return producer_.snapshot(); }

UnifiedInputStreamOwner::UnifiedInputStreamOwner(UnifiedInputProducer& producer)
    : producer_(producer)
{
}

std::optional<UnifiedInputSource> UnifiedInputStreamOwner::SourceFromCapability(
    const axent::input::StreamCapability& capability,
    std::uint64_t physicalGeneration)
{
    if (!physicalGeneration || !capability.route_ready ||
        capability.authenticated_session.empty() ||
        capability.source_binding_id.empty() || capability.format != axent::input::format() ||
        !( (capability.limits.allow_touch && capability.limits.max_contacts &&
            std::find(capability.input_types.begin(),capability.input_types.end(),axent::input::Type::Touch)!=capability.input_types.end()) ||
           (capability.limits.allow_mouse && capability.limits.max_data_bytes>=12 &&
            std::find(capability.input_types.begin(),capability.input_types.end(),axent::input::Type::Mouse)!=capability.input_types.end())) ||
        capability.limits.max_data_bytes < 8 || capability.limits.max_data_bytes > 4096 ||
        capability.max_frame_bytes < 64 || capability.max_frame_bytes > 65549) {
        return std::nullopt;
    }
    return UnifiedInputSource{capability, physicalGeneration};
}

bool UnifiedInputStreamOwner::Bind(UnifiedInputBinding binding)
{
    const auto route = producer_.Snapshot().state;
    if (route == axent::input::StreamState::Active || route == axent::input::StreamState::Closing ||
        route == axent::input::StreamState::Blocked) return false;
    if (binding.authenticatedSession.empty() || binding.sourceBindingId.empty() || binding.runtimeInstanceId.empty() ||
        binding.target.session.id.empty() || !binding.target.session.generation ||
        !binding.target.bindingGeneration || !binding.target.lifecycleGeneration ||
        (state_ != UnifiedInputState::Unbound && state_ != UnifiedInputState::Paused)) {
        return false;
    }
    binding_ = std::move(binding);
    bound_ = true;
    diagnosticReason_.clear();
    maxContacts_ = 0;
    if (state_ == UnifiedInputState::Unbound) state_ = UnifiedInputState::Preparing;
    return true;
}

bool UnifiedInputStreamOwner::Open()
{
    if (!bound_ || (state_ != UnifiedInputState::Preparing && state_ != UnifiedInputState::Paused &&
        state_ != UnifiedInputState::Faulted)) return false;
    axent::input::StreamOpenRequest request;
    request.authenticated_session = binding_.authenticatedSession;
    request.source_binding_id = binding_.sourceBindingId;
    request.target = {binding_.runtimeInstanceId, binding_.target.session.id, binding_.target.session.generation,
                      binding_.target.slotId, binding_.target.bindingGeneration,
                      binding_.target.lifecycleGeneration};
    request.command_id = "nearcast-input-open-" + std::to_string(nextCommand.fetch_add(1));
    request.input_types=mode_==ui::TouchbackInputMode::TouchToMouse?std::vector<axent::input::Type>{axent::input::Type::Mouse}:std::vector<axent::input::Type>{axent::input::Type::Touch,axent::input::Type::Mouse};
    request.limits.allow_touch=mode_!=ui::TouchbackInputMode::TouchToMouse;
    request.limits.allow_continuous_wheel=false;
    request.limits.modifier_mask=0;
    request.limits.max_contacts = 32;
    const auto result = producer_.Open(request);
    if (!result.accepted()) {
        diagnosticReason_ = result.reason.empty() ? "INPUT_OPEN_REJECTED" : result.reason;
        state_ = producer_.Snapshot().state == axent::input::StreamState::Blocked
            ? UnifiedInputState::Blocked : UnifiedInputState::Faulted;
        return false;
    }
    if(mode_==ui::TouchbackInputMode::TouchToMouse&&(!result.limits.allow_mouse||result.limits.allow_touch||(result.limits.buttons_mask&3)!=3||!result.limits.allow_detent_wheel||result.limits.max_data_bytes<22)){
        const bool released=Close("input_mode_unsupported");
        if(released){state_=UnifiedInputState::Faulted;diagnosticReason_="INPUT_MODE_UNSUPPORTED";}return false;
    }
    diagnosticReason_.clear();
    maxContacts_ = result.limits.max_contacts;limits_=result.limits;mouseActive_=false;mouse_={};
    nextSequence_ = 1;
    contacts_.clear();
    resumedAtUs_ = lastTimeUs_ = 0;
    windowPaused_ = false;
    state_ = UnifiedInputState::Active;
    return true;
}

bool UnifiedInputStreamOwner::Enable(ui::TouchbackInputMode mode) {
    const auto& cap=producer_.Capability();
    if(mode==ui::TouchbackInputMode::TouchToMouse&&
        (std::find(cap.input_types.begin(),cap.input_types.end(),axent::input::Type::Mouse)==cap.input_types.end()||
         !cap.limits.allow_mouse||(cap.limits.buttons_mask&3)!=3||!cap.limits.allow_detent_wheel||cap.limits.max_data_bytes<22)){
        if(state_==UnifiedInputState::Preparing||state_==UnifiedInputState::Paused||state_==UnifiedInputState::Faulted){state_=UnifiedInputState::Faulted;diagnosticReason_="INPUT_MODE_UNSUPPORTED";}
        return false;
    }
    mode_=mode;return Open();
}

bool UnifiedInputStreamOwner::Send(const nearcast::ui::PresentationTouchSample& sample)
{
    if (state_ != UnifiedInputState::Active || !bound_ || !(sample.target == binding_.target) ||
        sample.timeUs < resumedAtUs_) return false;
    const auto reject = [&] {
        state_ = UnifiedInputState::Blocked;
        diagnosticReason_ = "INVALID_INPUT_SAMPLE";
        return false;
    };
    if(sample.inputType!=axent::input::Type::Touch&&sample.inputType!=axent::input::Type::Mouse)return reject();
    if(sample.inputType==axent::input::Type::Touch&&(sample.contacts.empty()||!limits_.allow_touch))return reject();
    if(sample.inputType==axent::input::Type::Mouse&&(!sample.contacts.empty()||!limits_.allow_mouse))return reject();
    axent::input::Packet packet;
    packet.sample.type=sample.inputType;packet.sample.mouse=sample.mouse;
    packet.sample.contacts.reserve(sample.contacts.size());
    for (const auto& contact : sample.contacts) {
        if (!(contact.target == binding_.target) || !std::isfinite(contact.x) || !std::isfinite(contact.y) ||
            contact.x < 0 || contact.x > 1 || contact.y < 0 || contact.y > 1 ||
            static_cast<unsigned>(contact.phase) > static_cast<unsigned>(ui::PresentationTouchPhase::Cancel))
            return reject();
        const auto phase = contact.phase == nearcast::ui::PresentationTouchPhase::Down
            ? axent::input::TouchPhase::Down
            : contact.phase == nearcast::ui::PresentationTouchPhase::Up
                ? axent::input::TouchPhase::Up
                : contact.phase == nearcast::ui::PresentationTouchPhase::Cancel
                    ? axent::input::TouchPhase::Cancel : axent::input::TouchPhase::Move;
        packet.sample.contacts.push_back({contact.contactId, phase, normalize(contact.x), normalize(contact.y)});
    }
    packet.sample_time_us = sample.timeUs;
    packet.sequence = nextSequence_;
    std::string reason;
    if (producer_.Send(packet, &reason) != axent::input::StreamResult::Accepted) {
        diagnosticReason_ = reason.empty() ? "INPUT_SAMPLE_REJECTED" : reason;
        state_ = UnifiedInputState::Blocked;
        return false;
    }
    if(sample.inputType==axent::input::Type::Mouse){mouseActive_=sample.mouse.kind!=axent::input::MouseKind::Cancel;mouse_=sample.mouse;}
    ++nextSequence_;
    lastTimeUs_ = sample.timeUs;
    for (const auto& contact : packet.sample.contacts) {
        if (contact.phase == axent::input::TouchPhase::Up || contact.phase == axent::input::TouchPhase::Cancel)
            contacts_.erase(contact.id);
        else contacts_[contact.id] = contact;
    }
    return true;
}

bool UnifiedInputStreamOwner::SetWindowActive(bool active, std::uint64_t timeUs)
{
    if (active) {
        if (state_ != UnifiedInputState::Paused || !windowPaused_ ||
            producer_.Snapshot().state != axent::input::StreamState::Active) return false;
        resumedAtUs_ = std::max(timeUs, lastTimeUs_);
        windowPaused_ = false;
        state_ = UnifiedInputState::Active;
        diagnosticReason_.clear();
        return true;
    }
    if (state_ != UnifiedInputState::Active) return false;
    if (!contacts_.empty()) {
        ui::PresentationTouchSample cancel;
        cancel.target = binding_.target;
        cancel.timeUs = std::max(timeUs, lastTimeUs_);
        for (const auto& entry : contacts_)
            cancel.contacts.push_back({binding_.target, ui::PresentationTouchPhase::Cancel, entry.first,
                                      entry.second.x / 65535.0, entry.second.y / 65535.0});
        if (!Send(cancel)) return false;
    }
    if(mouseActive_){
        ui::PresentationTouchSample cancel;cancel.target=binding_.target;cancel.timeUs=std::max(timeUs,lastTimeUs_);
        cancel.inputType=axent::input::Type::Mouse;cancel.mouse.kind=axent::input::MouseKind::Cancel;
        if(!Send(cancel))return false;
    }
    windowPaused_ = true;
    state_ = UnifiedInputState::Paused;
    diagnosticReason_ = "INPUT_WINDOW_INACTIVE";
    return true;
}

bool UnifiedInputStreamOwner::Close(std::string reason)
{
    if (!bound_) return false;
    state_ = UnifiedInputState::Closing;
    const auto result = producer_.Close(std::move(reason));
    if (result == axent::input::StreamResult::Accepted || result == axent::input::StreamResult::Closed) {
        state_ = UnifiedInputState::Paused;
        windowPaused_ = false;
        contacts_.clear();mouseActive_=false;mouse_={};
        diagnosticReason_.clear();
        return true;
    }
    state_ = UnifiedInputState::Blocked;
    diagnosticReason_ = "INPUT_CLEANUP_PENDING";
    return false;
}

bool UnifiedInputStreamOwner::Pause(std::string reason)
{
    if (state_ == UnifiedInputState::Preparing || state_ == UnifiedInputState::Faulted) {
        if (producer_.Snapshot().state == axent::input::StreamState::Blocked) return Close(std::move(reason));
        state_ = UnifiedInputState::Paused;
        return true;
    }
    if (state_ == UnifiedInputState::Blocked) return Close(std::move(reason));
    if (state_ != UnifiedInputState::Active && !(state_ == UnifiedInputState::Paused && windowPaused_)) return false;
    return Close(std::move(reason));
}

bool UnifiedInputStreamOwner::Resume()
{
    if (state_ != UnifiedInputState::Paused) return false;
    if (windowPaused_) return false; // Use timestamped SetWindowActive for capture re-arming.
    state_ = UnifiedInputState::Preparing;
    return Open();
}

bool UnifiedInputStreamOwner::Retire()
{
    const auto route = producer_.Snapshot().state;
    if ((route == axent::input::StreamState::Active || route == axent::input::StreamState::Blocked) &&
        !Close("retired")) return false;
    if (state_ == UnifiedInputState::Closing || state_ == UnifiedInputState::Blocked) return false;
    bound_ = false;
    binding_ = {};
    state_ = UnifiedInputState::Retired;
    return true;
}

UnifiedInputState UnifiedInputStreamOwner::State() const noexcept { return state_; }

UnifiedInputSnapshot UnifiedInputStreamOwner::Snapshot() const
{
    const auto route = producer_.Snapshot();
    UnifiedInputSnapshot result;
    result.state = state_;
    if ((state_ == UnifiedInputState::Active || (state_ == UnifiedInputState::Paused && windowPaused_)) &&
        route.state != axent::input::StreamState::Active) result.state = UnifiedInputState::Blocked;
    result.streamId = route.handle.stream_id;
    result.generation = route.handle.generation;
    result.forwardedFrames = route.forwarded_frames;
    result.nativeReleaseAttempts = route.native_release_attempts;
    result.nativeReleaseConfirmed = route.native_release_confirmed;
    result.maxContacts = maxContacts_;result.limits=limits_;
    if(limits_.allow_touch)result.inputTypes.push_back("touch");
    if(limits_.allow_mouse)result.inputTypes.push_back("mouse");
    result.diagnosticReason = diagnosticReason_.empty() ? route.last_reason : diagnosticReason_;
    return result;
}

} // namespace nearcast::sources
