#include "casting/UnifiedAppConfiguration.h"
#include "App.h"
#include <windows.h>
#include <shlobj.h>
#include <sddl.h>
#include <aclapi.h>
#include <array>
#include <algorithm>
#include <stdexcept>

namespace nearcast::casting {
namespace {
std::filesystem::path UserDirectory() {
    PWSTR raw=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&raw)))throw std::runtime_error("user data directory unavailable");
    std::filesystem::path path(raw);CoTaskMemFree(raw);return path/L"NearCast";
}
std::string Utf8(const std::wstring& text) {
    if(text.empty())return {};
    const auto size=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    if(!size)throw std::invalid_argument("invalid Unicode option");
    std::string result(size,'\0');WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),result.data(),size,nullptr,nullptr);return result;
}
void ProtectDirectory(const std::filesystem::path& path) {
    std::filesystem::create_directories(path);
    HANDLE token=nullptr;if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))throw std::runtime_error("identity token unavailable");
    DWORD bytes=0;GetTokenInformation(token,TokenUser,nullptr,0,&bytes);std::vector<unsigned char> buffer(bytes);
    const bool read=GetTokenInformation(token,TokenUser,buffer.data(),bytes,&bytes)!=FALSE;CloseHandle(token);
    if(!read)throw std::runtime_error("identity user unavailable");
    LPWSTR sid=nullptr;if(!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid,&sid))throw std::runtime_error("identity SID unavailable");
    const auto sddl=std::wstring(L"D:P(A;OICI;FA;;;")+sid+L")(A;OICI;FA;;;SY)";LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor=nullptr;
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&descriptor,nullptr))throw std::runtime_error("identity ACL unavailable");
    const bool secured=SetFileSecurityW(path.c_str(),DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,descriptor)!=FALSE;
    LocalFree(descriptor);if(!secured)throw std::runtime_error("identity ACL rejected");
}
}
std::filesystem::path AppPresentationSettingsPath(const AppOptions& options) {
    return options.presentationSettingsPath.empty()?UserDirectory()/L"presentation-settings.json":std::filesystem::path(options.presentationSettingsPath);
}
bool SelectUnifiedProfile(const AppOptions& options) {
    if(!options.presentationProfile.empty()) {
        if(options.presentationProfile!="legacy" && options.presentationProfile!="unified")throw std::invalid_argument("invalid presentation profile");
        return options.presentationProfile=="unified";
    }
    const auto observed=control::OpenPresentationSettingsStore(AppPresentationSettingsPath(options))->Read();
    return (observed.state=="loaded" || observed.state=="saved") && observed.overrides.value("profileHint",std::string("legacy"))=="unified";
}
UnifiedCastHostOptions MakeUnifiedAppOptions(const AppOptions& options,int showCommand) {
    if(options.legacyCaptureOptionsExplicit)throw std::invalid_argument("legacy capture options are unsupported by Unified; use presentation startup options");
    if(options.sourceMode!=AppSourceMode::All)throw std::invalid_argument("Unified profile uses --protocols, not --source");
    if(options.airplay.authMode==AirPlayAuthMode::Pin || options.airplay.authMode==AirPlayAuthMode::FixedPassword)
        throw std::invalid_argument("Unified profile supports none or per-connection random password authentication");
    UnifiedCastHostOptions result;result.settingsPath=AppPresentationSettingsPath(options);
    // Host::Start always creates a hidden window. WinMain SW_HIDE controls
    // initial visibility only; it must not disable later admissions/auth UI.
    // Engineering callers can still explicitly set HostOptions::visible=false.
    (void)showCommand;result.visible=true;
    wchar_t handoff[2]{};
    if(GetEnvironmentVariableW(L"NEARCAST_STARTUP_WEBCAST_CODE_STDOUT",handoff,2)==1&&handoff[0]==L'1'){
        const HANDLE output=GetStdHandle(STD_OUTPUT_HANDLE);const auto type=GetFileType(output);
        if(type==FILE_TYPE_PIPE||type==FILE_TYPE_DISK)result.initialWebCastCode=[output](const std::string& code){
            // Explicit local operator handoff only. No AirPlay secret and no
            // log API / durable product telemetry / remote method involved.
            if(code.size()>64||code.empty()||!std::all_of(code.begin(),code.end(),[](unsigned char c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9');}))return;
            const auto line="NEARCAST_INITIAL_WEBCAST_CODE="+code+"\n";DWORD written=0;WriteFile(output,line.data(),static_cast<DWORD>(line.size()),&written,nullptr);
        };
    }
    result.startupOverrides=control::ControlJson::parse(options.presentationStartupOverrides);
    if(!result.startupOverrides.is_object())throw std::invalid_argument("invalid presentation startup overrides");
    // Selecting the Unified implementation is itself the active profile fact.
    result.startupOverrides["profileHint"]="unified";
    result.installationEndpoint=options.installationIdentity.sourceEndpointId;result.controlPort=static_cast<std::uint16_t>(options.controlPort);
    result.controlBindAddress=Utf8(options.controlBindAddress);
    result.airplay.name=Utf8(options.airplay.name);if(result.airplay.name.empty())result.airplay.name="NearCast";
    result.airplay.randomPassword=options.airplay.authMode==AirPlayAuthMode::RandomPassword;
    result.airplay.advertise=true;
    auto protocols=control::DefaultUnifiedControlOptions().defaults.at("enabledProtocols");
    const auto observed=control::OpenPresentationSettingsStore(result.settingsPath)->Read();
    if(observed.state=="loaded" && observed.overrides.contains("enabledProtocols"))protocols=observed.overrides.at("enabledProtocols");
    if(result.startupOverrides.contains("enabledProtocols"))protocols=result.startupOverrides.at("enabledProtocols");
    if(std::find(protocols.begin(),protocols.end(),"airplay")!=protocols.end()) {
    // This product-specific identity is generated by the native service in its
    // own protected directory. Never import the engineering receiver identity.
    const auto identity=UserDirectory()/L"unified-airplay-identity";ProtectDirectory(identity);
    result.airplay.keyFile=(identity/L"receiver.pem").u8string();
    // Native service keeps the key stable; advertised ID derives from a
    // separate local UUID persisted without reading the private key.
    const auto idPath=identity/L"device-id.txt";
    HANDLE file=CreateFileW(idPath.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)throw std::runtime_error("AirPlay identity metadata unavailable");
    LARGE_INTEGER size{};std::array<char,18> id{};DWORD read=0;
    if(!GetFileSizeEx(file,&size) || (size.QuadPart!=0 && size.QuadPart!=17) || !ReadFile(file,id.data(),17,&read,nullptr)) {
        CloseHandle(file);throw std::runtime_error("AirPlay identity metadata invalid");
    }
    if(!read) {
        const auto uuid=control::NewControlUuid();std::string hex;for(const auto c:uuid)if(c!='-')hex.push_back(c);
        result.airplay.receiverDeviceId="02";for(unsigned i=0;i<5;++i)result.airplay.receiverDeviceId+=":"+hex.substr(i*2,2);
        DWORD written=0;const bool ok=WriteFile(file,result.airplay.receiverDeviceId.data(),17,&written,nullptr) && written==17 && FlushFileBuffers(file);
        CloseHandle(file);if(!ok)throw std::runtime_error("AirPlay identity metadata save failed");
    } else {
        CloseHandle(file);if(read!=17)throw std::runtime_error("AirPlay identity metadata invalid");
        result.airplay.receiverDeviceId.assign(id.data(),17);
        for(unsigned i=0;i<17;++i)if(i%3==2?id[i]!=':':!((id[i]>='0'&&id[i]<='9')||(id[i]>='a'&&id[i]<='f')||(id[i]>='A'&&id[i]<='F')))
            throw std::runtime_error("AirPlay identity metadata invalid");
    }
    }
    result.webcast.name=result.airplay.name;
    auto hid=sources::DefaultUnifiedHidReceiverOptions();
    result.hid=std::move(hid);return result;
}
} // namespace nearcast::casting
