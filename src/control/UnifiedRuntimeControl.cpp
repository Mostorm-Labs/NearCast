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
            {"layoutMode",state.layoutMode==presentation::LayoutMode::FixedRatio?"fixed-ratio":"auto-fit-content"},
            {"layoutSettling",state.layoutSettling},{"slots",Json::array()}}},
        {"audioPolicy",{{"controlMode",state.audioControlMode==presentation::AudioControlMode::Automatic?"automatic":"manual"},
            {"mixMode",state.audioMixMode==presentation::AudioMixMode::Exclusive?"exclusive":"mix"},
            {"enabledSessions",Json::array()},{"effectiveAudioSessions",Json::array()}}},
        {"window",windowFacts?windowFacts():Json{{"hasWindow",false},{"visible",false},{"mode","normal"},{"fullscreen",false},{"alwaysOnTop",false}}}};
    if(capacity.validatedCapacity)result["presentation"]["validatedCapacity"]=*capacity.validatedCapacity;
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
    if(field=="layoutMode")accepted=runtime_->SetLayoutMode(value=="fixed-ratio"?presentation::LayoutMode::FixedRatio:presentation::LayoutMode::AutoFitContent);
    else if(field=="audioControlMode")accepted=runtime_->SetAudioControlMode(value=="automatic"?presentation::AudioControlMode::Automatic:presentation::AudioControlMode::Manual);
    else if(field=="audioMixMode")accepted=runtime_->SetAudioMixMode(value=="exclusive"?presentation::AudioMixMode::Exclusive:presentation::AudioMixMode::Mix);
    const auto after=runtime_->CaptureControlSnapshot().presentation;
    const bool changed=before.layoutMode!=after.layoutMode || before.audioControlMode!=after.audioControlMode || before.audioMixMode!=after.audioMixMode;
    return {accepted,changed,accepted?Status::success():Status::unavailable(),accepted?"INTENT_APPLIED":"CONTROL_FAILED","notApplicable"};
}
} // namespace nearcast::control
