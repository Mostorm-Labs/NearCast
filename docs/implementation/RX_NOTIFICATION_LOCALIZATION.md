# RX notification languages

RX notifications support English, Chinese, Japanese and German. Chinese retains
Simplified and Traditional variants. The selected Windows **display language**
owns the choice; unsupported display languages use English, even if a secondary
preferred language is supported. Regional number/date formatting and WebView's
browser preferences do not override the Windows choice.

`SystemUiLanguage()` reads `GetUserDefaultUILanguage()`. Chinese Taiwan, Hong
Kong and Macau select the Traditional catalog; other Chinese locales select
Simplified. Explicit Hans/Hant script tags take precedence over region in page
previews. Regional English, Japanese and German variants use their respective
catalogs. The receiver's private WebView frame carries `locale`; this is a local
presentation field, not an AXTP control or input-stream field.

`resources/ui/receiver-text.json` is the common UTF-8 catalog, embedded at CMake
configure time. Native remote-control notices, source-arrival messages and the
fingerprint popup use the same text as the page's layout/view toasts and source
button hints. The browser-language path exists for a standalone page preview;
a real host frame always has authority. The page sets its document language for
correct font and accessibility behavior.

Coverage includes remote-control permission timeout/denial, sender permission
withdrawal, connection loss, source disconnection, unsupported sources, master
switch gating, unconfirmed requests, generic failures, new source admissions,
Grid/Presentation mode and Focus/Sidebar view messages. Existing notice expiry,
input ownership, control decisions and protocol reason codes are preserved.

Notice text wraps independently from the larger two-line layout/view treatment.
English, Chinese, Japanese and German notices are checked in 520-pixel panels
and narrow 352-pixel panels without changing the 64-pixel toast height.

Add a semantic key to every catalog when extending this surface. Keep protocol
names and dynamic source names out of translations except for the `{source}`
placeholder. Use text content rather than HTML when presenting a translation.

Verification:

- `ReceiverLocalizationTest`: region/script selection, English fallback,
  complete catalogs, native reason mapping and source-name interpolation.
- `PresentationToastLocaleTest`: shipping page in headless Edge, all language
  families and regional variants, long-text bounds, unsupported-language fallback
  and native display-language authority over browser preference.
- `PresentationLayoutSelectorTest`: existing layout interaction and Traditional
  Chinese compatibility.
