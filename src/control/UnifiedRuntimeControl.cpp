#include "control/UnifiedRuntimeControl.h"
#include "presentation/PresentationCapability.h"
#include <algorithm>

namespace nearcast::control {
namespace {
using Json=ControlJson;
using Status=axent::control::ControlStatus;
namespace gst=nearcast::media::gstreamer::presentation;
Json Ref(const presentation::SessionKey& key){return {{"id",key.id},{"generation",std::to_string(key.generation)}};}
}
UnifiedRuntimeControl::UnifiedRuntimeControl(std::shared_ptr<Runtime> runtime):runtime_(std::move(runtime)){}
ControlJson UnifiedRuntimeControl::Capture() const {
    const auto snapshot=runtime_->CaptureControlSnapshot();const auto& state=snapshot.presentation;
    const auto capacity=presentation::PresentationCapability::Compute(state.presentationCapacity,std::nullopt);
    Json receivers=receiverFacts?receiverFacts():Json::array();
    Json protocols=Json::array();for(const auto& r:receivers)if(r.at("state")!="disabled")protocols.push_back(r.at("protocol"));
    Json result={{"receiver",{{"role","receiver"},{"protocols",protocols},{"state",state.started?"ready":"disabled"},
        {"receiverPhase",state.presentedSessions.empty()?"idle":"rendering"}}},{"receivers",receivers},{"sessions",Json::array()},
        {"presentation",{{"started",state.started},{"lifecycleGeneration",std::to_string(state.lifecycleGeneration)},
            {"configuredCapacity",state.presentationCapacity},{"validationAvailable",capacity.validationAvailable},
            {"effectiveCapacity",capacity.effectiveCapacity},{"appliedCapacity",state.started?state.presentationCapacity:0},
            {"layoutMode",state.presentationSelected?"presentation":"grid"},
            {"contentAdaptation",state.layoutMode==presentation::LayoutMode::FixedRatio?"fixed":"auto-fit"},
            {"layoutSettling",state.layoutSettling},{"slots",Json::array()}}},
        {"audioPolicy",{{"controlMode",state.audioControlMode==presentation::AudioControlMode::Automatic?"automatic":"manual"},
            {"mixMode",state.audioMixMode==presentation::AudioMixMode::Exclusive?"exclusive":"mix"},
            {"masterMuted",state.masterMuted},{"enabledSessions",Json::array()},{"effectiveAudioSessions",Json::array()}}},
        {"window",windowFacts?windowFacts():Json{{"hasWindow",false},{"visible",false},{"mode","normal"},{"fullscreen",false},{"alwaysOnTop",false}}}};
    if(capacity.validatedCapacity)result["presentation"]["validatedCapacity"]=*capacity.validatedCapacity;
    const auto canvasModeName=state.canvasMode==gst::PresentationCanvasMode::Fixed?"fixed":"adaptive";
    result["presentation"]["canvasMode"]=canvasModeName;
    result["presentation"]["canvas"]={{"mode",canvasModeName},{"baseWidth",state.canvasBaseWidth},{"baseHeight",state.canvasBaseHeight},{"maxWidth",state.canvasMaxWidth},{"maxHeight",state.canvasMaxHeight},
        {"width",state.presentationSurfaceWidth},{"height",state.presentationSurfaceHeight}};
    Json meeting={{"autoEnter",state.meeting.autoEnter},{"autoEnterSuppressed",state.autoEnterSuppressed},{"mode",state.meeting.mode==presentation::MeetingMode::Automatic?"automatic":"manual"},
        {"sidebar",state.meeting.sidebar==presentation::MeetingSidebar::Left?"left":"right"},{"audioFollow",state.meeting.audioFollow},{"focusOnDoubleClick",state.meeting.focusOnDoubleClick},{"gridOnDoubleClick",state.meeting.gridOnDoubleClick},
        {"autoTouchback",state.meeting.autoTouchback},{"revision",std::to_string(state.meetingRevision)},
        {"sidebarPage",state.sidebarPage},{"sidebarPageCount",state.sidebarPageCount},{"mainSharePermille",840},
        {"audioFollowActive",state.meeting.enabled&&state.meeting.audioFollow&&state.primarySession.has_value()}};
    if(state.primarySession)meeting["primary"]=Ref(*state.primarySession);
    if(state.presentationSelected)meeting["view"]=presentation::MeetingViewName(state.meetingView);
    result["presentation"]["meeting"]=std::move(meeting);
    result["audioPolicy"]["appliedGains"]=Json::array();
    for(std::size_t i=0;i<state.audibleSessions.size()&&i<state.audioGains.size();++i)
        result["audioPolicy"]["appliedGains"].push_back({{"session",Ref(state.audibleSessions[i])},{"gainPpm",static_cast<std::uint32_t>(state.audioGains[i]*1000000.0+0.5)}});
    for(const auto& session:snapshot.sessions) {
        const auto& semantic=session.semantic;
        static const char* receiverStates[]={"opening","open","mediaStarting","mediaActive","stopping","closed","failed"};
        static const char* eligibility[]={"notEligible","priming","mediaReady","presented","withdrawing","notPresented"};
        auto protocol=semantic.binding.protocol;
        if(protocol!="hid" && protocol!="airplay" && protocol!="webcast")protocol="unknown";
        Json item={{"session",Ref(session.session)},{"receiverId",protocol},{"protocol",protocol},
            {"receiverState",receiverStates[static_cast<unsigned>(semantic.receiverState)]},
            {"presentationEligibility",eligibility[static_cast<unsigned>(semantic.eligibility)]},
            {"videoTrackOpen",session.model.videoTrackOpen},{"audioTrackOpen",session.model.audioTrackOpen}};
        if(!session.model.audioTrackOpen)item["audioReadiness"]="absent";
        else if(session.audioBranch) {
            const auto branch=session.audioBranch->state;
            item["audioReadiness"]=branch==gst::BranchLifecycleState::Ready || branch==gst::BranchLifecycleState::Active?"ready":
                branch==gst::BranchLifecycleState::Recovering?"recovering":"priming";
        }
        result["sessions"].push_back(std::move(item));
    }
    for(const auto& slot:state.slots) {
        Json item={{"slotId",slot.slotId},{"bindingGeneration",std::to_string(slot.bindingGeneration)},{"occupied",slot.occupant.has_value()}};
        if(slot.occupant)item["target"]={{"session",Ref(*slot.occupant)},{"slotId",slot.slotId},
            {"bindingGeneration",std::to_string(slot.bindingGeneration)},{"lifecycleGeneration",std::to_string(state.lifecycleGeneration)}};
        result["presentation"]["slots"].push_back(std::move(item));
    }
    for(const auto& session:state.enabledAudioSessions)result["audioPolicy"]["enabledSessions"].push_back(Ref(session));
    for(const auto& session:state.audibleSessions)result["audioPolicy"]["effectiveAudioSessions"].push_back(Ref(session));
    return result;
}
UnifiedOwnerResult UnifiedRuntimeControl::Mutate(const Json& value,bool stop,bool enabled) {
    presentation::PresentationControlTarget target;
    try {
        target.session.id=value.at("session").at("id").get<std::string>();
        const auto parse=[](const Json& v){const auto n=axent::control::parse_decimal_uint64(v.get<std::string>());if(!n)throw std::invalid_argument("fence");return *n;};
        target.session.generation=parse(value.at("session").at("generation"));
        target.slotId=value.at("slotId").get<std::uint32_t>();target.bindingGeneration=parse(value.at("bindingGeneration"));
        target.lifecycleGeneration=parse(value.at("lifecycleGeneration"));
    } catch(...) {return {false,false,Status::invalid_argument(),"STALE_TARGET","notApplicable"};}
    if(stop && (!canRetire || !canRetire(target.session)))return {};
    const auto result=runtime_->ApplyPresentationControlDetailed(target,stop?presentation::PresentationControlAction::StopCasting:
        presentation::PresentationControlAction::SetAudioEnabled,enabled);
    if(result.status!=gst::PresentationMutationStatus::Applied) {
        const auto reason=result.status==gst::PresentationMutationStatus::NotPresented?"NOT_PRESENTED":
            result.status==gst::PresentationMutationStatus::StaleTarget?"STALE_TARGET":
            result.status==gst::PresentationMutationStatus::Unavailable?"OWNER_UNAVAILABLE":result.committed?"PARTIAL_EXECUTION":"CONTROL_FAILED";
        return {false,result.committed,result.status==gst::PresentationMutationStatus::Unavailable?Status::unavailable():
            result.status==gst::PresentationMutationStatus::Failed?Status::internal_error():Status::invalid_state(),reason,"notApplicable"};
    }
    if(!stop)return {true,true,Status::success(),"INTENT_APPLIED","notApplicable"};
    const auto cleanup=cleanupCommitted?cleanupCommitted(target.session):"failed";
    if(cleanup=="failed")return {false,true,Status::internal_error(),"PARTIAL_EXECUTION","failed"};
    return {true,true,Status::success(),"PRESENTATION_WITHDRAWN",cleanup};
}
UnifiedOwnerResult UnifiedRuntimeControl::ApplySetting(const std::string& field,const Json& value) {
    const auto before=runtime_->CaptureControlSnapshot().presentation;bool accepted=false;
    if(field=="contentAdaptation")accepted=runtime_->SetLayoutMode(value=="fixed"?presentation::LayoutMode::FixedRatio:presentation::LayoutMode::AutoFitContent);
    else if(field=="layoutMode")accepted=runtime_->SetPresentationLayout(value=="presentation");
    else if(field=="audioControlMode")accepted=runtime_->SetAudioControlMode(value=="automatic"?presentation::AudioControlMode::Automatic:presentation::AudioControlMode::Manual);
    else if(field=="audioMixMode")accepted=runtime_->SetAudioMixMode(value=="exclusive"?presentation::AudioMixMode::Exclusive:presentation::AudioMixMode::Mix);
    else if(field=="canvasMode")accepted=runtime_->SetCanvasMode(value=="fixed"?gst::PresentationCanvasMode::Fixed:gst::PresentationCanvasMode::Adaptive);
    else if(field=="baseWidth"||field=="baseHeight"||field=="maxWidth"||field=="maxHeight")accepted=runtime_->SetCanvasDimension(field,value.get<std::uint32_t>());
    else if(field=="presentationAutoEnter"||field=="presentationMode"||field=="presentationSidebar"||field=="presentationAudioFollow"||field=="presentationFocusOnDoubleClick"||field=="presentationGridOnDoubleClick"||field=="presentationAutoTouchback"){
        auto settings=before.configuredMeeting;
        if(settings.LocksPresentation()&&(field=="presentationAutoEnter"||field=="presentationMode"||field=="presentationGridOnDoubleClick"))
            return {false,false,Status::invalid_state(),"SETTINGS_LOCKED","notApplicable"};
        if(field=="presentationAutoEnter")settings.autoEnter=value.get<bool>();
        if(field=="presentationAutoTouchback")settings.autoTouchback=value.get<bool>();
        if(field=="presentationMode")settings.mode=value=="automatic"?presentation::MeetingMode::Automatic:presentation::MeetingMode::Manual;
        if(field=="presentationSidebar")settings.sidebar=value=="left"?presentation::MeetingSidebar::Left:presentation::MeetingSidebar::Right;
        if(field=="presentationAudioFollow")settings.audioFollow=value.get<bool>();
        if(field=="presentationFocusOnDoubleClick")settings.focusOnDoubleClick=value.get<bool>();
        if(field=="presentationGridOnDoubleClick")settings.gridOnDoubleClick=value.get<bool>();
        accepted=runtime_->SetMeetingSettings(settings);
    }
    const auto after=runtime_->CaptureControlSnapshot().presentation;
    const bool changed=before.layoutMode!=after.layoutMode || before.meetingRevision!=after.meetingRevision || before.audioControlMode!=after.audioControlMode || before.audioMixMode!=after.audioMixMode || before.canvasMode!=after.canvasMode || before.canvasBaseWidth!=after.canvasBaseWidth || before.canvasBaseHeight!=after.canvasBaseHeight || before.canvasMaxWidth!=after.canvasMaxWidth || before.canvasMaxHeight!=after.canvasMaxHeight || !(before.meeting==after.meeting);
    return {accepted,changed,accepted?Status::success():Status::unavailable(),accepted?"INTENT_APPLIED":"CONTROL_FAILED","notApplicable"};
}
UnifiedOwnerResult UnifiedRuntimeControl::MutateFocus(const Json& command,bool sidebarDoubleClick){
    try{
        const auto& t=command.at("target");
        const auto decimal=[](const Json& v){const auto n=axent::control::parse_decimal_uint64(v.get<std::string>());if(!n)throw std::invalid_argument("fence");return *n;};
        presentation::PresentationControlTarget target{{t.at("session").at("id").get<std::string>(),decimal(t.at("session").at("generation"))},
            t.at("slotId").get<std::uint32_t>(),decimal(t.at("bindingGeneration")),decimal(t.at("lifecycleGeneration"))};
        const auto expected=decimal(command.at("expectedMeetingRevision"));
        const auto display=command.at("display").get<std::string>();
        if(display!="sidebar"&&display!="grid"&&display!="focus")throw std::invalid_argument("display");
        std::optional<std::uint32_t> page;
        if(command.contains("sidebarPage")){if(display!="sidebar")throw std::invalid_argument("page");page=command.at("sidebarPage").get<std::uint32_t>();}
        const auto r=runtime_->ApplyPresentationControlDetailed(target,display=="sidebar"?presentation::PresentationControlAction::SetPrimary:display=="focus"?presentation::PresentationControlAction::SetFocusView:presentation::PresentationControlAction::EndPrimary,false,expected,page,sidebarDoubleClick);
        if(r.status==gst::PresentationMutationStatus::Applied)return {true,r.committed,Status::success(),"INTENT_APPLIED","notApplicable"};
        return {false,r.committed,r.status==gst::PresentationMutationStatus::Unavailable?Status::unavailable():Status::invalid_state(),
            r.status==gst::PresentationMutationStatus::StaleTarget?"STALE_TARGET":"FOCUS_NOT_APPLIED","notApplicable"};
    }catch(...){return {false,false,Status::invalid_argument(),"INVALID_ARGUMENT","notApplicable"};}
}
} // namespace nearcast::control
