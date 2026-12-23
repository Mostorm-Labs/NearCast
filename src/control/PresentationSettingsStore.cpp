#include "control/PresentationSettingsStore.h"
#include "axent/control/control_contract.hpp"
#include "presentation/PresentationCanvasLimits.h"
#include <windows.h>
#include <shlobj.h>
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
constexpr std::uint32_t kLegacyCanvasDimensionLimit = 16384;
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

struct FileSnapshot {
    SettingsStoreObservation observation;
    std::string bytes;
    bool newerSchema = false;
    bool canvasNormalized = false;
};

std::filesystem::path BackupPath(std::filesystem::path path) {
    path+=L".bak";
    return path;
}

bool RegularFile(HANDLE file) {
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    return GetFileInformationByHandleEx(file,FileAttributeTagInfo,&attributes,sizeof(attributes)) &&
        !(attributes.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}
bool PlainSettingsPath(const std::filesystem::path& path) {
    if(!path.is_absolute())return false;
    for(auto dir=path.parent_path();dir!=dir.root_path();dir=dir.parent_path()) {
        const auto attributes=GetFileAttributesW(dir.c_str());
        if(attributes!=INVALID_FILE_ATTRIBUTES &&
           (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)))return false;
    }
    return true;
}

bool ValidCanvasDimension(const Json& value, std::uint32_t limit) {
    if(!value.is_number_unsigned() && (!value.is_number_integer() || value.get<std::int64_t>()<1))return false;
    const auto dimension=value.get<std::uint64_t>();
    return dimension>=1 && dimension<=limit;
}

constexpr int kControlEndpointSettingsSchema = 4;
constexpr int kTouchbackMasterSettingsSchema = 5;
constexpr int kAutoTouchbackSettingsSchema = 6;

bool ValidSettings(const Json& settings, int schema, bool readLegacyCanvas=false) {
    if(!settings.is_object())return false;
    for(const auto& [field,value]:settings.items()) {
        if(field=="presentationAutoTouchback"&&schema<kAutoTouchbackSettingsSchema)return false;
        if(readLegacyCanvas && presentation::CanvasDimensionLimit(field)) {
            if(!ValidCanvasDimension(value,kLegacyCanvasDimensionLimit))return false;
            continue;
        }
        if(!IsPresentationSettingValue(field,value) &&
           !(schema>=3 && IsAirPlayPreferenceValue(field,value)) &&
           !(schema>=kControlEndpointSettingsSchema && IsReceiverControlPreferenceValue(field,value)) &&
           !(schema>=kTouchbackMasterSettingsSchema && field==kTouchbackMasterPreference && value.is_boolean()))return false;
    }
    const auto maxWidth=readLegacyCanvas?kLegacyCanvasDimensionLimit:presentation::kCanvasMaxWidth;
    const auto maxHeight=readLegacyCanvas?kLegacyCanvasDimensionLimit:presentation::kCanvasMaxHeight;
    // The runtime fits inherited base dimensions within any saved limits.
    return settings.value("baseWidth",1u)<=settings.value("maxWidth",maxWidth) &&
        settings.value("baseHeight",1u)<=settings.value("maxHeight",maxHeight);
}

FileSnapshot ReadFileSnapshot(const std::filesystem::path& path) {
    FileSnapshot snapshot;
    auto& result=snapshot.observation;
    if(path.empty()) {result.state="unavailable";return snapshot;}
    const auto file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
        OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(file==INVALID_HANDLE_VALUE) {
        const auto error=GetLastError();
        result.state=error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND?"absent":"unavailable";
        result.identity=result.state;
        return snapshot;
    }
    LARGE_INTEGER size{};
    if(!RegularFile(file) || !GetFileSizeEx(file,&size) || size.QuadPart>65536 || size.QuadPart<0) {
        CloseHandle(file);result.state="invalid";result.identity="invalid-file";return snapshot;
    }
    snapshot.bytes.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read=0;
    const bool ok=ReadFile(file,snapshot.bytes.data(),static_cast<DWORD>(snapshot.bytes.size()),&read,nullptr) &&
        read==snapshot.bytes.size();
    CloseHandle(file);
    if(!ok){result.state="unavailable";result.identity="unavailable";return snapshot;}
    result.identity=Fingerprint(snapshot.bytes);
    if(result.identity.empty()){result.state="unavailable";return snapshot;}
    result.state="invalid";
    try {
        const auto json=Json::parse(snapshot.bytes);
        if(!json.is_object() || !json.contains("settingsSchemaVersion") ||
            !json["settingsSchemaVersion"].is_number_integer())return snapshot;
        auto schema=json.at("settingsSchemaVersion");
        if(schema>kAutoTouchbackSettingsSchema){snapshot.newerSchema=true;return snapshot;}
        if(schema<1 || json.size()!=3 ||
           !json.contains("storeRevision") || !json["storeRevision"].is_string() ||
           !json.contains("overrides") || !ValidSettings(json["overrides"],schema.get<int>(),true))return snapshot;
        const auto revision=axent::control::parse_decimal_uint64(json["storeRevision"].get<std::string>());
        if(!revision)return snapshot;
        result.state="loaded";result.overrides=json["overrides"];result.revision=*revision;
        // Older stores may carry a larger canvas. Retain the file and its
        // revision until an explicit save, while loading usable preferences.
        for(auto& [field,value]:result.overrides.items()) {
            const auto limit=presentation::CanvasDimensionLimit(field);
            if(limit && value.get<std::uint64_t>()>limit) {
                value=limit;
                snapshot.canvasNormalized=true;
            }
        }
    } catch(const Json::exception&) {}
    return snapshot;
}

struct StoreSnapshot {
    FileSnapshot primary, backup;
    SettingsStoreObservation Observation(bool ownsLease) const {
        auto result=primary.observation;
        const bool canUseBackup=!primary.newerSchema && backup.observation.state=="loaded";
        if(canUseBackup && (result.state=="absent" || result.state=="invalid")) {
            result=backup.observation;
            result.recoveredFromBackup=true;
        }
        if(canUseBackup)result.identity=primary.observation.identity+":"+backup.observation.identity;
        result.backupAvailable=canUseBackup;
        result.writable=ownsLease && !primary.newerSchema && !backup.newerSchema && result.state!="unavailable";
        return result;
    }
};

StoreSnapshot ReadStore(const std::filesystem::path& path) {
    if(!PlainSettingsPath(path))return {ReadFileSnapshot({}),{}};
    return {ReadFileSnapshot(path),ReadFileSnapshot(BackupPath(path))};
}

// The temporary file and destination are siblings on the same volume.
bool StageFile(const std::filesystem::path& path, const std::string& bytes) {
    const auto file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)return false;
    DWORD written=0;
    const bool ok=WriteFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr) &&
        written==bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if(!ok)DeleteFileW(path.c_str());
    return ok;
}

bool ReplaceStagedFile(const std::filesystem::path& temporary, const std::filesystem::path& destination) {
    if(MoveFileExW(temporary.c_str(),destination.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return true;
    DeleteFileW(temporary.c_str());
    return false;
}

class FileStore final : public IPresentationSettingsStore {
public:
    explicit FileStore(std::filesystem::path path):path_(std::move(path)) {
        if(!PlainSettingsPath(path_))return;
        std::error_code error;
        std::filesystem::create_directories(path_.parent_path(),error);
        if(error)return;
        auto lock=path_;lock+=L".lock";
        lease_=CreateFileW(lock.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(lease_!=INVALID_HANDLE_VALUE && !RegularFile(lease_)) {
            CloseHandle(lease_);lease_=INVALID_HANDLE_VALUE;
        }
        if(OwnsLease()) {
            auto temporary=path_;temporary+=L".pending";DeleteFileW(temporary.c_str());
            temporary=BackupPath(path_);temporary+=L".pending";DeleteFileW(temporary.c_str());
        }
    }
    ~FileStore() override {if(lease_!=INVALID_HANDLE_VALUE)CloseHandle(lease_);}
    SettingsStoreObservation Read() override {
        std::lock_guard<std::mutex> lock(mutex_);
        return ReadStore(path_).Observation(OwnsLease());
    }
    SettingsSaveResult Save(const std::string& field,const Json& value,const std::string& expected) override {
        return SavePatch(Json{{field,value}},expected);
    }
    SettingsSaveResult SavePatch(const Json& patch,const std::string& expected) override {
        return Write(patch,std::nullopt,expected);
    }
    SettingsSaveResult Restore(SettingsRestoreSource source,const std::string& expected) override {
        return Write(Json::object(),source,expected);
    }
private:
    bool OwnsLease() const {return lease_!=INVALID_HANDLE_VALUE;}
    SettingsSaveResult Write(const Json& patch,std::optional<SettingsRestoreSource> restore,const std::string& expected) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto files=ReadStore(path_);
        auto observed=files.Observation(OwnsLease());
        if(!OwnsLease())return {SettingsSaveStatus::Busy,observed};
        if(observed.identity!=expected)return {SettingsSaveStatus::ExternalChanged,observed};
        if(!observed.writable || (!restore && observed.state!="absent" && observed.state!="loaded") ||
            (!restore && (!patch.is_object() || patch.empty())) ||
            (restore==SettingsRestoreSource::Backup && !observed.backupAvailable))
            return {SettingsSaveStatus::Failed,observed};

        auto overrides=observed.overrides;
        if(restore==SettingsRestoreSource::Defaults)overrides=Json::object();
        else if(restore==SettingsRestoreSource::Backup)overrides=files.backup.observation.overrides;
        else overrides.update(patch);
        // Write the oldest schema that supports every saved preference.
        const bool hasControlEndpoint=overrides.contains("controlPort") || overrides.contains("controlListenOnLan");
        const auto schema=overrides.contains("presentationAutoTouchback") ? kAutoTouchbackSettingsSchema :
            overrides.contains(kTouchbackMasterPreference) ? kTouchbackMasterSettingsSchema :
            hasControlEndpoint ? kControlEndpointSettingsSchema : 3;
        if(!ValidSettings(overrides,schema))return {SettingsSaveStatus::Failed,observed};
        if(overrides==observed.overrides && !observed.recoveredFromBackup && !files.primary.canvasNormalized &&
           (observed.state=="loaded" || observed.state=="absent"))
            return {SettingsSaveStatus::Unchanged,observed};

        const auto previousRevision=std::max(observed.revision.value_or(0),files.backup.observation.revision.value_or(0));
        if(previousRevision==std::numeric_limits<std::uint64_t>::max())return {SettingsSaveStatus::Failed,observed};
        const auto revision=previousRevision+1;
        const auto bytes=Json{{"settingsSchemaVersion",schema},{"storeRevision",std::to_string(revision)},
            {"overrides",overrides}}.dump(2)+"\n";

        // A staged file is never read as a settings source.
        auto temporary=path_;temporary+=L".pending";
        if(!StageFile(temporary,bytes))return {SettingsSaveStatus::Failed,observed};

        const auto latest=ReadStore(path_).Observation(true);
        if(latest.identity!=expected) {
            DeleteFileW(temporary.c_str());return {SettingsSaveStatus::ExternalChanged,latest};
        }
        if(files.primary.observation.state=="loaded") {
            const auto backup=BackupPath(path_);
            auto backupTemporary=backup;backupTemporary+=L".pending";
            if(!StageFile(backupTemporary,files.primary.bytes) || !ReplaceStagedFile(backupTemporary,backup)) {
                DeleteFileW(temporary.c_str());return {SettingsSaveStatus::Failed,observed};
            }
        }
        // Recheck the primary after the backup I/O before committing.
        if(ReadFileSnapshot(path_).observation.identity!=files.primary.observation.identity) {
            DeleteFileW(temporary.c_str());
            return {SettingsSaveStatus::ExternalChanged,ReadStore(path_).Observation(true)};
        }
        if(!ReplaceStagedFile(temporary,path_))return {SettingsSaveStatus::Failed,ReadStore(path_).Observation(true)};
        auto saved=ReadStore(path_).Observation(true);
        if(saved.state!="loaded" || saved.recoveredFromBackup || saved.revision!=revision || saved.overrides!=overrides)
            return {SettingsSaveStatus::ExternalChanged,saved};
        saved.state="saved";
        return {SettingsSaveStatus::Stored,saved};
    }
    std::filesystem::path path_;
    HANDLE lease_=INVALID_HANDLE_VALUE;
    std::mutex mutex_;
};
}

bool IsTopBarVisibilityField(const std::string& field){
    return std::find(std::begin(kTopBarVisibilityFields),std::end(kTopBarVisibilityFields),field)!=std::end(kTopBarVisibilityFields);
}
bool IsPresentationSettingValue(const std::string& field,const Json& value) {
    if(field=="topBarTrigger")return value=="none"||value=="top-click"||value=="canvas-click"||value=="always";
    if(IsTopBarVisibilityField(field))return value.is_boolean();
    if(field=="startupWindowMode")return value=="fullscreen"||value=="windowed";
    if(field=="presentationAutoEnter"||field=="presentationAutoTouchback"||field=="presentationAudioFollow"||field=="presentationFocusOnDoubleClick"||field=="presentationGridOnDoubleClick")return value.is_boolean();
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
    if(const auto limit=presentation::CanvasDimensionLimit(field))return ValidCanvasDimension(value,limit);
    return false;
}
std::shared_ptr<IPresentationSettingsStore> OpenPresentationSettingsStore(const std::filesystem::path& path) {
    if(path.empty())return {};
    return std::make_shared<FileStore>(path);
}
SettingsStoreObservation ReadPresentationSettingsFile(const std::filesystem::path& path) {
    return ReadStore(path).Observation(false);
}
std::filesystem::path ReceiverSettingsFilePath() {
    // Isolate development runs and integration tests from the installed RX.
    std::wstring overridePath(32768,L'\0');
    const auto length=GetEnvironmentVariableW(L"NEARCAST_RX_SETTINGS_FILE",overridePath.data(),static_cast<DWORD>(overridePath.size()));
    if(length) {
        if(length>=overridePath.size())return {};
        overridePath.resize(length);
        const std::filesystem::path path(overridePath);
        return path.is_absolute()?path:std::filesystem::path{};
    }
    PWSTR raw=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData,0,nullptr,&raw)) || !raw) {
        CoTaskMemFree(raw);return {};
    }
    const std::filesystem::path root(raw);
    CoTaskMemFree(raw);
    return root/L"NearCast"/L"Settings"/L"receiver-settings.json";
}
bool IsAirPlayPreferenceValue(const std::string& field,const Json& value) {
    if(field=="airplayRandomPassword")return value.is_boolean();
    if(field!="airplayName" || !value.is_string())return false;
    const auto& name=value.get_ref<const std::string&>();
    return name.size()<=63 && std::none_of(name.begin(),name.end(),[](unsigned char c){return c<32 || c==127;}) &&
        (name.empty() || MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,name.data(),static_cast<int>(name.size()),nullptr,0)>0);
}
bool IsReceiverControlPreferenceValue(const std::string& field,const Json& value) {
    if(field=="controlPort")return value.is_number_integer() && value>=1 && value<=65535;
    return field=="controlListenOnLan" && value.is_boolean();
}
ReceiverControlEndpoint ResolveReceiverControlEndpoint(const SettingsStoreObservation& stored,
    std::optional<std::uint16_t> portOverride,const std::optional<std::string>& bindOverride) {
    return {portOverride.value_or(stored.overrides.value("controlPort",kDefaultReceiverControlPort)),
        bindOverride.value_or(stored.overrides.value("controlListenOnLan",false)?"0.0.0.0":"127.0.0.1")};
}
Json ResolveAirPlayPreferences(const SettingsStoreObservation& stored,const Json& startup,bool defaultRandomPassword) {
    Json values={{"airplayName",""},{"airplayRandomPassword",defaultRandomPassword}};
    for(auto& [field,value]:values.items()) {
        if(stored.overrides.contains(field))value=stored.overrides.at(field);
        if(startup.contains(field))value=startup.at(field);
    }
    return values;
}
} // namespace nearcast::control
