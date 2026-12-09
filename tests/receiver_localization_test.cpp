#include "ui/PresentationControls.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace nearcast::ui;
static void check(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
int main(int argc,char** argv){try{
    check(argc==2,"catalog path required");
    const std::vector<std::pair<const char*,UiLanguage>> tags{
        {"en-US",UiLanguage::English},{"zh-CN",UiLanguage::Chinese},{"zh-Hant-TW",UiLanguage::ChineseTraditional},{"zh-HK",UiLanguage::ChineseTraditional},
        {"zh-Hans-HK",UiLanguage::Chinese},{"zh-Hant-CN",UiLanguage::ChineseTraditional},
        {"JA-jp",UiLanguage::Japanese},{"de-CH",UiLanguage::German},{"de_DE",UiLanguage::German},
        {"fr-FR",UiLanguage::English},{"es-MX",UiLanguage::English},{"",UiLanguage::English},
        {"jargon",UiLanguage::English},{"zhfake",UiLanguage::English}};
    for(const auto& [tag,want]:tags)check(UiLanguageForTag(tag)==want,"language tag normalization and fallback");
    check(InputControlNoticeText("INPUT_PERMISSION_TIMEOUT",UiLanguage::English)=="The sender did not respond within 8 seconds. Remote control was denied.","English permission timeout");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::English)=="The sender denied remote control.","English permission denied");
    check(InputControlNoticeText("LOCAL_INPUT_DISABLED",UiLanguage::English)=="The sender turned off remote control.","English local input disabled");
    check(InputControlNoticeText("INPUT_CONNECTION_LOST",UiLanguage::English)=="Remote control disconnected. Turn it on again to reconnect.","English connection loss");
    check(InputControlNoticeText("UNKNOWN_REASON",UiLanguage::English)=="Remote control could not start or was interrupted. Check the sender and connection.","unknown reason uses translated generic notice");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::Chinese)==u8"发送端已拒绝反控。","Chinese native notice");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::ChineseTraditional)==u8"傳送端已拒絕反控。","Traditional Chinese native notice");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::Japanese)==u8"送信側がリモート操作を拒否しました。","Japanese native notice");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::German)=="Der Sender hat die Fernsteuerung abgelehnt.","German native notice");
    check(ReceiverText(UiLanguage::Chinese,"noticeMacTailTouchback")==u8"macOS 反控建议优先使用 NearHub Cast App，或将 Tail 设为主显示器后再使用反控。","macOS Tail toast names both ways to use remote control");
    check(ReceiverText(UiLanguage::Chinese,"noticeUnadaptedTouchback")==u8"该设备反控还没有适配，请慎用。","unadapted platform caution");
    check(ReceiverText(UiLanguage::German,"noticeNewSourceJoined","WebCast / AirPlay")=="WebCast / AirPlay ist beigetreten. Doppelklicken Sie, um alle Freigaben anzuzeigen.","source names survive native localized interpolation");
    check(ReceiverText(UiLanguage::English,"unknown-key")=="unknown-key","unknown key remains visible");
    nlohmann::json catalog;std::ifstream(argv[1])>>catalog;
    check(catalog.size()==5,"four languages with both Chinese scripts");
    for(const auto language:{UiLanguage::English,UiLanguage::Chinese,UiLanguage::ChineseTraditional,UiLanguage::Japanese,UiLanguage::German}){
        const auto& table=catalog.at(UiLanguageTag(language));
        check(table.size()==catalog.at("en").size(),"translated catalog must be complete");
        for(const auto& item:catalog.at("en").items())check(table.contains(item.key())&&table.at(item.key()).is_string()&&!table.at(item.key()).get<std::string>().empty(),"missing or empty translation");
    }
    std::cout<<"PASS: native notices, four complete catalogs, source interpolation and English fallback; system language="<<UiLanguageTag(SystemUiLanguage())<<'\n';
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
