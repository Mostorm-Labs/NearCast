#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

#include "sources/UnifiedInputStreamOwner.h"
#include "ui/PresentationControls.h"

void require(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

int main()
{
    try {
        using namespace axent::input;
        StreamCapability capability;
        capability.input_types = {Type::Touch,Type::Mouse};
        capability.limits.max_contacts = 10;
        capability.authenticated_session = "axent-session";
        capability.source_binding_id = "source-binding";
        capability.route_ready = true;
        std::vector<std::vector<std::uint8_t>> frames;
        std::uint32_t streamId = 40;
        std::uint64_t generation = 4;
        bool releaseConfirmed = true;
        InputStreamRelay relay(
            capability,
            [&](const StreamOpenRequest& request) {
                StreamOpenResult result;
                result.result = StreamResult::Accepted;
                result.handle = {request.authenticated_session, request.source_binding_id,
                                 ++streamId, ++generation, request.input_type, request.target};
                result.handle.input_types=request.input_types;
                result.limits = request.limits;
                result.max_frame_bytes = 4096;
                return result;
            },
            [&](const StreamFrame& frame) {
                frames.push_back(frame.bytes);
                return true;
            },
            [&](const StreamHandle&, std::string&) { return releaseConfirmed; });
        InputStreamProducer producer(relay);
        nearcast::sources::UnifiedInputProducerAdapter producerAdapter(producer);
        nearcast::sources::UnifiedInputStreamOwner owner(producerAdapter);
        nearcast::sources::UnifiedInputBinding binding;
        binding.target.session = {"webcast-session", 7};
        binding.target.slotId = 0;
        binding.target.bindingGeneration = 8;
        binding.target.lifecycleGeneration = 9;
        binding.authenticatedSession = "axent-session";
        binding.sourceBindingId = "source-binding";
        binding.runtimeInstanceId = "runtime-123";
        require(owner.Bind(binding), "owner did not bind target");
        require(owner.Enable(), "owner did not open input stream");
        require(owner.State() == nearcast::sources::UnifiedInputState::Active,
                "owner did not become active after endpoint open");

        nearcast::ui::PresentationTouchSample sample;
        sample.target = binding.target;
        sample.timeUs = 1000;
        sample.contacts.push_back({binding.target, nearcast::ui::PresentationTouchPhase::Down,
                                   3, 0.25, 0.5});
        require(owner.Send(sample), "owner did not forward normalized touch sample");
        require(!frames.empty(), "route did not forward standard frame");


        nearcast::ui::PresentationTouchSample mouse;mouse.target=binding.target;mouse.inputType=Type::Mouse;mouse.timeUs=1050;mouse.mouse.kind=MouseKind::Buttons;mouse.mouse.buttons=1;
        require(owner.Send(mouse)&&owner.Snapshot().inputTypes==std::vector<std::string>{"touch","mouse"},"owner did not send Mouse in mixed stream");
        const auto first = owner.Snapshot().streamId;
        require(owner.SetWindowActive(false, 1100), "window pause failed to cancel contacts");
        FrameDecoder decoder;std::optional<Packet> decoded;require(decoder.consume(frames.back(),decoded)&&decoded&&decoded->sample.type==Type::Mouse&&decoded->sample.mouse.kind==MouseKind::Cancel,"pause did not release Mouse after Touch");
        require(!owner.Bind(binding), "window-paused live owner allowed rebinding");
        require(owner.Snapshot().streamId == first && relay.snapshot().close_count == 0,
                "window pause closed AXTP context");
        require(!owner.Send(sample), "window pause still forwarded sample");
        require(owner.SetWindowActive(true, 1200) && owner.State() == nearcast::sources::UnifiedInputState::Active,
                "window restoration required manual enable");
        require(!owner.Send(sample), "queued pre-resume sample was replayed");
        sample.timeUs = 1300;
        require(owner.Send(sample), "new Down did not work after restoration");

        require(owner.Pause("capture_changed"), "owner did not pause and close old stream");
        require(owner.State() == nearcast::sources::UnifiedInputState::Paused,
                "pause state was not observable");
        require(!owner.Send(sample), "paused owner sent stale touch sample");
        require(owner.Resume(), "owner did not reopen a new stream");
        require(owner.State() == nearcast::sources::UnifiedInputState::Active,
                "owner did not resume with a new stream");
        require(owner.Snapshot().streamId != 0 && owner.Snapshot().generation != generation - 1,
                "resume reused retired stream generation");
        auto stale = sample;
        ++stale.target.bindingGeneration;
        require(!owner.Send(stale) && owner.State() == nearcast::sources::UnifiedInputState::Active,
                "stale target affected current owner");
        sample.timeUs = 1500;
        sample.contacts[0].x = std::numeric_limits<double>::quiet_NaN();
        require(!owner.Send(sample) && owner.State() == nearcast::sources::UnifiedInputState::Blocked,
                "invalid coordinate silently injected at zero");
        releaseConfirmed = false;
        require(!owner.Retire() && owner.State() == nearcast::sources::UnifiedInputState::Blocked,
                "failed release retired ownership");
        releaseConfirmed = true;
        require(owner.Pause("mode_change"),"release old owner before mode switch");
        const auto previousStream=owner.Snapshot().streamId;
        require(owner.Enable(nearcast::ui::TouchbackInputMode::TouchToMouse),"HID owner opens explicit conversion mode");
        require(owner.Snapshot().inputTypes==std::vector<std::string>{"mouse"}&&owner.Snapshot().streamId!=previousStream,"HID conversion negotiates Mouse-only with new stream");
        nearcast::ui::PresentationTouchSample click;click.target=binding.target;click.timeUs=2000;click.inputType=Type::Mouse;click.mouse.kind=MouseKind::Buttons;click.mouse.buttons=1;
        require(owner.Send(click),"converted Mouse is sent on same-session route");
        require(owner.Pause("mode_change")&&owner.Enable(nearcast::ui::TouchbackInputMode::Native)&&owner.Snapshot().inputTypes.size()==2,"native mode restores both accepted types after release");
        require(owner.Retire(), "owner did not retire cleanly");
        require(owner.State() == nearcast::sources::UnifiedInputState::Retired,
                "retired state was not observable");
        std::cout << "NearCast input owner target fencing and pause/resume passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
