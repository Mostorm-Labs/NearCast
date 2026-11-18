#pragma once
#include <string>
#include <string_view>

namespace nearcast::ui {
enum class UiLanguage { English, Chinese, ChineseTraditional, Japanese, German };
UiLanguage UiLanguageForTag(std::string_view tag);
UiLanguage SystemUiLanguage();
const char* UiLanguageTag(UiLanguage language);
std::string ReceiverText(UiLanguage language, const std::string& key, std::string_view source = {});
std::string InputControlNoticeText(std::string_view reason, UiLanguage language);
// The native page receives the very same catalog as native notifications.
std::wstring ReceiverLocalizationScript();
}
