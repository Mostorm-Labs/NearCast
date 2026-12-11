#include "sources/UnifiedHidReceiverHost.h"
#include "sources/Na20TouchbackPolicy.h"
#include "axent/testing/input_endpoint_fixture.hpp"
#include "media/gstreamer/GStreamerRuntime.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace nearcast;
namespace {
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
void deviceIdentityPolicy(){
    axent::TransportDescriptor descriptor;descriptor.kind=axent::TransportKind::Hid;descriptor.id="hid:0581:2582:NA20-VID-PID-FIXTURE";
    descriptor.vendor_id=0x0581;descriptor.product_id=0x2582;descriptor.online=true;
    auto device=axent::AxtpAdapter::snapshot_from_descriptor(descriptor);
    for(const auto* model:{"NA20","NX20","Wireless transceiver NX20 ","unrelated label",""}){
        device.identity.model=model;require(sources::IsNa20DesktopInputDevice(device),"matching physical VID/PID is independent of product name");
    }
    device.identity.model="NA20";
    for(const auto* id:{"hid:0581:2583:fixture","hid:0582:2582:fixture","hid:0581:25820:fixture","hid:581:2582:fixture","hid:0581:25gg:fixture","hid:0581:2582extra","hid:0581:2582:","axtp:0581:2582:fixture",""}){
        device.id=id;require(!sources::IsNa20DesktopInputDevice(device),"wrong or malformed VID/PID cannot pass with a matching product name");
    }
    device.id="hid:0581:2582";require(sources::IsNa20DesktopInputDevice(device),"physical identity without serial remains eligible");
    device.id=descriptor.id;device.connection.online=false;
    require(!sources::IsNa20DesktopInputDevice(device),"offline descriptor cannot grant source eligibility");
    device.connection.online=true;device.adapter="mock";require(!sources::IsNa20DesktopInputDevice(device),"non-AXTP descriptor cannot grant source eligibility");
    device.adapter="axtp";device.connection.transport="tcp";require(!sources::IsNa20DesktopInputDevice(device),"non-HID descriptor cannot grant source eligibility");
    const auto oldNa20=sources::CheckNa20TouchbackFirmware("V1.0.0.0.R.261112",{});
    require(oldNa20.versionKnown&&oldNa20.na20Outdated&&!oldNa20.tailOutdated,"NA20 cutoff is inclusive without a Tail report");
    const auto oldTail=sources::CheckNa20TouchbackFirmware("V1.0.0.0.R.261130","V1.0.0.R.261106");
    require(oldTail.versionKnown&&!oldTail.na20Outdated&&oldTail.tailOutdated,"NT10 cutoff is inclusive for the three-component firmware format");
    const auto bothOld=sources::CheckNa20TouchbackFirmware("V1.0.0.0.R.261111","V1.0.0.0.R.261105");
    require(bothOld.na20Outdated&&bothOld.tailOutdated,"each known lower version is reported independently");
    const auto supported=sources::CheckNa20TouchbackFirmware("V1.0.0.0.R.261113","V1.0.0.0.R.261107");
    require(supported.versionKnown&&!supported.na20Outdated&&!supported.tailOutdated,"a build after either cutoff is supported");
    const auto unknown=sources::CheckNa20TouchbackFirmware({},"unknown");
    require(!unknown.versionKnown&&!unknown.na20Outdated&&!unknown.tailOutdated,"missing and unrecognized firmware never imply an old device");
    const auto partiallyKnown=sources::CheckNa20TouchbackFirmware("V1.0.0.0.R.261112-invalid","V1.0.1.0.R.251001");
    require(partiallyKnown.versionKnown&&!partiallyKnown.na20Outdated&&!partiallyKnown.tailOutdated,"malformed metadata is ignored and product version precedes the build date");
}
template<class Predicate> void wait(Predicate condition,const char* message){
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(std::chrono::steady_clock::now()<until){if(condition())return;std::this_thread::sleep_for(std::chrono::milliseconds(5));}
    throw std::runtime_error(message);
}

class ChildInfoAdapter final : public axent::Adapter {
public:
    axent::AdapterMetadata metadata() const override { return {"axtp", "Child info fixture", true, {}}; }
    std::vector<axent::Capability> capabilities() const override { return {}; }
    std::vector<axent::DeviceSnapshot> discover() override {
        axent::TransportDescriptor device;
        device.kind=axent::TransportKind::Hid;
        device.id="hid:0581:2582:CHILD-INFO-FIXTURE";
        device.vendor_id=0x0581;device.product_id=0x2582;device.online=true;
        return {axent::AxtpAdapter::snapshot_from_descriptor(device)};
    }
    axent::ControlResult call(const std::string& device, const std::string& method,
                              const nlohmann::json& params) override {
        require(device=="hid:0581:2582:CHILD-INFO-FIXTURE","both queries use the media lease's NA20");
        if(method=="device.getInfo"){
            require(params==nlohmann::json{{"includeCapabilitySummary",false}},"request the lightweight NA20 information snapshot");
            const auto cast=++deviceQueries;
            if(queries<cast)++mainQueriesBeforeTail;
            if(cast==1)return {axent::ControlStatus::Ok,{{"firmwareVersion","V1.0.0.0.R.261112"}}};
            if(cast==2)return {axent::ControlStatus::Ok,nlohmann::json::parse(R"({"software":{"components":[{"id":"firmware","version":"V1.0.0.0.R.261113"}]}})")};
            return {axent::ControlStatus::NotSupported,{}};
        }
        require(method=="device.getChildInfo"&&params==nlohmann::json{{"target","tail"}},"query targets the Tail on the media lease's NA20");
        const auto query=++queries;
        if(query>=6)return {axent::ControlStatus::NotSupported,{}};
        nlohmann::json tail={{"childId","tail"},{"type","tail"},{"online",true}};
        if(query<=3){
            tail["model"]="tailg2";
            tail["firmwareVersion"]=query==1?"V1.0.0.R.261209":"V1.0.0.R.261210";
        }
        if(query!=3)tail["usbHostOs"]=query==1?"windows":query==2?"macos":query==4?"iPadOS":"unknown";
        return {axent::ControlStatus::Ok,{{"state",{{"target","tail"},{"children",nlohmann::json::array({
            {{"childId","camera"},{"usbHostOs","linux"}},tail
        })}}}}};
    }
    axent::ControlResult start_firmware_update(const std::string&,const std::string&) override {
        return {axent::ControlStatus::NotSupported,{}};
    }
    std::atomic<unsigned> queries{0},deviceQueries{0},mainQueriesBeforeTail{0};
};

void tailInfoFollowsActiveCast(){
    auto runtime=std::make_shared<sources::UnifiedHidReceiverHost::Runtime>();
    media::gstreamer::presentation::HidUnifiedPresentationOptions output;
    output.outputMode=media::gstreamer::presentation::PresentationOutputMode::SyntheticTest;
    require(runtime->Start(output),"child info test output starts");
    auto options=sources::DefaultUnifiedHidReceiverOptions(false);
    options.assumeNa20Touchback=false;
    ChildInfoAdapter* adapter=nullptr;
    options.host.axtp_adapter_factory=[&](auto){
        auto fixture=std::make_unique<ChildInfoAdapter>();adapter=fixture.get();return fixture;
    };
    sources::UnifiedHidReceiverHost hid(runtime,std::move(options));
    require(hid.Start(),"child info test host starts");
    const auto snapshot=[&]{return hid.Snapshot().provider.projections.at(0);};
    const auto lease=snapshot().axentSessionId;
    const auto session=snapshot().presentationSession;
    auto& host=*hid.ControlHost();
    axent::MediaStreamDescriptor stream;
    stream.key={lease,0x5101,1};stream.kind=axent::MediaKind::Video;
    stream.codec=axent::MediaCodec::H264;stream.source="wireless_cast_video";
    stream.transport_format="annexb";stream.alignment="au";stream.cursor_unit="timestampUs";
    const auto event=[&](auto kind,auto reason){
        const auto done=snapshot().lifecycleEventsProcessed;
        require(host.publish_media_stream_event(lease,{kind,stream,reason}),"publish child info test video event");
        wait([&]{return snapshot().lifecycleEventsProcessed>done;},"provider processes video event");
        hid.Poll();
    };
    const auto frame=[&](unsigned sequence){
        axent::MediaFrame frame;
        frame.session_id=lease;frame.stream_id=stream.key.stream_id;frame.generation=stream.key.generation;
        frame.kind=axent::MediaKind::Video;frame.codec=axent::MediaCodec::H264;frame.sequence_id=sequence;
        frame.cursor=frame.timestamp_us=sequence*33333;frame.flags=axent::MediaFrameFlag::KeyFrame|axent::MediaFrameFlag::EndOfFrame;
        frame.payload.assign(64*64*4,0x80);
        require(host.publish_media_frame(lease,frame),"publish child info test video frame");
    };
    using Kind=axent::MediaStreamEventKind;
    using Reason=axent::MediaStreamEventReason;
    event(Kind::Opened,Reason::InitialOpen);
    require(adapter->queries==0&&adapter->deviceQueries==0&&!snapshot().nt10SourceInfo&&snapshot().na20FirmwareVersion.empty(),"discovery and initial descriptors do not start cast metadata queries");
    frame(1);
    wait([&]{hid.Poll();const auto state=snapshot();return state.nt10SourceInfo&&!state.na20FirmwareVersion.empty();},
         "first accepted video reads both device snapshots");
    const auto first=*snapshot().nt10SourceInfo;
    require(adapter->queries==1&&first.usbHostOs=="windows"&&first.model=="tailg2"&&first.firmwareVersion=="V1.0.0.R.261209",
            "only the Tail record becomes the current projection's metadata");
    require(adapter->deviceQueries==1&&snapshot().na20FirmwareVersion=="V1.0.0.0.R.261112","the active cast also keeps the main NA20 firmware version");
    require(adapter->mainQueriesBeforeTail==0,"the Tail platform query runs before the optional NA20 firmware query");
    event(Kind::Closed,Reason::ParameterReconfigure);
    ++stream.key.generation;
    event(Kind::Opened,Reason::ParameterReconfigure);
    frame(2);
    hid.Poll();
    require(adapter->queries==1&&adapter->deviceQueries==1&&snapshot().nt10SourceInfo->usbHostOs=="windows","video parameter changes keep the existing cast information");
    event(Kind::Closed,Reason::SourceRecovery);
    require(!snapshot().nt10SourceInfo&&snapshot().na20FirmwareVersion.empty(),"ended cast metadata is retired for both devices");
    ++stream.key.generation;
    event(Kind::Opened,Reason::SourceRecovery);
    require(adapter->queries==1,"source recovery still waits for the new cast's first video");
    frame(3);
    wait([&]{hid.Poll();const auto state=snapshot();return state.nt10SourceInfo&&!state.na20FirmwareVersion.empty();},
         "new cast on the same lease reads fresh device snapshots");
    require(adapter->queries==2&&snapshot().presentationSession==session&&snapshot().axentSessionId==lease&&
            snapshot().nt10SourceInfo->usbHostOs=="macos","replug replaces metadata even when the presentation key and lease survive");
    require(adapter->deviceQueries==2&&snapshot().na20FirmwareVersion=="V1.0.0.0.R.261113","a new cast accepts the main device's firmware component version");
    require(hid.ResolveNa20TouchbackPlatform(session)=="macos"&&adapter->queries==2,
            "touchback uses an already known platform without querying the device again");
    event(Kind::Closed,Reason::SourceRecovery);
    ++stream.key.generation;
    event(Kind::Opened,Reason::SourceRecovery);
    frame(4);
    wait([&]{hid.Poll();return adapter->deviceQueries>=3&&snapshot().nt10SourceInfo.has_value();},
         "a cast can report Tail firmware before the host OS is known");
    frame(5);
    hid.Poll();
    require(adapter->queries==3&&snapshot().nt10SourceInfo->usbHostOs.empty()&&snapshot().na20FirmwareVersion.empty(),
            "missing platforms are not retried by video frames or background polls");
    require(hid.ResolveNa20TouchbackPlatform(session)=="ios"&&adapter->queries==4,
            "touchback retries a missing platform once and recognizes iPadOS");
    require(snapshot().nt10SourceInfo->usbHostOs=="iPadOS"&&snapshot().nt10SourceInfo->model=="tailg2"&&
            snapshot().nt10SourceInfo->firmwareVersion=="V1.0.0.R.261210",
            "a partial refresh keeps previously reported fields for the same cast");
    require(hid.ResolveNa20TouchbackPlatform(session)=="ios"&&adapter->queries==4,
            "the refreshed platform is cached for this cast");

    event(Kind::Closed,Reason::SourceRecovery);
    ++stream.key.generation;
    event(Kind::Opened,Reason::SourceRecovery);
    frame(6);
    wait([&]{hid.Poll();return adapter->deviceQueries>=4;},"new cast attempts its own metadata queries");
    const auto unknown=snapshot().nt10SourceInfo;
    require(adapter->queries==5&&unknown&&unknown->usbHostOs=="unknown"&&unknown->firmwareVersion.empty(),
            "the new cast keeps a reported unknown platform without carrying over iPad metadata");
    require(!hid.Na20SourceFor(session)->platformCheckedForTouchback,
            "the initial query still allows an on-demand platform check");
    require(hid.ResolveNa20TouchbackPlatform(session)==""&&adapter->queries==6,
            "a failed refresh leaves the platform unknown");
    require(hid.Na20SourceFor(session)->platformCheckedForTouchback,
            "an unresolved check marks this cast's remote control unavailable");
    require(hid.ResolveNa20TouchbackPlatform(session)==""&&adapter->queries==6,
            "disabling and retrying touchback cannot keep polling older firmware");
    hid.Stop();runtime->Stop();
}

void run(){
    axent::testing::InputEndpointFixture endpoint;
    auto runtime=std::make_shared<sources::UnifiedHidReceiverHost::Runtime>();
    media::gstreamer::presentation::HidUnifiedPresentationOptions output;
    output.outputMode=media::gstreamer::presentation::PresentationOutputMode::SyntheticTest;
    require(runtime->Start(output),"shared synthetic output starts");
    auto options=sources::DefaultUnifiedHidReceiverOptions(false);options.runtimeInstanceId="hid-input-fixture";
    options.assumeNa20Touchback=false; // Exercise the strict device-report path first.
    options.host.axtp_adapter_factory=[&](auto config){return endpoint.adapter(config);};
    sources::UnifiedHidReceiverHost hid(runtime,options);require(hid.Start(),"real Axent HID host starts");
    const auto projections=hid.Snapshot().provider.projections;require(projections.size()==1,"isolated NA20 is discovered");
    const auto projection=projections.front();auto& host=*hid.ControlHost();
    axent::MediaStreamDescriptor descriptor;descriptor.key={projection.axentSessionId,0x5101,1};
    descriptor.kind=axent::MediaKind::Video;descriptor.codec=axent::MediaCodec::H264;descriptor.source="wireless_cast_video";
    descriptor.transport_format="annexb";descriptor.alignment="au";descriptor.cursor_unit="timestampUs";
    require(host.publish_media_stream_event(projection.axentSessionId,{axent::MediaStreamEventKind::Opened,descriptor}),"video opens through media lease");
    axent::MediaFrame frame;frame.session_id=projection.axentSessionId;frame.stream_id=0x5101;frame.generation=1;
    frame.kind=axent::MediaKind::Video;frame.codec=axent::MediaCodec::H264;frame.sequence_id=1;frame.cursor=frame.timestamp_us=33333;
    frame.flags=axent::MediaFrameFlag::KeyFrame|axent::MediaFrameFlag::EndOfFrame;frame.payload.assign(64*64*4,0x80);
    require(host.publish_media_frame(projection.axentSessionId,frame),"synthetic HID media enters graph");
    wait([&]{return !runtime->Snapshot().presentedSessions.empty();},"HID target becomes presented");
    const auto before=runtime->Snapshot();const auto slot=before.slots.front();
    presentation::PresentationControlTarget target{*slot.occupant,slot.slotId,slot.bindingGeneration,before.lifecycleGeneration};
    hid.Poll();require(!hid.InputSnapshot(target)&&!hid.SetTouchbackEnabled(target,true),"media alone never authorizes input");
    require(hid.SupportsDesktopTouchback(target),"authenticated NA20 inventory allows the product desktop input policy");
    auto source=endpoint.source(projection.axentSessionId,host.input_session_generation(projection.axentSessionId));
    source.capability.max_frame_bytes=4096; // Transport may narrow this without changing the trusted source.
    std::string reason;require(host.set_input_source(projection.axentSessionId,source,&reason),"trusted source enters authenticated device integration");
    hid.Poll();require(hid.InputSnapshot(target).has_value(),"HID owner consumes Axent input_source");
    require(!hid.SupportsInputMode(target,ui::DefaultTouchbackInputMode),"real Touch-only device report is never widened by the Mouse gesture default");
    require(hid.SetTouchbackEnabled(target,true),"real host opens same-session R2 input");
    auto opened=*hid.InputSnapshot(target);require(opened.state==sources::UnifiedInputState::Active&&opened.maxContacts==10,"negotiated readiness is observable");
    hid.Poll();require(hid.InputSnapshot(target)->streamId==opened.streamId&&hid.InputSnapshot(target)->state==sources::UnifiedInputState::Active,
        "negotiated transport budget does not retire unchanged source");
    ui::PresentationTouchSample sample{target,1000,{}};
    sample.contacts={{target,ui::PresentationTouchPhase::Down,1,.25,.5},{target,ui::PresentationTouchPhase::Down,2,.75,.5}};
    require(hid.SendTouch(sample),"dual Touch reaches AXTP STREAM");
    ++sample.timeUs;for(auto& contact:sample.contacts){contact.phase=ui::PresentationTouchPhase::Move;contact.y=.75;}
    require(hid.SendTouch(sample),"Move reaches AXTP STREAM");
    ++sample.timeUs;for(auto& contact:sample.contacts)contact.phase=ui::PresentationTouchPhase::Cancel;
    require(hid.SendTouch(sample),"window pause terminal Cancel reaches consumer");
    require(endpoint.opens()==1&&endpoint.physical_opens()==1&&endpoint.packets().size()==3,"pause retains one physical/input session");
    auto packets=endpoint.packets();require(packets[0].sample.contacts.size()==2&&packets[0].sample.contacts[0].x==16384&&
        packets[1].sample.contacts[1].y==49151&&packets[2].sample.contacts[0].phase==axent::input::TouchPhase::Cancel,"normalized application payload remains exact");
    sample.timeUs=2000;sample.contacts.resize(1);sample.contacts[0].phase=ui::PresentationTouchPhase::Down;
    require(hid.SendTouch(sample),"fresh Down works after pause without Enable");
    endpoint.release_ready(false);require(!hid.SetTouchbackEnabled(target,false),"unconfirmed release remains blocked");
    require(!hid.SetTouchbackEnabled(target,true)&&hid.InputSnapshot(target)->state==sources::UnifiedInputState::Blocked,"new owner cannot bypass cleanup");
    endpoint.release_ready(true);require(hid.SetTouchbackEnabled(target,false)&&hid.SetTouchbackEnabled(target,true),"explicit release retry allows new stream");
    require(hid.InputSnapshot(target)->streamId!=opened.streamId&&endpoint.physical_opens()==1,"reopen changes stream only");
    auto stale=sample;++stale.target.bindingGeneration;require(!hid.SendTouch(stale),"stale target never sends");
    endpoint.fence();wait([&]{return hid.InputSnapshot(target)->state==sources::UnifiedInputState::Blocked;},"remote stateChanged fences local effective input");
    require(!hid.SendTouch(sample),"remote fence cannot be bypassed by queued sample");
    require(hid.SetTouchbackEnabled(target,false),"remote-fenced ownership releases");
    // A same-binding capability update must replace the product owner too.
    source.capability.limits.max_contacts=5;
    require(host.set_input_source(projection.axentSessionId,source,&reason),"closed source capability updates");
    hid.Poll();require(hid.InputSnapshot(target)->state==sources::UnifiedInputState::Preparing,"updated limits replace stale owner");
    // Restore the fixture endpoint's advertised ten-contact contract.
    source.capability.limits.max_contacts=10;
    require(host.set_input_source(projection.axentSessionId,source,&reason),"source restores negotiated limits");
    hid.Poll();require(hid.SetTouchbackEnabled(target,true),"updated owner opens");
    const auto packetsBeforeWithdrawal=endpoint.packets().size();
    auto withdrawn=source;withdrawn.capability.route_ready=false;
    require(host.set_input_source(projection.axentSessionId,withdrawn,&reason),"trusted integration withdraws source");
    require(!hid.SendTouch(sample)&&endpoint.packets().size()==packetsBeforeWithdrawal,"withdrawal fences before next product poll");
    hid.Poll();require(!hid.InputSnapshot(target),"withdrawn source cannot remain supported");
    require(host.set_input_source(projection.axentSessionId,source,&reason),"released source becomes available again");
    hid.Poll();require(hid.SetTouchbackEnabled(target,true),"restored source opens a fresh owner");
    require(hid.SetTouchbackEnabled(target,false),"restored source releases");

    source.capability.input_types={axent::input::Type::Touch,axent::input::Type::Mouse};source.capability.limits.allow_mouse=true;
    source.capability.limits.allow_continuous_wheel=false;source.capability.limits.modifier_mask=0;
    require(host.set_input_source(projection.axentSessionId,source,&reason),"device mixed capability installs");
    hid.Poll();require(hid.SetTouchbackEnabled(target,true)&&hid.InputSnapshot(target)->inputTypes==std::vector<std::string>{"touch","mouse"},"HID opens real mixed type context");
    ui::PresentationTouchSample mouse;mouse.target=target;mouse.inputType=axent::input::Type::Mouse;mouse.timeUs=3000;mouse.mouse.kind=axent::input::MouseKind::Buttons;mouse.mouse.buttons=1;
    require(hid.SendTouch(mouse),"HID forwards Mouse Down");mouse.timeUs=3001;mouse.mouse.kind=axent::input::MouseKind::Move;mouse.mouse.x=50000;require(hid.SendTouch(mouse),"HID forwards Mouse Move");
    mouse.timeUs=3002;mouse.mouse.kind=axent::input::MouseKind::Buttons;mouse.mouse.buttons=0;require(hid.SendTouch(mouse),"HID forwards Mouse Up");
    packets=endpoint.packets();require(packets.back().sample.type==axent::input::Type::Mouse&&packets.back().sample.mouse.x==50000&&packets.back().sample.mouse.buttons==0&&endpoint.physical_opens()==1,"device route retains one AXTP session and exact Mouse payload");
    require(hid.SetTouchbackEnabled(target,false),"mixed HID context releases");
    require(hid.SetTouchbackEnabled(target,true,ui::TouchbackInputMode::TouchToMouse)&&hid.InputSnapshot(target)->inputTypes==std::vector<std::string>{"mouse"},"HID conversion opens Mouse-only");
    mouse.timeUs=4000;mouse.mouse.kind=axent::input::MouseKind::Buttons;mouse.mouse.buttons=1;require(hid.SendTouch(mouse),"converted Mouse Down forwards through NA20 route");
    require(hid.SetTouchbackEnabled(target,false),"conversion releases held Mouse");
    require(hid.SetTouchbackEnabled(target,true,ui::TouchbackInputMode::Native)&&hid.InputSnapshot(target)->inputTypes.size()==2,"HID restores native types after conversion");
    require(hid.SetTouchbackEnabled(target,false),"native restoration releases");
    const auto after=runtime->Snapshot();require(after.videoPipeline.pipelineEpoch==before.videoPipeline.pipelineEpoch&&after.presentedSessions==before.presentedSessions,"Touchback never restarts media");
    hid.Stop();require(runtime->Snapshot().started,"HID teardown leaves shared graph owned by product");runtime->Stop();
}
void defaultNa20Policy(){
    axent::testing::InputEndpointFixture endpoint;
    auto runtime=std::make_shared<sources::UnifiedHidReceiverHost::Runtime>();
    media::gstreamer::presentation::HidUnifiedPresentationOptions output;
    output.outputMode=media::gstreamer::presentation::PresentationOutputMode::SyntheticTest;
    require(runtime->Start(output),"default policy graph starts");
    auto options=sources::DefaultUnifiedHidReceiverOptions(false);options.runtimeInstanceId="default-policy-fixture";
    require(options.assumeNa20Touchback&&!sources::DefaultUnifiedHidReceiverOptions(true).assumeNa20Touchback,
        "NA20 product defaults enable compatibility without changing synthetic defaults");
    options.host.axtp_adapter_factory=[&](auto config){return endpoint.adapter(config);};
    sources::UnifiedHidReceiverHost hid(runtime,options);require(hid.Start(),"default NA20 host starts");
    const auto projection=hid.Snapshot().provider.projections.front();auto& host=*hid.ControlHost();
    require(!host.input_source(projection.axentSessionId)&&endpoint.opens()==0,"USB alone cannot offer or enable input");
    axent::MediaStreamDescriptor descriptor;descriptor.key={projection.axentSessionId,0x5101,1};
    descriptor.kind=axent::MediaKind::Video;descriptor.codec=axent::MediaCodec::H264;descriptor.source="wireless_cast";
    descriptor.transport_format="annexb";descriptor.alignment="au";descriptor.cursor_unit="timestampUs";
    const auto publish=[&](axent::MediaStreamEventKind kind){
        require(host.publish_media_stream_event(projection.axentSessionId,{kind,descriptor}),"default policy media lifecycle");
    };
    const auto video=[&]{
        axent::MediaFrame frame;frame.session_id=projection.axentSessionId;frame.stream_id=descriptor.key.stream_id;
        frame.generation=descriptor.key.generation;frame.kind=axent::MediaKind::Video;frame.codec=axent::MediaCodec::H264;
        frame.sequence_id=1;frame.cursor=frame.timestamp_us=descriptor.key.generation*33333;
        frame.flags=axent::MediaFrameFlag::KeyFrame|axent::MediaFrameFlag::EndOfFrame;frame.payload.assign(64*64*4,0x80);
        require(host.publish_media_frame(projection.axentSessionId,std::move(frame)),"default policy video sample");
    };
    const auto target=[&]{
        const auto state=runtime->Snapshot();
        require(state.slots.front().occupant.has_value(),"default policy has exact media target");
        const auto& slot=state.slots.front();
        return presentation::PresentationControlTarget{*slot.occupant,slot.slotId,slot.bindingGeneration,state.lifecycleGeneration};
    };
    publish(axent::MediaStreamEventKind::Opened);video();
    wait([&]{hid.Poll();return host.input_source(projection.axentSessionId).has_value();},"media creates default NA20 source without report");
    const auto first=host.input_source(projection.axentSessionId);
    const auto firstTarget=target();
    require(first->capability.source_binding_id.rfind("na20-default-",0)==0&&first->capability.input_types==std::vector{axent::input::Type::Mouse}&&
        first->capability.limits.max_contacts==0&&!first->capability.limits.allow_touch&&first->capability.limits.allow_mouse&&
        first->capability.limits.buttons_mask==3&&first->capability.limits.modifier_mask==0&&!first->capability.limits.allow_chords&&
        first->capability.limits.allow_detent_wheel&&!first->capability.limits.allow_continuous_wheel,"default is bounded Mouse without speculative Touch or modifiers");
    require(hid.InputSnapshot(firstTarget)->state==sources::UnifiedInputState::Preparing&&endpoint.opens()==0,"default capability does not enable local gate");
    require(hid.SupportsInputMode(firstTarget,ui::DefaultTouchbackInputMode),"Mouse-only NA20 offers the default gesture mode");
    require(hid.SetTouchbackEnabled(firstTarget,true,ui::DefaultTouchbackInputMode)&&endpoint.opens()==1&&endpoint.physical_opens()==1,"default gestures require a real same-session open");
    require(hid.InputSnapshot(firstTarget)->inputTypes==std::vector<std::string>{"mouse"},"NA20 opens Mouse-only without Touch");
    const auto firstStream=hid.InputSnapshot(firstTarget)->streamId;
    ui::ControlsFrame inputFrame;inputFrame.canvasWidth=1280;inputFrame.canvasHeight=720;
    inputFrame.regions={{firstTarget,{0,0,0,1280,720},false,false}};
    auto& region=inputFrame.regions.front();region.protocol="hid";region.touchbackSupported=true;
    ui::PresentationTouchbackInput input;input.Update(inputFrame,1280,720);
    const auto negotiated=*hid.InputSnapshot(firstTarget);
    require(input.SetTargetEnabled(firstTarget,true,0,0,negotiated.limits,region.inputMode),"default UI mode arms conversion on the negotiated NA20 Mouse stream");
    input.Sample(1,1000,{{1,ui::PresentationTouchPhase::Down,640,360}});
    require(input.TakeSamples().empty(),"touch Down waits for gesture classification");
    input.Sample(2,101000,{{1,ui::PresentationTouchPhase::Up,640,360}});
    auto clicks=input.TakeSamples();require(clicks.size()==2,"physical tap converts to a Mouse button lifecycle");
    for(const auto& sample:clicks)require(hid.SendTouch(sample),"converted Mouse uses standard STREAM on the existing AXTP session");
    input.Sample(3,200000,{{2,ui::PresentationTouchPhase::Down,640,360}});
    input.Sample(4,250000,{{2,ui::PresentationTouchPhase::Move,640,400}});
    auto scroll=input.TakeSamples();require(scroll.size()==1&&scroll.front().mouse.kind==axent::input::MouseKind::Wheel,"swipe converts to Mouse Wheel");
    require(hid.SendTouch(scroll.front()),"NA20 receives converted wheel without Touch");
    const auto packets=endpoint.packets();
    require(packets.size()==3&&std::all_of(packets.begin(),packets.end(),[](const auto& p){return p.sample.type==axent::input::Type::Mouse&&p.sample.contacts.empty();})&&
        packets[0].sample.mouse.buttons==1&&packets[1].sample.mouse.buttons==0&&packets[2].sample.mouse.wheel_y==120,"decoded NA20 wire samples preserve click release and wheel distance with no raw Touch");
    auto sample=scroll.front();
    endpoint.release_ready(false);publish(axent::MediaStreamEventKind::Closed);
    wait([&]{return !runtime->SessionSnapshot(projection.presentationSession)->model.videoTrackOpen;},"video close observed");
    hid.Poll();require(!host.input_source(projection.axentSessionId)&&!hid.SendTouch(sample),"source close fences default input");
    descriptor.key.generation=2;publish(axent::MediaStreamEventKind::Opened);video();
    wait([&]{return runtime->SessionSnapshot(projection.presentationSession)->model.videoTrackGeneration==2&&!runtime->Snapshot().presentedSessions.empty();},"replacement media presents");
    hid.Poll();require(!host.input_source(projection.axentSessionId)&&endpoint.opens()==1,"unreleased old owner blocks replacement default");
    const auto blocked=hid.InputSnapshot(target());
    require(blocked&&blocked->state==sources::UnifiedInputState::Blocked&&blocked->streamId==0&&blocked->diagnosticReason=="INPUT_PREVIOUS_CONTEXT_CLEANUP_PENDING","new presentation exposes old physical cleanup blocker instead of reporting missing source");
    endpoint.release_ready(true);
    wait([&]{hid.Poll();return host.input_source(projection.axentSessionId).has_value();},"release retry permits fresh default binding");
    const auto second=host.input_source(projection.axentSessionId);const auto secondTarget=target();
    require(second->capability.source_binding_id!=first->capability.source_binding_id,"new media gets a fresh compatibility reference");
    require(hid.InputSnapshot(secondTarget)->state==sources::UnifiedInputState::Preparing&&endpoint.opens()==1,"replacement still waits for local enable");
    require(hid.SetTouchbackEnabled(secondTarget,true,ui::DefaultTouchbackInputMode)&&hid.InputSnapshot(secondTarget)->streamId!=firstStream&&endpoint.physical_opens()==1,
        "replacement gets new input stream on unchanged physical session");
    require(hid.SetTouchbackEnabled(secondTarget,false),"default input closes");
    const auto reported=endpoint.source(projection.axentSessionId,host.input_session_generation(projection.axentSessionId));
    require(host.set_input_source(projection.axentSessionId,reported),"real device descriptor replaces the compatibility assumption");
    hid.Poll();
    require(host.input_source(projection.axentSessionId)->capability.source_binding_id==reported.capability.source_binding_id&&
        !hid.SupportsInputMode(secondTarget,ui::DefaultTouchbackInputMode)&&hid.SupportsInputMode(secondTarget,ui::TouchbackInputMode::Native),
        "enabled compatibility policy never overrides the real Touch-only report or silently changes mode");
    hid.Stop();runtime->Stop();
}
}
int main(){try{
    const std::string root=NEARCAST_UNIFIED_GST_ROOT;media::gstreamer::RuntimeConfig config;
    config.runtimeBinDirectory=root+"/bin";config.pluginPath=config.pluginSystemPath=root+"/lib/gstreamer-1.0";
    config.pluginScanner=root+"/libexec/gstreamer-1.0/gst-plugin-scanner.exe";
    require(media::gstreamer::ConfigureGStreamerRuntime(config),"bootstrap Gst");
    deviceIdentityPolicy();tailInfoFollowsActiveCast();run();defaultNa20Policy();std::cout<<"HID product input: child info lifecycle, physical VID/PID, device reports, default NA20 Mouse gestures, same-session typed input, replacement and cleanup passed (simulated endpoint)\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
