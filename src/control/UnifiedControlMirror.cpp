#include "control/UnifiedControlMirror.h"
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace nearcast::control {
namespace {
std::uint64_t Decimal(const ControlJson& value) {
    const auto n=axent::control::parse_decimal_uint64(value.get<std::string>());
    if(!n)throw std::invalid_argument("noncanonical cursor");return *n;
}
const std::map<std::string,std::string> Sections={{"cast.receiversChanged","receivers"},{"cast.sessionsChanged","sessions"},
    {"cast.presentationChanged","presentation"},{"cast.audioPolicyChanged","audioPolicy"},{"cast.windowChanged","window"},{"cast.airplayChanged","airplay"}};
}
UnifiedControlMirror::UnifiedControlMirror(std::size_t events,std::size_t bytes):maxEvents_(events),maxBytes_(bytes){BeginSync();}
void UnifiedControlMirror::BeginSync(){syncing_=true;buffer_.clear();bytes_=0;parts_=ControlJson::array();}
bool UnifiedControlMirror::Fail(){BeginSync();model_=ControlJson::object();return false;}
bool UnifiedControlMirror::InstallSnapshot(ControlJson snapshot) {
    try {
        if(!axent::control::validate_payload("cast.getStatus",axent::control::PayloadRole::Response,snapshot))return Fail();
        for(const auto* key:{"controlSync","receivers","sessions","presentation","audioPolicy","window","presentationSettings"})if(!snapshot.contains(key))return Fail();
        if(snapshot.dump().size()>maxBytes_)return Fail();
        const auto& context=snapshot.at("controlSync");if(context.at("controlVersion")!=1)return Fail();
        sequence_=Decimal(context.at("eventSequence"));revision_=Decimal(context.at("revision"));
        settingsSequence_=Decimal(snapshot.at("presentationSettings").at("settingsEventSequence"));
        model_=std::move(snapshot);parts_=ControlJson::array();syncing_=false;
        const auto buffered=std::move(buffer_);buffer_.clear();bytes_=0;
        for(const auto& event:buffered)if(!Apply(event))return false;
        return true;
    } catch(...) {return Fail();}
}
bool UnifiedControlMirror::Receive(UnifiedControlEvent event) {
    try {
        if(event.name!="cast.presentationSettingsChanged" && event.name!="cast.controlOperationChanged" && !Sections.count(event.name))return true;
        if(!axent::control::validate_payload(event.name,axent::control::PayloadRole::Event,event.data))return Fail();
        const auto size=event.data.dump().size()+event.name.size();
        if(size>maxBytes_)return Fail();
        if(syncing_) {
            if(buffer_.size()>=maxEvents_ || bytes_>maxBytes_-size)return Fail();
            bytes_+=size;buffer_.push_back(std::move(event));return true;
        }
        return Apply(event);
    } catch(...) {return Fail();}
}
bool UnifiedControlMirror::Apply(const UnifiedControlEvent& event) {
    const bool settings=event.name=="cast.presentationSettingsChanged";
    const auto& context=event.data.at(settings?"settingsContext":event.name=="cast.windowChanged"?"controlContext":"context");
    if(context.at("controlVersion")!=1 || context.at("runtimeInstanceId")!=model_.at("controlSync").at("runtimeInstanceId"))return Fail();
    if(settings) {
        const auto seq=Decimal(context.at("settingsEventSequence"));if(seq<=settingsSequence_)return true;
        if(settingsSequence_==UINT64_MAX || seq!=settingsSequence_+1)return Fail();
        const auto& state=event.data.at("settings");
        if(state.at("settingsRevision")!=context.at("settingsRevision") || state.at("settingsEventSequence")!=context.at("settingsEventSequence") ||
            Decimal(state.at("settingsRevision"))<Decimal(model_.at("presentationSettings").at("settingsRevision")))return Fail();
        model_["presentationSettings"]=state;settingsSequence_=seq;return true;
    }
    const auto seq=Decimal(context.at("eventSequence"));if(seq<=sequence_)return true;
    const auto first=Decimal(context.at("batchId")),rev=Decimal(context.at("revision"));
    const auto index=context.at("partIndex").get<std::uint64_t>(),count=context.at("partCount").get<std::uint64_t>();
    if(!count || count>maxEvents_ || index>=count || first>UINT64_MAX-index || seq!=first+index || rev<revision_)return Fail();
    if(parts_.empty()) {
        if(index || sequence_==UINT64_MAX || first!=sequence_+1)return Fail();
        batch_=first;partCount_=count;partRevision_=rev;
    }
    if(first!=batch_ || count!=partCount_ || rev!=partRevision_)return Fail();
    const ControlJson item={{"name",event.name},{"data",event.data}};
    if(index<parts_.size())return parts_[index]==item?true:Fail();
    if(index!=parts_.size())return Fail();
    if(parts_.dump().size()+item.dump().size()>maxBytes_)return Fail();
    parts_.push_back(item);if(parts_.size()!=partCount_)return true;
    auto next=model_;std::set<std::string> seen;
    for(const auto& part:parts_) {
        const auto name=part.at("name").get<std::string>();const auto& data=part.at("data");
        if(!seen.insert(name).second)return Fail();
        if(name=="cast.controlOperationChanged")continue; // Operation queries are keyed separately from the state model.
        const auto section=Sections.find(name);if(section==Sections.end())return Fail();
        next[section->second]=data.at(name=="cast.windowChanged"?"state":section->second);
    }
    sequence_=seq;revision_=rev;next["controlSync"]={{"controlVersion",1},{"runtimeInstanceId",context.at("runtimeInstanceId")},
        {"eventSequence",std::to_string(seq)},{"revision",std::to_string(rev)}};
    model_=std::move(next);parts_=ControlJson::array();return true;
}
bool UnifiedControlMirror::PoliciesAligned()const {
    if(syncing_ || !parts_.empty())return false;
    const auto& settings=model_.at("presentationSettings");
    return !settings.contains("appliedControlRevision") || revision_>=Decimal(settings.at("appliedControlRevision"));
}
} // namespace nearcast::control
