#include "control/PresentationSettingsStore.h"
#include "axent/control/control_contract.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <mutex>
#include <set>

namespace nearcast::control {
namespace {
using Json = nlohmann::json;
std::string Fingerprint(const std::string& bytes) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::array<unsigned char,32> result{};
    if (BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0) < 0) return {};
    if (BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm,0);return {};
    }
    const bool ok = BCryptHashData(hash,reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
        static_cast<ULONG>(bytes.size()),0) >= 0 && BCryptFinishHash(hash,result.data(),32,0) >= 0;
    BCryptDestroyHash(hash);BCryptCloseAlgorithmProvider(algorithm,0);
    if(!ok)return {};
    constexpr char digits[]="0123456789abcdef";std::string text;
    for(auto b:result){text.push_back(digits[b>>4]);text.push_back(digits[b&15]);}return text;
}

class FileStore final : public IPresentationSettingsStore {
public:
    explicit FileStore(std::filesystem::path path):path_(std::move(path)) {
        std::error_code error;
        std::filesystem::create_directories(path_.parent_path(),error);
        if(error)return;
        auto lock=path_;lock+=L".lock";
        lease_=CreateFileW(lock.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    }
    ~FileStore() override {if(lease_!=INVALID_HANDLE_VALUE)CloseHandle(lease_);}
    SettingsStoreObservation Read() override {
        std::lock_guard<std::mutex> lock(mutex_);return ReadLocked();
    }
    SettingsSaveResult Save(const std::string& field,const Json& value,const std::string& expected) override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto observed=ReadLocked();
        if(lease_==INVALID_HANDLE_VALUE)return {SettingsSaveStatus::Busy,observed};
        if(observed.identity!=expected)return {SettingsSaveStatus::ExternalChanged,observed};
        if((observed.state!="absent" && observed.state!="loaded") || !IsPresentationSettingValue(field,value))
            return {SettingsSaveStatus::Failed,observed};
        if(observed.overrides.contains(field) && observed.overrides.at(field)==value)
            return {SettingsSaveStatus::Unchanged,observed};
        if(observed.revision==std::numeric_limits<std::uint64_t>::max())return {SettingsSaveStatus::Failed,observed};
        auto overrides=observed.overrides;overrides[field]=value;
        const auto revision=observed.revision.value_or(0)+1;
        const bool meeting=overrides.contains("presentationAutoEnter")||overrides.contains("presentationMode")||
            overrides.contains("presentationSidebar")||overrides.contains("presentationAudioFollow")||overrides.contains("presentationFocusOnDoubleClick")||overrides.contains("presentationGridOnDoubleClick");
        const auto bytes=Json{{"settingsSchemaVersion",meeting?2:1},{"storeRevision",std::to_string(revision)},
            {"overrides",overrides}}.dump(2)+"\n";
        auto temporary=path_;temporary+=L".pending";
        HANDLE file=CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file==INVALID_HANDLE_VALUE)return {SettingsSaveStatus::Failed,observed};
        DWORD written=0;
        const bool writtenOk=WriteFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr) &&
            written==bytes.size() && FlushFileBuffers(file);
        CloseHandle(file);
        // Recheck after slow I/O; a non-cooperating editor must not have its
        // newer content overwritten by a transaction admitted earlier.
        const auto latest=ReadLocked();
        if(latest.identity!=expected) {DeleteFileW(temporary.c_str());return {SettingsSaveStatus::ExternalChanged,latest};}
        if(!writtenOk || !MoveFileExW(temporary.c_str(),path_.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(temporary.c_str());return {SettingsSaveStatus::Failed,observed};
        }
        auto saved=ReadLocked();
        if(saved.state!="loaded" || saved.revision!=revision || saved.overrides!=overrides)
            return {SettingsSaveStatus::ExternalChanged,saved};
        saved.state="saved";
        return {SettingsSaveStatus::Stored,saved};
    }
private:
    SettingsStoreObservation ReadLocked() {
        SettingsStoreObservation result;result.writable=lease_!=INVALID_HANDLE_VALUE;
        const auto file=CreateFileW(path_.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file==INVALID_HANDLE_VALUE) {
            result.state=GetLastError()==ERROR_FILE_NOT_FOUND?"absent":"unavailable";
            result.identity=result.state=="absent"?"absent":"unavailable";return result;
        }
        LARGE_INTEGER size{};
        if(!GetFileSizeEx(file,&size) || size.QuadPart>65536 || size.QuadPart<0) {
            CloseHandle(file);result.state="invalid";result.identity="oversize";return result;
        }
        std::string bytes(static_cast<std::size_t>(size.QuadPart),'\0');DWORD read=0;
        const bool ok=ReadFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&read,nullptr) && read==bytes.size();
        CloseHandle(file);
        if(!ok){result.state="unavailable";result.identity="unavailable";return result;}
        result.identity=Fingerprint(bytes);
        if(result.identity.empty()){result.state="unavailable";return result;}
        result.state="invalid";
        try {
            const auto json=Json::parse(bytes);
            if(!json.is_object() || !json.contains("settingsSchemaVersion") || !json["settingsSchemaVersion"].is_number_integer() || (json["settingsSchemaVersion"]!=1&&json["settingsSchemaVersion"]!=2) ||
                !json.contains("storeRevision") || !json["storeRevision"].is_string() ||
                !json.contains("overrides") || !json["overrides"].is_object())return result;
            for(const auto& item:json.items())
                if(item.key()!="settingsSchemaVersion" && item.key()!="storeRevision" && item.key()!="overrides")return result;
            const auto revision=axent::control::parse_decimal_uint64(json["storeRevision"].get<std::string>());
            if(!revision)return result;
            for(const auto& item:json["overrides"].items())if(!IsPresentationSettingValue(item.key(),item.value()))return result;
            result.state="loaded";result.overrides=json["overrides"];result.revision=*revision;
        } catch(...) {}
        return result;
    }
    std::filesystem::path path_;
    HANDLE lease_=INVALID_HANDLE_VALUE;
    std::mutex mutex_;
};
}

bool IsPresentationSettingValue(const std::string& field,const Json& value) {
    if(field=="presentationAutoEnter"||field=="presentationAudioFollow"||field=="presentationFocusOnDoubleClick"||field=="presentationGridOnDoubleClick")return value.is_boolean();
    if(field=="presentationMode")return value=="manual"||value=="automatic";
    if(field=="presentationSidebar")return value=="left"||value=="right";
    if(field=="contentAdaptation")return value=="fixed" || value=="auto-fit";
    if(field=="layoutMode")return value=="grid" || value=="presentation";
    if(field=="audioControlMode")return value=="automatic" || value=="manual";
    if(field=="audioMixMode")return value=="exclusive" || value=="mix";
    if(field=="profileHint")return value=="legacy" || value=="unified";
    if(field=="capacity") {
        if(!value.is_number_unsigned() && (!value.is_number_integer() || value.get<std::int64_t>()<1))return false;
        if(!value.is_number_integer())return false;
        const auto n=value.get<std::uint64_t>();return n==1 || n==2 || n==4 || n==9 || n==16;
    }
    if(field=="enabledProtocols") {
        if(!value.is_array())return false;
        std::set<std::string> unique;
        for(const auto& v:value) {
            if(!v.is_string() || (v!="hid" && v!="airplay" && v!="webcast") ||
                !unique.insert(v.get<std::string>()).second)return false;
        }
        return true;
    }
    if(field=="canvasMode")return value=="adaptive"||value=="fixed";
    if(field=="baseWidth"||field=="baseHeight"||field=="maxWidth"||field=="maxHeight") {
        if(!value.is_number_unsigned() && (!value.is_number_integer() || value.get<std::int64_t>()<1))return false;
        const auto n=value.get<std::uint64_t>();return n>=1&&n<=16384;
    }
    return false;
}
std::shared_ptr<IPresentationSettingsStore> OpenPresentationSettingsStore(const std::filesystem::path& path) {
    return std::make_shared<FileStore>(path);
}
} // namespace nearcast::control
