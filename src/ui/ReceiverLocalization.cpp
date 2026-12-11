#include "ui/ReceiverLocalization.h"
#include "ReceiverUiCatalog.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#ifdef _WIN32
#include <windows.h>
#endif

namespace nearcast::ui {
namespace {
const nlohmann::json& catalog() {
    static const auto value = nlohmann::json::parse(ReceiverUiCatalogJson);
    return value;
}
}
UiLanguage UiLanguageForTag(std::string_view tag) {
    std::string primary(tag.substr(0, tag.find_first_of("-_")));
    std::transform(primary.begin(), primary.end(), primary.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (primary == "zh") {
        bool traditionalRegion=false;
        for(auto at=tag.find_first_of("-_");at!=std::string_view::npos;){
            const auto next=tag.find_first_of("-_",at+1);
            std::string part(tag.substr(at+1,next==std::string_view::npos?next:next-at-1));
            std::transform(part.begin(),part.end(),part.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            if(part=="hans")return UiLanguage::Chinese;
            if(part=="hant")return UiLanguage::ChineseTraditional;
            traditionalRegion=traditionalRegion||part=="tw"||part=="hk"||part=="mo";
            at=next;
        }
        return traditionalRegion?UiLanguage::ChineseTraditional:UiLanguage::Chinese;
    }
    if (primary == "ja") return UiLanguage::Japanese;
    if (primary == "de") return UiLanguage::German;
    return UiLanguage::English;
}
UiLanguage SystemUiLanguage() {
#ifdef _WIN32
    // Display language, rather than the regional number/date locale or browser preference.
    const auto language=GetUserDefaultUILanguage();
    switch (PRIMARYLANGID(language)) {
    case LANG_CHINESE:
        return SUBLANGID(language)==SUBLANG_CHINESE_TRADITIONAL||SUBLANGID(language)==SUBLANG_CHINESE_HONGKONG||SUBLANGID(language)==SUBLANG_CHINESE_MACAU
            ?UiLanguage::ChineseTraditional:UiLanguage::Chinese;
    case LANG_JAPANESE: return UiLanguage::Japanese;
    case LANG_GERMAN: return UiLanguage::German;
    }
#endif
    return UiLanguage::English;
}
const char* UiLanguageTag(UiLanguage language) {
    switch (language) {
    case UiLanguage::Chinese: return "zh";
    case UiLanguage::ChineseTraditional: return "zh-Hant";
    case UiLanguage::Japanese: return "ja";
    case UiLanguage::German: return "de";
    default: return "en";
    }
}
std::string ReceiverText(UiLanguage language, const std::string& key, std::string_view value) {
    const auto& table = catalog().at(UiLanguageTag(language));
    auto text = table.value(key, catalog().at("en").value(key, key));
    for (const std::string_view field : {"{source}", "{device}"}) {
        const auto at = text.find(field);
        if (at != std::string::npos) {
            text.replace(at, field.size(), value);
            break;
        }
    }
    return text;
}
const char* InputControlKnownNoticeKey(std::string_view reason)
{
    if (reason == "INPUT_PERMISSION_TIMEOUT") return "noticePermissionTimeout";
    if (reason == "INPUT_PERMISSION_DENIED") return "noticePermissionDenied";
    if (reason == "LOCAL_INPUT_DISABLED") return "noticeLocalInputDisabled";
    if (reason == "INPUT_CONNECTION_LOST") return "noticeInputConnectionLost";
    return nullptr;
}
const char* InputControlNoticeKey(std::string_view reason, InputControlNoticePhase phase)
{
    if (const auto* key = InputControlKnownNoticeKey(reason)) return key;
    switch (phase) {
        case InputControlNoticePhase::Interrupted: return "noticeControlInterrupted";
        case InputControlNoticePhase::ReleaseUnconfirmed: return "noticeControlReleaseUnconfirmed";
        default: return "noticeControlNotStarted";
    }
}
std::string InputControlNoticeText(std::string_view reason, UiLanguage language, InputControlNoticePhase phase)
{
    return ReceiverText(language, InputControlNoticeKey(reason, phase));
}
std::string TouchbackUnavailableText(UiLanguage language, std::string_view firmwareUpgrade, bool firmwareUnknown)
{
    if (!firmwareUpgrade.empty()) return std::string(firmwareUpgrade);
    return ReceiverText(language, firmwareUnknown ? "noticeTouchbackFirmwareUnknown" : "noticeSourceUnsupported");
}
std::wstring ReceiverLocalizationScript() {
    // ASCII JSON escapes keep the wide page literal and UTF-8 native catalog identical.
    const auto json = catalog().dump(-1, ' ', true);
    return L"const receiverUiCatalog=" + std::wstring(json.begin(), json.end()) + LR"JS(;
const rxLanguageFor=tag=>{const parts=String(tag||'').toLowerCase().split(/[-_]/),code=parts[0];if(code==='zh'){if(parts.includes('hans'))return 'zh';if(parts.includes('hant')||parts.some(p=>['tw','hk','mo'].includes(p)))return 'zh-Hant';}return ['en','zh','ja','de'].includes(code)?code:'en';};
let rxLocale=rxLanguageFor(navigator.languages?.[0]||navigator.language);
const rxText=(key,source='')=>(receiverUiCatalog[rxLocale]?.[key]??receiverUiCatalog.en[key]??key).replace('{source}',source);
)JS";
}
}
