#pragma once
#include <string>
#include <string_view>

namespace nearcast::ui {
enum class UiLanguage { English, Chinese, ChineseTraditional, Japanese, German };
UiLanguage UiLanguageForTag(std::string_view tag);
UiLanguage SystemUiLanguage();
const char* UiLanguageTag(UiLanguage language);
std::string ReceiverText(UiLanguage language, const std::string& key, std::string_view value = {});
enum class InputControlNoticePhase { Starting, Interrupted, ReleaseUnconfirmed };
const char* InputControlKnownNoticeKey(std::string_view reason);
const char* InputControlNoticeKey(std::string_view reason, InputControlNoticePhase phase);
std::string InputControlNoticeText(std::string_view reason, UiLanguage language,
    InputControlNoticePhase phase = InputControlNoticePhase::Starting);
std::string TouchbackUnavailableText(UiLanguage language, std::string_view firmwareUpgrade, bool firmwareUnknown);
// The native page receives the very same catalog as native notifications.
std::wstring ReceiverLocalizationScript();
}
