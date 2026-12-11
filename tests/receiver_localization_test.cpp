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
    check(InputControlNoticeText("INPUT_PERMISSION_TIMEOUT",UiLanguage::English)=="The remote control request timed out. Request access again.","permission timeout invites a new request");
    check(InputControlNoticeText("INPUT_PERMISSION_TIMEOUT",UiLanguage::Chinese)==u8"反控授权超时，请重新发起请求。","Chinese authorization timeout copy");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::English)=="The sender declined the remote control request.","English permission denied");
    check(InputControlNoticeText("LOCAL_INPUT_DISABLED",UiLanguage::English)=="Remote control was disabled on the sending device.","English local input disabled");
    check(InputControlNoticeText("INPUT_CONNECTION_LOST",UiLanguage::English)=="Remote control disconnected. Turn it on again to reconnect.","English connection loss");
    check(InputControlNoticeText("UNKNOWN_REASON",UiLanguage::English)==u8"Couldn’t turn on remote control. Try again.","a fault during initial opening uses the start failure");
    check(InputControlNoticeText("UNKNOWN_REASON",UiLanguage::English,InputControlNoticePhase::Interrupted)=="Remote control was interrupted. Turn it on again.","a fault after effective input uses the interrupted notice");
    check(InputControlNoticeText("UNKNOWN_REASON",UiLanguage::Chinese,InputControlNoticePhase::ReleaseUnconfirmed)==u8"反控已停止，尚未确认连接已关闭。","closing confirmation has its own notice");
    check(InputControlNoticeText("INPUT_CONNECTION_LOST",UiLanguage::English,InputControlNoticePhase::Interrupted)==ReceiverText(UiLanguage::English,"noticeInputConnectionLost"),"a known reason takes precedence over the phase fallback");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::Chinese)==u8"发送端已拒绝本次反控请求。","Chinese native notice");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::ChineseTraditional)==u8"傳送端已拒絕本次反控請求。","Traditional Chinese native notice");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::Japanese)==u8"送信側がリモート操作のリクエストを拒否しました。","Japanese native notice");
    check(InputControlNoticeText("INPUT_PERMISSION_DENIED",UiLanguage::German)=="Der Sender hat die Fernsteuerungsanfrage abgelehnt.","German native notice");
    check(ReceiverText(UiLanguage::Chinese,"noticeAppleTailTouchback")==u8"Apple 设备的反控支持因系统而异。","Tail toast identifies the Apple device without assuming its operating system");
    check(ReceiverText(UiLanguage::Chinese,"touchbackHelpMac")==u8"在 Mac 上使用 Tail 投屏（macOS 13 及以上）","Mac help identifies the covered display settings versions");
    check(ReceiverText(UiLanguage::Chinese,"noticeSourceUnsupported")==u8"当前投屏无法使用反控。","unavailable sharing copy");
    check(ReceiverText(UiLanguage::Chinese,"noticeTouchbackLimited")==u8"反控已开启，部分操作可能受限。","active input gets a different compatibility notice");
    check(ReceiverText(UiLanguage::Chinese,"noticeControlNotStarted")==u8"未能开启反控，请重试。","generic start rejection is specific to the requested action");
    check(ReceiverText(UiLanguage::Chinese,"noticeTouchbackFirmwareOutdated","Tail")==u8"Tail 固件版本较旧。请将设备接到 NearHub 的 USB 口升级。","firmware warning names the device and USB upgrade path");
    check(ReceiverText(UiLanguage::Chinese,"noticeTouchbackFirmwareUnknown")==u8"未能读取固件版本。如果使用的是旧版设备，请将设备接到 NearHub 的 USB 口检查升级。","unknown firmware uses conditional upgrade guidance");
    const auto na20=ReceiverText(UiLanguage::Chinese,"noticeTouchbackFirmwareOutdated","NA20");
    check(TouchbackUnavailableText(UiLanguage::Chinese,na20,true)==na20,"a confirmed old NA20 takes priority over conditional guidance");
    check(TouchbackUnavailableText(UiLanguage::Chinese,{},true)==ReceiverText(UiLanguage::Chinese,"noticeTouchbackFirmwareUnknown")&&
          TouchbackUnavailableText(UiLanguage::Chinese,{},false)==ReceiverText(UiLanguage::Chinese,"noticeSourceUnsupported"),"unavailable input distinguishes unknown firmware from an unsupported share");
    check(ReceiverText(UiLanguage::English,"noticeTouchbackFirmwareOutdated",ReceiverText(UiLanguage::English,"touchbackFirmwareBoth")).find("NA20 and Tail")!=std::string::npos,"firmware warning can identify both devices");
    check(ReceiverText(UiLanguage::German,"noticeNewSourceJoined","WebCast / AirPlay")=="WebCast / AirPlay ist beigetreten. Doppelklicken Sie, um alle Freigaben anzuzeigen.","source names survive native localized interpolation");
    check(ReceiverText(UiLanguage::English,"unknown-key")=="unknown-key","unknown key remains visible");
    nlohmann::json catalog;std::ifstream(argv[1])>>catalog;
    check(catalog.size()==5,"four languages with both Chinese scripts");
    for(const auto language:{UiLanguage::English,UiLanguage::Chinese,UiLanguage::ChineseTraditional,UiLanguage::Japanese,UiLanguage::German}){
        const auto& table=catalog.at(UiLanguageTag(language));
        check(table.size()==catalog.at("en").size(),"translated catalog must be complete");
        for(const auto& item:catalog.at("en").items())check(table.contains(item.key())&&table.at(item.key()).is_string()&&!table.at(item.key()).get<std::string>().empty(),"missing or empty translation");
        const auto appleNotice=ReceiverText(language,"noticeAppleTailTouchback");
        check(appleNotice.find("Apple")!=std::string::npos&&appleNotice.find("Mac")==std::string::npos&&
              appleNotice.find("macOS")==std::string::npos,"localized Apple toast leaves Mac instructions to the help page");
        const auto iosNotice=ReceiverText(language,"touchbackHelpIosUnavailable");
        check(iosNotice.find("iOS")!=std::string::npos&&iosNotice.find("iPadOS")!=std::string::npos,"each locale names both unsupported operating systems");
    }
    std::cout<<"PASS: native notices, five complete locale entries, source interpolation and English fallback; system language="<<UiLanguageTag(SystemUiLanguage())<<'\n';
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
