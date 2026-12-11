#pragma once
#include "axent/control/control_contract.hpp"
#include <chrono>
#include <functional>
#include <map>
#include <optional>

namespace nearcast::control {
// Product-owned, serialized on the Unified host lane. Wire IDs and schema
// validation stay behind the Axent public control contract.
class TouchbackControl {
public:
    using Json=nlohmann::json;
    using Result=axent::control::ControlResult;
    std::function<std::optional<Json>(const Json&)> observe;
    std::function<bool(const Json&,bool)> setEnabled;
    std::function<bool(const Json&,const std::string&)> setResolution;
    std::function<void(const Json&)> changed;
    std::function<std::optional<Json>(const Json&)> observeMode;
    std::function<bool(const Json&,const std::string&)> setInputMode;
    std::function<bool(const Json&,const Json&)> setInputOptions;
    std::function<Json()> observeMaster;
    std::function<Result(bool)> setMasterEnabled;
    Result MasterCall(const std::string& method,const Json& params);
    Result ModeCall(const std::string& method,const Json& params);
    std::string runtimeInstanceId;
    bool typedInputReady=false; // Installed data path, independent of an opened stream.
    Result Call(const std::string& method,const Json& params);
    Json Snapshot(const Json& targets);
    void Refresh(const Json& target);
    void ModeChanged(const Json& target);
    void RetainTargets(const Json& targets);
    static Json ProjectState(const Json& observation);
private:
    struct Replay {Json command;Result result;std::chrono::steady_clock::time_point time;};
    std::map<std::string,Replay> replay_;
    std::map<std::string,Json> states_;
    std::map<std::string,std::uint64_t> revisions_;
    Json State(const Json& target);
};
}
