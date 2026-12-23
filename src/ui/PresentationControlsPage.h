#pragma once
#include "ui/NearHubGlass.h"
#include "TouchbackUiScript.h"
#include "SourceControlAssets.h"
#include "LayoutControlAssets.h"
#include "ui/ReceiverLocalization.h"
#include <string>
namespace nearcast::ui {
inline constexpr wchar_t TouchbackHelpDownloadUrl[]=L"https://nearhub.us/castapp";

// Keep each wide literal below the VS 2022 limit; runtime concatenation
// preserves the page bytes without a single oversized compiler literal.
inline const wchar_t* PresentationControlsPage() { static const auto page=std::wstring(LR"html(<!doctype html>
<html><head><meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src data:; script-src 'unsafe-inline'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'">
<style>)html")+NearHubGlassStyles()+LR"html(
*{box-sizing:border-box}html,body{margin:0;width:100%;height:100%;overflow:hidden;background:transparent;font-family:'Segoe UI',sans-serif;touch-action:none}
.toolbar{position:absolute;z-index:2;display:flex;flex-direction:column;align-items:center;justify-content:flex-start;width:40px;gap:calc(40px / 3);padding:0;border:0;border-radius:0;background:none;backdrop-filter:none;transform-origin:0 0;opacity:0;visibility:hidden;transition:opacity .18s,visibility .18s;pointer-events:none}
.source-input-toggle[hidden],.source-audio[hidden]{display:none}#input-master[aria-pressed="true"]{background:#184c36;border-color:#4ddc91;color:#91ffc3}#input-master{width:100%;height:44px;display:block;margin-bottom:12px}
.toolbar.visible{opacity:1;visibility:visible;pointer-events:auto}
button{width:44px;height:44px;flex:0 0 44px;display:grid;place-items:center;border:1.5px solid var(--ds-glass);border-radius:16px;background:var(--ds-surface-2);backdrop-filter:blur(20px);color:var(--ds-content-primary);cursor:pointer;touch-action:manipulation;padding:9px}
button:hover,button:focus-visible{background:#ffffff26;outline:2px solid var(--ds-primary);outline-offset:-2px}
button:disabled{opacity:.45;cursor:wait}button[aria-pressed="true"]{background:var(--ds-primary-glass);color:var(--ds-primary)}
button.waiting{border-style:dashed}.stop:hover{background:#f4433626;border-color:var(--ds-status-error)}svg{width:24px;height:24px;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
/* A translucent matte coating keeps texture and contrast without live blur. */
.toolbar .source-button{position:relative;isolation:isolate;width:40px;height:40px;flex:0 0 40px;padding:4px calc(32px / 3);gap:calc(16px / 3);border:1px solid var(--rx-matte-stroke);border-radius:12px;background:var(--rx-matte-fill);color:#fff;backdrop-filter:none;-webkit-backdrop-filter:none;box-shadow:inset 0 0 0 .5px rgba(0,0,0,.2);outline:none;transition:background-color .12s,border-color .12s,box-shadow .12s;cursor:pointer}
.toolbar .source-button:after{content:"";position:absolute;inset:0;border-radius:inherit;background:#fff;opacity:0;pointer-events:none;z-index:0;transition:opacity .12s}
.toolbar .source-button:disabled{cursor:wait;opacity:.45}.toolbar .source-stop[hidden],.toolbar .source-expand[hidden]{display:grid;visibility:hidden;pointer-events:none}
.toolbar .source-input-toggle[aria-disabled="true"],#meeting-menu .touchback-toggle[aria-disabled="true"]{opacity:.45;cursor:not-allowed}
.toolbar .source-button:focus-visible{outline:2px solid var(--ds-primary);outline-offset:-2px;border-color:rgba(255,255,255,.65)}
.toolbar .source-input-toggle[data-tone="success"]{background-image:radial-gradient(circle closest-side,rgba(67,155,252,.5),rgba(67,155,252,.2));border-color:#439bfc}
.toolbar .source-input-toggle[data-tone="warning"]{background-image:linear-gradient(rgba(255,200,87,.2),rgba(255,200,87,.2));border-color:#ffc857}
.toolbar .source-input-toggle[data-tone="danger"]{background-image:linear-gradient(rgba(244,67,54,.2),rgba(244,67,54,.2));border-color:#ff6868}
.toolbar .source-button.waiting{border-style:dashed}.toolbar .source-stop{border-radius:calc(40px / 3);padding:calc(20px / 3);gap:calc(8px / 3)}
.source-icon{display:block;position:relative;z-index:1;pointer-events:none;width:16px;height:16px}.source-icon-art{display:block;width:48px;height:48px;transform:scale(calc(1 / 3));transform-origin:0 0}.source-icon-art img{display:block}
.source-close{position:relative}.source-close:before,.source-close:after{content:"";position:absolute;left:6px;top:22px;width:36px;height:4px;border-radius:4px;background:#fff;transform:rotate(45deg)}.source-close:after{transform:rotate(-45deg)}
@media(hover:hover) and (pointer:fine){.toolbar .source-button:hover:not(:disabled):not([aria-disabled="true"]){border-color:rgba(255,255,255,.4)}.toolbar .source-button:hover:not(:disabled):not([aria-disabled="true"]):after{opacity:.1}.toolbar .source-input-toggle[data-tone="success"]:hover:not(:disabled){border-color:#8cc5ff}.toolbar .source-stop:hover:not(:disabled){border-color:rgba(255,130,130,.75)}.toolbar .source-stop:hover:not(:disabled):after{background:#f44336;opacity:.22}}
.toolbar .source-button:active:not(:disabled):not([aria-disabled="true"]):after{opacity:.18}
@media(prefers-reduced-motion:reduce){.toolbar .source-button,.toolbar .source-button:after{transition:none}}
#pairing{position:absolute;display:flex;align-items:center;gap:12px;padding:0 8px;overflow-x:auto;overflow-y:hidden;scrollbar-width:thin;background:transparent;color:#fff;cursor:default;touch-action:none}
#pairing[hidden]{display:none}
#pairing .code-entry:only-child{flex:1 1 0;min-width:0;max-width:100%}
#pairing.airplay{gap:0;padding:0}#pairing.airplay .code-entry{flex:0 0 var(--auth-entry-width);max-width:none}
/* The overlapping native island paints this text once. Keep the current content
   ready for a manually revealed strip after the popup's private lease ends. */
#pairing.popup-covered .code-entry{opacity:0;pointer-events:none}
#window-toolbar{background:var(--rx-matte-fill);backdrop-filter:none;-webkit-backdrop-filter:none;position:absolute;display:flex;align-items:center;justify-content:flex-end;gap:4px;padding:4px 6px;border:0;border-bottom:1px solid var(--rx-matte-stroke);border-radius:0;z-index:3;opacity:0;visibility:hidden;pointer-events:none;transition:opacity .18s,visibility .18s;touch-action:none;user-select:none}
#window-toolbar.visible{opacity:1;visibility:visible;pointer-events:auto}
#window-toolbar.without-background{background:none;border-bottom-color:transparent;pointer-events:none}
#window-toolbar.without-background.visible button,#window-toolbar.without-background.visible #pairing{pointer-events:auto}
#window-toolbar button{border:1.5px solid var(--rx-chrome-button-stroke);border-radius:16px;background:var(--rx-chrome-button);box-shadow:var(--rx-chrome-button-shadow);backdrop-filter:none;-webkit-backdrop-filter:none;width:48px;flex-basis:48px}
#window-toolbar button:hover,#window-toolbar button:focus-visible{background:rgba(255,255,255,.22)}
#window-toolbar button[hidden]{display:none}
#window-toolbar.without-background button,#window-toolbar.without-background #pairing:not(.popup-covered){background:var(--rx-matte-fill)}
#window-toolbar.without-background button:hover,#window-toolbar.without-background button:focus-visible{background-image:linear-gradient(rgba(255,255,255,.14),rgba(255,255,255,.14))}
#window-toolbar.without-background #pairing:not(.popup-covered){border:1px solid var(--rx-matte-stroke);border-radius:12px}
#window-toolbar svg{width:20px;height:20px;stroke-width:1.5}
#layout-toggle{position:absolute;left:8px;top:8px;width:40px!important;height:40px;flex-basis:40px!important;padding:0;border-width:1px!important;border-radius:12px!important}
#layout-toggle .layout-symbol{display:block;position:relative;width:16px;height:16px;pointer-events:none}
#layout-toggle .layout-symbol-art{display:block;position:absolute;left:0;top:0;width:48px;height:48px;transform:scale(calc(1 / 3));transform-origin:0 0}
#layout-toggle .layout-symbol-art img{display:block;position:absolute;left:0;top:0}
#meeting-toggle{position:absolute;left:60px;top:6px;width:44px!important;flex-basis:44px!important}
)html" LR"html(#layout-menu{position:absolute;left:8px;top:60px;width:260px;height:328px;max-width:calc(100% - 16px);max-height:calc(100% - 68px);padding:calc(64px / 3);border:1px solid rgba(255,255,255,.2);border-radius:16px;background:var(--rx-matte-fill);color:#fff;z-index:6;overflow:auto;scrollbar-width:none;backdrop-filter:none;-webkit-backdrop-filter:none}
#layout-menu[hidden],#layout-toggle[hidden],#layout-automation [hidden]{display:none}
#layout-choices{display:flex;align-items:flex-start;gap:16px}
#layout-menu .layout-choice{display:flex;flex-direction:column;align-items:stretch;justify-content:flex-start;gap:calc(16px / 3);width:0;min-width:0;height:auto;flex:1 1 0;border:0;padding:0;border-radius:calc(16px / 3);background:none;backdrop-filter:none;-webkit-backdrop-filter:none;outline:0;box-shadow:none;color:#94a3b8;font-size:calc(32px / 3);font-weight:500;line-height:14px}
#layout-menu .layout-preview{display:grid;width:100%;height:68px;padding:8px;gap:calc(5px / 3);border:1px solid rgba(255,255,255,.1);border-radius:calc(16px / 3);transition:border-color .12s,background-color .12s}
#layout-menu .layout-grid-art{grid-template-columns:repeat(3,minmax(0,1fr));grid-template-rows:repeat(3,minmax(0,1fr))}
#layout-menu .layout-preview i{display:block;border-radius:calc(2px / 3);background:rgba(255,255,255,.6)}
#layout-menu .layout-presentation-art{grid-template-columns:minmax(0,182fr) minmax(0,58fr);grid-template-rows:repeat(4,minmax(0,1fr));gap:calc(4px / 3)}
#layout-menu .layout-presentation-art i:first-child{grid-row:1 / 5}
#layout-menu .layout-choice[aria-checked=true]{color:var(--ds-primary)}
#layout-menu .layout-choice[aria-checked=true] .layout-preview{border-color:var(--ds-primary)}
#layout-menu .layout-choice:hover:not(:disabled) .layout-preview{background:rgba(255,255,255,.07);border-color:rgba(255,255,255,.45)}
#layout-menu .layout-choice[aria-checked=true]:hover .layout-preview{border-color:var(--ds-primary)}
#layout-menu .layout-choice:focus-visible .layout-preview{outline:2px solid var(--ds-primary);outline-offset:2px}
#layout-menu .layout-choice:disabled{cursor:default;opacity:.45}#layout-menu .layout-choice[aria-checked=true]:disabled{cursor:default;opacity:1}
#layout-menu[aria-busy=true] .layout-choice:disabled{cursor:progress}
#layout-automation{margin-top:10px;padding-top:8px;border-top:1px solid rgba(255,255,255,.15)}
.layout-setting-switch{display:flex;justify-content:space-between;gap:8px;width:100%;height:auto;min-height:34px;padding:4px 0;border:0;border-radius:6px;background:none;backdrop-filter:none;color:#fff;font-size:12px;font-weight:600;line-height:16px;text-align:left;overflow-wrap:anywhere}
.layout-setting-switch:hover:not(:disabled){background:rgba(255,255,255,.07)}
.layout-setting-switch .layout-switch{position:relative;flex:0 0 32px;height:18px;border:1px solid rgba(255,255,255,.25);border-radius:9px;background:rgba(255,255,255,.14)}
.layout-setting-switch .layout-switch::after{content:"";position:absolute;top:2px;left:2px;width:12px;height:12px;border-radius:50%;background:#fff;transition:transform .12s}
.layout-setting-switch[aria-checked=true] .layout-switch{background:var(--ds-primary);border-color:var(--ds-primary)}
.layout-setting-switch[aria-checked=true] .layout-switch::after{transform:translateX(14px)}
.layout-setting-help{margin:3px 0 0;color:#bdcad8;font-size:11px;line-height:15px;overflow-wrap:anywhere}
.layout-setting-help + .layout-setting-switch{margin-top:8px}
#layout-result{display:block;margin-top:4px;font-size:11px;line-height:15px;color:#ffd28c}
#layout-result:empty{display:none}
#meeting-menu{background:var(--rx-chrome-overlay);border-color:var(--rx-chrome-stroke);backdrop-filter:blur(var(--rx-chrome-blur));-webkit-backdrop-filter:blur(var(--rx-chrome-blur));position:absolute;left:8px;top:60px;width:328px;max-width:calc(100% - 16px);height:446px;max-height:calc(100% - 68px);overflow:auto;z-index:5;padding:12px;color:#fff;border-radius:var(--rx-chrome-radius)}
#meeting-menu[hidden],#meeting-toggle[hidden]{display:none}
#meeting-menu button{display:flex;align-items:center;justify-content:space-between;width:100%;height:36px;flex-basis:36px;border-radius:8px;padding:6px 10px;margin:4px 0;font-size:13px}
#meeting-menu .pages,#meeting-menu .segments{display:flex;gap:8px}#meeting-menu .pages button,#meeting-menu .segments button{width:50%;flex:1 1 0}
#meeting-menu .menu-heading{font-size:11px;font-weight:600;letter-spacing:.7px;color:var(--ds-content-tertiary);margin:5px 0 2px;text-transform:uppercase}
#presentation-options[hidden]{display:none}
#meeting-result{display:block;font-size:12px;min-height:16px;color:var(--ds-content-secondary)}
#view-toast{position:absolute;left:50%;transform:translateX(-50%);height:64px;max-width:100%;display:flex;flex-direction:column;gap:3px;align-items:center;justify-content:center;color:#fff;font-size:18px;font-weight:600;letter-spacing:.2px;text-align:center;padding:0 20px;line-height:24px;border:1px solid var(--rx-matte-stroke);border-radius:var(--rx-chrome-radius);background:var(--rx-matte-fill);backdrop-filter:none;-webkit-backdrop-filter:none;pointer-events:none;user-select:none;z-index:8;bottom:28px;width:320px}
#toast-layout{display:block;font-size:18px;line-height:23px;font-weight:650}#toast-view{display:block;font-size:13px;line-height:18px;font-weight:400;color:#ffffffb8}#toast-view[hidden]{display:none}
#view-toast[data-notice="true"] #toast-layout{font-size:15px;line-height:19px;font-weight:600;max-width:100%;overflow-wrap:anywhere}
#toast-message{display:flex;flex-direction:column;gap:3px;max-width:100%}
#view-toast[data-help-action="true"]{padding-bottom:var(--touchback-help-action-height,40px)}
#toast-touchback-help{position:absolute;bottom:0;left:0;width:100%;height:var(--touchback-help-action-height,40px);border:0;border-top:1px solid var(--rx-matte-stroke);border-radius:0 0 var(--rx-chrome-radius) var(--rx-chrome-radius);background:transparent;color:#d4eaff;font:inherit;font-size:14px;pointer-events:auto;backdrop-filter:none}
#toast-touchback-help:hover,#toast-touchback-help:focus-visible{background:#ffffff18}
#view-toast[hidden],#toast-touchback-help[hidden]{display:none}
/* Only the settings menu retains a native backdrop. Title, toast and source
   actions use one matte surface without a second native blur pass. */
.native-material #window-toolbar,.native-material #meeting-menu,.native-material #view-toast,.native-material #meeting-menu button{backdrop-filter:none;-webkit-backdrop-filter:none}
/* Native paint/input bounds intentionally exclude external button shadows.
   Use an inner contour here so a clipped glow cannot form a rectangular strip. */
.native-material .toolbar .source-button{box-shadow:inset 0 0 0 .5px rgba(0,0,0,.2)}
#waiting-share{position:absolute;display:grid;place-content:center;overflow:hidden;container-type:size;padding:20px;border-radius:0;color:var(--ds-content-primary);pointer-events:none}
#waiting-share[hidden]{display:none}
#waiting-share .waiting-copy{position:relative;z-index:1;max-width:1080px;text-align:center;font-family:'Segoe UI',sans-serif}
#waiting-share .waiting-label{font-size:clamp(16px,3.5cqw,36px);font-weight:500;color:var(--ds-content-secondary)}
#waiting-share h1{font-size:clamp(20px,5.5cqw,56px);line-height:1.3;margin:clamp(10px,5cqh,40px) 0;font-weight:700;text-wrap:balance}
#waiting-share p{font-size:clamp(14px,3cqw,34px);line-height:1.4;margin:0;color:var(--ds-content-secondary)}
#waiting-share svg{position:absolute;fill:none;stroke:none;pointer-events:none}
#waiting-share .waiting-rings{width:40%;height:65%;top:0;left:0}
#waiting-share .waiting-mark{width:12%;height:22%;right:4%;bottom:7%}
#waiting-share.compact{padding:18px;border-radius:0}
#waiting-share.compact .waiting-copy{max-width:340px}
#waiting-share.compact .waiting-label{font-size:14px}
#waiting-share.compact h1{font-size:22px;margin:12px 0}
#waiting-share.compact p{font-size:15px;max-width:min(264px,calc(100% - 44px));margin:0 auto}
)html"+TouchbackUiStyle()+LR"html(
#meeting-menu{color-scheme:dark;scrollbar-width:thin;--touchback-border:#ffffff20;--touchback-surface:#ffffff09;--touchback-foreground:#f1f5fa;--touchback-muted:#bac5d4;--touchback-neutral:#ffffff12;--touchback-button:#429bfc30;--touchback-success-bg:#1e704144;--touchback-success:#97e1b6;--touchback-warning-bg:#8a580d44;--touchback-warning:#ffd28c;--touchback-danger-bg:#a72b3644;--touchback-danger:#ffafb7}
#meeting-menu [hidden]{display:none}#settings-tabs{display:flex;gap:6px;margin-bottom:12px;border-bottom:1px solid var(--ds-glass);padding-bottom:8px}#meeting-menu [role=tab]{justify-content:center;flex:1;width:auto}#meeting-menu [role=tab][aria-selected=true]{background:var(--ds-primary-glass);color:var(--ds-primary)}
.receiver-language-row{display:flex;align-items:center;justify-content:space-between;gap:8px;min-height:36px;margin-bottom:8px;font-size:13px}
#receiver-language{min-width:0;max-width:60%;min-height:32px;padding:4px 8px;border:1px solid var(--ds-glass);border-radius:8px;background:#2b2d32;color:inherit;font:inherit}
#receiver-language:focus-visible{outline:2px solid var(--ds-primary);outline-offset:1px}
#input-control-targets{display:grid;gap:12px}#meeting-menu .touchback-toggle{flex:1 1 100%;height:auto;min-height:44px;justify-content:center;margin:0}#input-control-options>small{display:block;font-size:11px;line-height:1.6;color:var(--ds-content-secondary);margin-top:12px}
#meeting-menu #input-help{justify-content:center;margin-bottom:12px}
#touchback-help{position:absolute;z-index:9;padding:20px;border:1px solid var(--rx-matte-stroke);border-radius:var(--rx-chrome-radius);background:var(--rx-matte-fill);color:#fff;color-scheme:dark;overflow:auto;scrollbar-width:thin;touch-action:pan-y;font-size:15px;line-height:1.5}
#touchback-help[hidden]{display:none}
#touchback-help header{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:16px}
#touchback-help h2{font-size:21px;line-height:1.25;margin:0}
#touchback-help h3{font-size:16px;margin:18px 0 6px}
#touchback-help ol{margin:0;padding-inline-start:24px}
#touchback-help li+li{margin-top:7px}
#touchback-help p{margin:0}
#touchback-help #touchback-help-download{margin-top:12px}
#touchback-help-download-url{display:block;margin-top:4px;color:#d4eaff;overflow-wrap:anywhere;user-select:text}
#touchback-help-close{flex:0 0 auto;width:auto;min-width:44px;border-radius:8px;padding:0 12px;font:inherit;font-size:13px;backdrop-filter:none}
</style></head><body><div id="view-toast" class="glass-panel" hidden><div id="toast-message" role="status" aria-live="polite"><strong id="toast-layout"></strong><span id="toast-view" hidden></span></div><button type="button" id="toast-touchback-help" aria-haspopup="dialog" aria-controls="touchback-help" hidden></button></div><header id="window-toolbar" class="glass-panel" aria-label="Pairing and window controls" aria-hidden="true" inert>
<button type="button" id="meeting-toggle" aria-label="Receiver settings" title="Receiver settings" hidden><svg viewBox="0 0 24 24"><path d="M3 4h18v16H3zM17 4v16M17 10h4m-4 5h4"/></svg></button>
<button type="button" id="layout-toggle" aria-label="Layout mode" title="Layout mode" aria-haspopup="dialog" aria-controls="layout-menu" aria-expanded="false" hidden><span class="layout-symbol" aria-hidden="true"><span class="layout-symbol-art"><img alt=""></span></span></button>
<section id="pairing" aria-label="Pairing code" hidden></section>
<button type="button" id="window-minimize" aria-label="Minimize" title="Minimize" hidden><svg viewBox="0 0 24 24"><path d="M5 16h14"/></svg></button>
<button type="button" id="window-maximize" aria-label="Fullscreen" title="Fullscreen" hidden><svg viewBox="0 0 24 24"><path d="M8 3H3v5m13-5h5v5M3 16v5h5m13-5v5h-5"/></svg></button>
</header><section id="layout-menu" role="dialog" aria-label="Layout mode" hidden>
<div id="layout-choices" role="radiogroup" aria-label="Layout mode">
<button type="button" id="layout-grid" class="layout-choice" role="radio" aria-checked="true" aria-labelledby="layout-grid-label"><span class="layout-preview layout-grid-art" aria-hidden="true"><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i></span><span id="layout-grid-label">Grid Mode</span></button>
<button type="button" id="layout-presentation" class="layout-choice" role="radio" aria-checked="false" aria-labelledby="layout-presentation-label"><span class="layout-preview layout-presentation-art" aria-hidden="true"><i></i><i></i><i></i><i></i><i></i></span><span id="layout-presentation-label">Presentation Mode</span></button>
</div>
)html"+LR"html(<div id="layout-automation">
<button type="button" id="layout-auto-enter" class="layout-setting-switch" role="switch" aria-checked="false" aria-describedby="layout-auto-enter-help"><span id="layout-auto-enter-label"></span><span class="layout-switch" aria-hidden="true"></span></button>
<p id="layout-auto-enter-help" class="layout-setting-help"></p>
<button type="button" id="layout-auto-primary" class="layout-setting-switch" role="switch" aria-checked="false" aria-describedby="layout-auto-primary-help"><span id="layout-auto-primary-label"></span><span class="layout-switch" aria-hidden="true"></span></button>
<p id="layout-auto-primary-help" class="layout-setting-help"></p>
<button type="button" id="layout-auto-touchback" class="layout-setting-switch" role="switch" aria-checked="false" aria-describedby="layout-auto-touchback-help" hidden><span id="layout-auto-touchback-label"></span><span class="layout-switch" aria-hidden="true"></span></button>
<p id="layout-auto-touchback-help" class="layout-setting-help" hidden></p>
</div><span id="layout-result" role="status" aria-live="polite"></span></section>
<section id="meeting-menu" class="glass-panel" aria-label="Receiver settings" hidden>
<div class="receiver-language-row"><label id="receiver-language-label" for="receiver-language"></label><select id="receiver-language">
<option value="system"></option><option value="zh" lang="zh-Hans">简体中文</option><option value="en" lang="en">English</option><option value="ja" lang="ja">日本語</option><option value="de" lang="de">Deutsch</option><option value="zh-Hant" lang="zh-Hant">繁體中文</option>
</select></div>
<div id="settings-tabs" role="tablist" aria-label="Receiver settings"><button type="button" role="tab" id="settings-layout" aria-controls="layout-control-options" aria-selected="false">Layout</button><button type="button" role="tab" id="settings-input" aria-controls="input-control-options" aria-selected="true">Remote control</button></div>
<div id="layout-control-options" role="tabpanel" aria-labelledby="settings-layout"><div class="menu-heading">Layout</div>
<div class="segments" role="group" aria-label="Layout"><button type="button" id="meeting-grid" aria-pressed="true">Grid</button><button type="button" id="meeting-presentation" aria-pressed="false">Presentation</button></div>
<div class="menu-heading">Content adaptation</div>
<div class="segments" role="group" aria-label="Content adaptation"><button type="button" id="meeting-fixed" aria-pressed="false">Fixed</button><button type="button" id="meeting-auto-fit" aria-pressed="true">Auto-fit</button></div>
<button type="button" id="meeting-auto-enter" aria-pressed="true">Auto-enter Presentation: On</button>
<div id="presentation-options" hidden>
<div class="menu-heading">Presentation</div>
<button type="button" id="meeting-mode">Primary selection: Automatic</button>
<button type="button" id="meeting-side">Preview position: Right</button>
<button type="button" id="meeting-follow" aria-pressed="true">Follow main audio: On</button>
<button type="button" id="meeting-focus" aria-pressed="true">Double-click for Focus: On</button>
<button type="button" id="meeting-cycle-grid" aria-pressed="false">Double-click cycle includes Grid: Off</button>
<div class="pages"><button type="button" id="meeting-prev">Previous</button><button type="button" id="meeting-next">Next</button></div>
</div><span id="meeting-result" role="status" aria-live="polite"></span></div>
<div id="input-control-options" role="tabpanel" aria-labelledby="settings-input" hidden><button type="button" id="input-master" aria-pressed="false">Remote control master: Off</button>
<button type="button" id="input-auto-touchback" class="layout-setting-switch" role="switch" aria-checked="false" hidden><span id="input-auto-touchback-label"></span><span class="layout-switch" aria-hidden="true"></span></button>
<button type="button" id="input-help" aria-haspopup="dialog" aria-controls="touchback-help"></button><div id="input-control-targets"></div><small id="input-control-hint"></small></div>
</section>
<section id="touchback-help" role="dialog" aria-labelledby="touchback-help-title" hidden>
<header><h2 id="touchback-help-title"></h2><button type="button" id="touchback-help-close"></button></header>
<h3 id="touchback-help-ios-devices"></h3><p id="touchback-help-ios-unavailable"></p>
<h3 id="touchback-help-mac"></h3><ol><li id="touchback-help-displays"></li><li id="touchback-help-mirror-built-in"></li><li id="touchback-help-optimize-for-tail"></li></ol>
<h3 id="touchback-help-app"></h3><p id="touchback-help-app-steps"></p>
<p id="touchback-help-download"></p><code id="touchback-help-download-url" dir="ltr">)html"+TouchbackHelpDownloadUrl+LR"html(</code>
</section>
<section id="waiting-share" class="glass-panel" role="status" aria-live="polite" hidden>
<!-- Launcher WaitingShare.vue artwork, exact source and hashes in resources/webcast/README.md. -->
<svg class="waiting-rings" viewBox="0 0 516 532" aria-hidden="true" xmlns="http://www.w3.org/2000/svg">
<circle cx="93.5" cy="109.5" r="422.5" fill="#429BFC" fill-opacity="0.1"/>
<circle cx="93.501" cy="109.501" r="297.587" fill="#429BFC" fill-opacity="0.15"/>
<circle cx="93.4996" cy="109.5" r="150.63" fill="url(#paint0_radial_4733_825)" fill-opacity="0.4"/>
<defs><radialGradient id="paint0_radial_4733_825" cx="0" cy="0" r="1" gradientUnits="userSpaceOnUse" gradientTransform="translate(93.4996 109.5) rotate(90) scale(150.63)">
<stop stop-color="#429BFC"/><stop offset="1" stop-color="#275C96"/>
</radialGradient></defs></svg>
<svg class="waiting-mark" viewBox="0 0 392 392" aria-hidden="true" xmlns="http://www.w3.org/2000/svg">
<path d="M362 246.956C361.994 296.01 303.595 321.607 267.471 288.394L134.747 166.367L129.365 327.475C128.458 354.616 105.712 375.877 78.5542 374.972C51.3965 374.066 30.1226 351.333 31.0279 324.192L39.4498 71.5468C41.0103 24.9114 94.9374 0.884283 130.554 29.0784L133.943 31.9771L263.592 151.175V102.315C263.592 75.1574 285.622 53.1415 312.796 53.1415C339.971 53.1415 362 75.1574 362 102.315V246.956Z" fill="url(#paint0_linear_4745_874)"/>
<defs><linearGradient id="paint0_linear_4745_874" x1="196.5" y1="17" x2="196.5" y2="375" gradientUnits="userSpaceOnUse">
<stop stop-color="#429BFC"/><stop offset="1" stop-color="#A0CEFF"/>
</linearGradient></defs></svg>
<div class="waiting-copy"><div class="waiting-label">Waiting for sharing</div>
<h1>Choose what to share on your device</h1><p>Select a screen or window, then share it here.</p></div>
</section><script type="module">)html"+ReceiverLocalizationScript()+TouchbackUiScript()+LayoutControlAssetsScript()+LR"html(
(()=>{
)html"+LR"html(  'use strict';
  const views=new Map();let request=0;
  const key=t=>JSON.stringify([t.sessionId,t.sessionGeneration,t.slotId,t.bindingGeneration,t.lifecycleGeneration]);
  const live=v=>v.node.isConnected&&views.get(key(v.row.target))===v;
  const send=m=>chrome.webview.postMessage(m);
  const windowBar=document.getElementById('window-toolbar'),maximize=document.getElementById('window-maximize');
  const minimize=document.getElementById('window-minimize');
  let showLayout=true;
  let maximizedIcon=null;
  const windowAction=action=>{if(windowBar.classList.contains('visible')&&!windowBar.inert)send({type:'window',action});};
  const windowHold=held=>{if(!held||windowBar.classList.contains('visible'))send({type:'window-hold',held});};
  minimize.addEventListener('click',()=>{if(!minimize.hidden)windowAction('minimize');});
  maximize.addEventListener('click',()=>{if(!maximize.hidden)windowAction('toggle-fullscreen');});
  let meeting=null,meetingPending=null,closeLayoutOnAccept=false,settingsSection="input",internalDebug=false;
  const meetingMenu=document.getElementById('meeting-menu'),meetingToggle=document.getElementById('meeting-toggle');
  const receiverLanguage=document.getElementById('receiver-language');
  receiverLanguage.addEventListener('change',()=>{
    if(internalDebug&&!meetingMenu.hidden)send({type:'receiver-language',language:receiverLanguage.value});
  });
  const layoutMenu=document.getElementById('layout-menu'),layoutToggle=document.getElementById('layout-toggle'),layoutResult=document.getElementById('layout-result');
  const layoutAutoEnter=document.getElementById('layout-auto-enter');
  const layoutAutoPrimary=document.getElementById('layout-auto-primary');
  const layoutAutoTouchback=document.getElementById('layout-auto-touchback');
  const inputAutoTouchback=document.getElementById('input-auto-touchback');
  const autoTouchbackHelp=document.getElementById('layout-auto-touchback-help');
  const layoutButton=mode=>document.getElementById('layout-'+mode);
  const help=document.getElementById('touchback-help'),helpClose=document.getElementById('touchback-help-close');
  const toastHelp=document.getElementById('toast-touchback-help'),inputHelp=document.getElementById('input-help');
  let helpOpener=null;
  for(const button of [toastHelp,inputHelp])button.addEventListener('click',()=>{
    helpOpener=button;send({type:'touchback-help',open:true});
  });
  helpClose.addEventListener('click',()=>send({type:'touchback-help',open:false}));
  function updateTouchbackHelp(value){
    const r=value?.bounds;
    const visible=value?.visible===true&&r&&['x','y','width','height'].every(k=>Number.isFinite(r[k]))&&r.width>0&&r.height>0;
    const wasOpen=!help.hidden;
    help.hidden=!visible;
    if(visible){
      Object.assign(help.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
      if(!wasOpen){help.scrollTop=0;helpClose.focus();}
    }else if(wasOpen){
      if(helpOpener?.getClientRects().length)helpOpener.focus();
      helpOpener=null;
    }
  }
  let labels;
  const applyLocale=language=>{
    const locale=rxLanguageFor(language);
    if(labels&&rxLocale===locale)return;
    rxLocale=locale;labels=receiverUiCatalog[rxLocale];document.documentElement.lang=rxLocale;
    meetingToggle.title=labels.receiverSettings;
    for(const element of [meetingToggle,meetingMenu,document.getElementById('settings-tabs')])element.setAttribute('aria-label',labels.receiverSettings);
    document.getElementById('receiver-language-label').textContent=labels.interfaceLanguage;
    receiverLanguage.options[0].textContent=labels.followSystemLanguage;
    document.getElementById('settings-layout').textContent=labels.layout;
    document.getElementById('settings-input').textContent=labels.controlToggle;
    document.getElementById('input-control-hint').textContent=labels.inputControlHint;
    for(const mode of ['grid','presentation'])document.getElementById('layout-'+mode+'-label').textContent=labels[mode];
    layoutToggle.title=labels.layout;layoutToggle.setAttribute('aria-label',labels.layout);layoutMenu.setAttribute('aria-label',labels.layout);
    document.getElementById('layout-choices').setAttribute('aria-label',labels.layout);
)html"+LR"html(    document.getElementById('layout-auto-enter-label').textContent=labels.autoEnterPresentation;
    document.getElementById('layout-auto-enter-help').textContent=labels.autoEnterPresentationHelp;
    document.getElementById('layout-auto-primary-label').textContent=labels.autoPrimarySelection;
    document.getElementById('layout-auto-primary-help').textContent=labels.autoPrimarySelectionHelp;
    document.getElementById('layout-auto-touchback-label').textContent=labels.autoTouchback;
    document.getElementById('input-auto-touchback-label').textContent=labels.autoTouchback;
    autoTouchbackHelp.textContent=inputAutoTouchback.title=labels.autoTouchbackHelp;
    toastHelp.textContent=inputHelp.textContent=labels.touchbackHelp;
    for(const [id,label] of Object.entries({title:'touchbackHelp','ios-devices':'touchbackHelpIosDevices','ios-unavailable':'touchbackHelpIosUnavailable',
      mac:'touchbackHelpMac',displays:'touchbackHelpDisplays',
      'mirror-built-in':'touchbackHelpMirrorBuiltIn','optimize-for-tail':'touchbackHelpOptimizeForTail',app:'touchbackHelpApp',
      'app-steps':'touchbackHelpAppSteps',download:'touchbackHelpDownload',close:'touchbackHelpClose'})){
      const content=labels[label].split('**').map((part,index)=>{
        if(index%2===0)return part;
        const strong=document.createElement('strong');
        strong.textContent=part;
        return strong;
      });
      document.getElementById('touchback-help-'+id).replaceChildren(...content);
    }
  };
  applyLocale(rxLocale);
  layoutToggle.querySelector('img').src=layoutSwitchIcon;
  const layoutOpen=open=>{if(windowBar.classList.contains('visible')&&meeting?.supported)send({type:'layout-menu',open});};
  layoutToggle.addEventListener('click',()=>{if(!layoutToggle.hidden)layoutOpen(layoutMenu.hidden);});
  for(const mode of ['grid','presentation'])layoutButton(mode).addEventListener('click',()=>setting('layoutMode',mode,true));
  layoutAutoEnter.addEventListener('click',()=>setting('presentationAutoEnter',!meeting?.autoEnter,true));
  const togglePrimarySelection=(fromLayout=false)=>setting('presentationMode',meeting?.mode==='manual'?'automatic':'manual',fromLayout);
  layoutAutoPrimary.addEventListener('click',()=>togglePrimarySelection(true));
  for(const button of [layoutAutoTouchback,inputAutoTouchback])button.addEventListener('click',()=>{
    if(!button.hidden)setting('presentationAutoTouchback',meeting?.autoTouchback===false,button===layoutAutoTouchback);
  });
  layoutMenu.addEventListener('pointermove',()=>windowHold(true));layoutMenu.addEventListener('focusin',()=>windowHold(true));
  layoutMenu.addEventListener('keydown',event=>{
    windowHold(true);if(!event.target.closest('#layout-choices')||!['ArrowLeft','ArrowRight','Home','End'].includes(event.key))return;
    event.preventDefault();const buttons=['grid','presentation'].map(layoutButton).filter(button=>!button.disabled);
    if(!buttons.length)return;const direction=event.key==='ArrowLeft'||event.key==='Home'?0:buttons.length-1;buttons[direction].focus();
  });
  document.addEventListener('keydown',event=>{if(event.key==='Escape'&&!layoutMenu.hidden){event.preventDefault();layoutOpen(false);layoutToggle.focus();}});
  document.addEventListener('pointerdown',event=>{if(!layoutMenu.hidden&&!event.target.closest('#layout-menu,#layout-toggle'))layoutOpen(false);});
  const meetingButton=id=>document.getElementById('meeting-'+id);
  meetingToggle.addEventListener('click',()=>{if(internalDebug&&windowBar.classList.contains('visible'))send({type:'meeting-menu',open:meetingMenu.hidden,section:settingsSection});});
  function setting(field,value,fromLayout=false){
    if(!meeting?.supported||meetingPending)return;
    if(fromLayout?layoutMenu.hidden:(!internalDebug||meetingMenu.hidden))return;
    closeLayoutOnAccept=fromLayout&&field==='layoutMode';meetingPending='meeting-'+String(++request);
    meetingButton('result').textContent=labels.applying;layoutResult.textContent=fromLayout?labels.applying:'';
    send({type:'meeting-setting',requestId:meetingPending,field,value,expectedSettingsRevision:meeting.settingsRevision});updateMeeting(meeting);
  }
  function meetingFocus(display,page,target=meeting?.primaryTarget){
    if(!internalDebug||!target||meetingMenu.hidden||meetingPending)return;
    meetingPending='meeting-'+String(++request);
    send({type:'control',requestId:meetingPending,action:display,target,expectedMeetingRevision:meeting.revision,...(page===undefined?{}:{sidebarPage:page})});updateMeeting(meeting);
  }
  meetingButton('grid').addEventListener('click',()=>{if(meeting?.primaryTarget)meetingFocus('split');else if(meeting?.view!=='split')setting('layoutMode','grid');});
  meetingButton('presentation').addEventListener('click',()=>{if(!meeting?.primaryTarget||meeting.view==='focus')meetingFocus('primary',undefined,meeting.presentationTarget||meeting.primaryTarget);});
  meetingButton('fixed').addEventListener('click',()=>setting('contentAdaptation','fixed'));
  meetingButton('auto-fit').addEventListener('click',()=>setting('contentAdaptation','auto-fit'));
  meetingButton('side').addEventListener('click',()=>setting('presentationSidebar',meeting.sidebar==='left'?'right':'left'));
  meetingButton('auto-enter').addEventListener('click',()=>setting('presentationAutoEnter',!meeting.autoEnter));
  meetingButton('mode').addEventListener('click',()=>togglePrimarySelection());
  meetingButton('follow').addEventListener('click',()=>setting('presentationAudioFollow',!meeting.audioFollow));
  meetingButton('focus').addEventListener('click',()=>setting('presentationFocusOnDoubleClick',meeting.focusOnDoubleClick===false));
  meetingButton('cycle-grid').addEventListener('click',()=>setting('presentationGridOnDoubleClick',!meeting.gridOnDoubleClick));
  meetingButton('prev').addEventListener('click',()=>meetingFocus('primary',meeting.page-1));
  meetingButton('next').addEventListener('click',()=>meetingFocus('primary',meeting.page+1));
)html"+LR"html(  function updateMeeting(value){
    meeting=value||null;const supported=!!meeting?.supported;
    if(['layout','input'].includes(meeting?.section))settingsSection=meeting.section;
    for(const id of ['grid','presentation','fixed','auto-fit','auto-enter','mode','side','follow','focus','cycle-grid','prev','next'])meetingButton(id).disabled=!!meetingPending;
    updateLayout();
    if(!supported)return;
    const grid=(meeting.view||(meeting.primaryTarget?'sidebar':'split'))==='split';
    document.getElementById('presentation-options').hidden=grid;
    meetingButton('grid').setAttribute('aria-pressed',String(grid));
    meetingButton('presentation').setAttribute('aria-pressed',String(!grid));
    meetingButton('presentation').disabled=!!meetingPending||!meeting.enabled||!(meeting.presentationTarget||meeting.primaryTarget);
    meetingButton('fixed').setAttribute('aria-pressed',String(meeting.contentAdaptation==='fixed'));
    meetingButton('auto-fit').setAttribute('aria-pressed',String(meeting.contentAdaptation!=='fixed'));
    meetingButton('auto-enter').textContent='Auto-enter Presentation: '+(meeting.autoEnter?'On':'Off');meetingButton('auto-enter').setAttribute('aria-pressed',String(!!meeting.autoEnter));
    meetingButton('mode').textContent='Primary selection: '+(meeting.mode==='automatic'?'Automatic':'Manual');
    meetingButton('side').textContent='Preview position: '+(meeting.sidebar==='left'?'Left':'Right');
    meetingButton('follow').textContent='Follow main audio: '+(meeting.audioFollow?'On':'Off');meetingButton('follow').setAttribute('aria-pressed',String(!!meeting.audioFollow));
    meetingButton('focus').textContent='Double-click for Focus: '+(meeting.focusOnDoubleClick!==false?'On':'Off');meetingButton('focus').setAttribute('aria-pressed',String(meeting.focusOnDoubleClick!==false));
    meetingButton('cycle-grid').textContent='Double-click cycle includes Grid: '+(meeting.gridOnDoubleClick?'On':'Off');meetingButton('cycle-grid').setAttribute('aria-pressed',String(!!meeting.gridOnDoubleClick));
    meetingButton('prev').disabled=!!meetingPending||!meeting.primaryTarget||meeting.view==='focus'||meeting.page===0;
    meetingButton('next').disabled=!!meetingPending||!meeting.primaryTarget||meeting.view==='focus'||meeting.page+1>=meeting.pageCount;
  }
  function updateLayout(){
    const supported=showLayout&&!!meeting?.supported,visible=windowBar.classList.contains('visible');
    const hadFocus=!layoutMenu.hidden&&layoutMenu.contains(document.activeElement);
    layoutToggle.hidden=!supported;layoutMenu.hidden=!(supported&&visible&&meeting?.layoutMenuOpen);
    layoutMenu.setAttribute('aria-busy',String(!!meetingPending));
    if(hadFocus&&layoutMenu.hidden&&supported&&visible)layoutToggle.focus();
    layoutToggle.setAttribute('aria-expanded',String(!layoutMenu.hidden));
    const bounds=meeting?.layoutMenuBounds;
    if(bounds&&['x','y','width','height'].every(k=>Number.isFinite(bounds[k])))Object.assign(layoutMenu.style,{left:bounds.x+'px',top:bounds.y+'px',width:bounds.width+'px',height:bounds.height+'px'});
    const grid=meeting?.layoutMode?meeting.layoutMode==='grid':meeting?.view==='split';
    layoutButton('grid').setAttribute('aria-checked',String(grid));layoutButton('presentation').setAttribute('aria-checked',String(!grid));
    const hasSource=!!(meeting?.presentationTarget||meeting?.primaryTarget);
    layoutButton('presentation').disabled=!!meetingPending||!supported||!meeting?.enabled||!hasSource||!grid;
    layoutButton('presentation').title=hasSource?labels.presentation:labels.startSharing;
    layoutAutoEnter.setAttribute('aria-checked',String(meeting?.autoEnter===true));
    layoutAutoPrimary.setAttribute('aria-checked',String(meeting?.mode==='automatic'));
    updateAutoTouchback();
  }
  function updateAutoTouchback(){
    const show=meeting?.supported&&meeting.enabled&&inputState.masterEnabled;
    const locked=show&&meeting.autoTouchback!==false;
    const grid=meeting?.layoutMode?meeting.layoutMode==='grid':meeting?.view==='split';
    layoutButton('grid').disabled=!!meetingPending||!meeting?.supported||grid||locked;
    layoutAutoEnter.disabled=layoutAutoPrimary.disabled=!!meetingPending||!meeting?.supported||!meeting.enabled||locked;
    for(const id of ['grid','auto-enter','mode','cycle-grid'])
      meetingButton(id).disabled=!!meetingPending||locked||(id==='grid'&&grid);
    autoTouchbackHelp.hidden=!show;
    for(const button of [layoutAutoTouchback,inputAutoTouchback]){
      button.hidden=!show;button.disabled=!show||!!meetingPending||!!masterPending;
      button.setAttribute('aria-checked',String(meeting?.autoTouchback!==false));
    }
  }
  // Hover/focus are activity pulses, never permanent visibility holds.
  windowBar.addEventListener('pointerenter',()=>windowHold(true));
  windowBar.addEventListener('pointerleave',()=>windowHold(false));
  windowBar.addEventListener('focusin',()=>windowHold(true));
  windowBar.addEventListener('focusout',()=>windowHold(false));
  windowBar.addEventListener('keydown',()=>windowHold(true));
  windowBar.addEventListener('dblclick',e=>{if(!e.target.closest('button,#pairing'))windowAction('toggle-fullscreen');});
  let inputTargets=[],inputState={masterEnabled:false};const inputPending=new Map(),inputFeedback=new Map();
  let masterPending=null;
  document.getElementById('input-master').addEventListener('click',()=>{
    if(masterPending)return;masterPending='master-'+String(++request);
    send({type:'touchback-master',requestId:masterPending,enabled:inputState?.masterEnabled===false});
    document.getElementById('input-master').disabled=true;
  });
  const inputKey=target=>JSON.stringify(target);
  function selectSection(section){
    settingsSection=section;updateSettings();
    if(!meetingMenu.hidden)send({type:'meeting-menu',open:true,section:settingsSection});
  }
  document.getElementById('settings-layout').addEventListener('click',()=>selectSection('layout'));
  document.getElementById('settings-input').addEventListener('click',()=>selectSection('input'));
)html" LR"html(  function updateSettings(){
    const hasLayout=!!meeting?.supported;
    if(settingsSection==='layout'&&!hasLayout)settingsSection='input';
    meetingToggle.hidden=!internalDebug;
    meetingToggle.style.left=layoutToggle.hidden?'8px':'60px';
    meetingMenu.hidden=!(internalDebug&&meeting?.menuOpen&&windowBar.classList.contains('visible'));
    meetingToggle.setAttribute('aria-expanded',String(!meetingMenu.hidden));
    for(const [section,available]of [['layout',hasLayout],['input',true]]){
      const tab=document.getElementById('settings-'+section);tab.hidden=!available;tab.setAttribute('aria-selected',String(section===settingsSection));tab.tabIndex=section===settingsSection?0:-1;
      document.getElementById(section==='layout'?'layout-control-options':'input-control-options').hidden=section!==settingsSection||!available;
    }
    const height=meeting?.menuHeight??(44+(settingsSection==='input'?Math.min(540,160+inputTargets.length*340):(meeting?.view==='split'?264:532)));
    meetingMenu.style.height=height+'px';
  }
  document.getElementById('settings-tabs').addEventListener('keydown',event=>{
    if(!['ArrowLeft','ArrowRight','Home','End'].includes(event.key))return;
    const tabs=[...document.querySelectorAll('#settings-tabs button')].filter(tab=>!tab.hidden);
    if(tabs.length<2)return;event.preventDefault();
    const index=event.key==='Home'?0:event.key==='End'?tabs.length-1:(tabs.indexOf(event.target)+(event.key==='ArrowRight'?1:-1)+tabs.length)%tabs.length;
    const next=tabs[index];next.click();next.focus();
  });
  function inputRequest(entry,payload){
    if([...inputPending.values()].some(pending=>pending.key===entry.key))return;
    const enabling=payload.type==='touchback-opt-in'&&payload.enabled===true;
    const failureKey=payload.type==='touchback-input-mode'?'noticeInputModeChangeFailed':payload.type==='touchback-gesture-settings'?'noticeGestureSettingsSaveFailed':
      enabling?'noticeControlNotStarted':'noticeControlStopIncomplete';
    const requestId='local-input-'+String(++request),pending={key:entry.key,target:entry.target,timer:null,enabling,failureKey};inputFeedback.delete(entry.key);
    pending.timer=setTimeout(()=>{if(inputPending.get(requestId)!==pending)return;inputPending.delete(requestId);inputFeedback.set(entry.key,rxText('controlUnconfirmed'));send({type:'touchback-notice',target:pending.target,message:rxText('controlUnconfirmed')});updateTouchback(inputState);},10000);
    inputPending.set(requestId,pending);updateTouchback(inputState);send({requestId,target:entry.target,...payload});
  }
  const inputPanel=new TouchbackPanel(document.getElementById('input-control-targets'),{
    onToggle:(entry,enabled)=>{
      if(enabled&&(entry.state?.supported===false||inputState?.masterEnabled===false)){
        const message=inputState.masterEnabled===false?rxText('noticeMasterOff'):entry.state?.unavailableNotice||rxText('noticeSourceUnsupported');
        send({type:'touchback-notice',target:entry.target,message});return;
      }
      inputRequest(entry,{type:'touchback-opt-in',enabled});
    },
    onInputMode:(entry,inputMode)=>inputRequest(entry,{type:'touchback-input-mode',inputMode}),
    onGestureSettings:(entry,gestureSettings)=>inputRequest(entry,{type:'touchback-gesture-settings',gestureSettings})
  });
  function updateTouchback(value){
    const masterEnabled=value?.masterEnabled===true;
    inputState={...value,masterEnabled};inputTargets=Array.isArray(value?.targets)?value.targets:[];
    updateAutoTouchback();
    const master=document.getElementById('input-master');master.textContent=rxText(masterEnabled?'controlMasterOn':'controlMasterOff');master.setAttribute('aria-pressed',String(masterEnabled));master.disabled=!!masterPending;
    const keys=new Set(inputTargets.map(target=>inputKey(target.target)));
    for(const [id,pending]of inputPending)if(!keys.has(pending.key)){clearTimeout(pending.timer);inputPending.delete(id);}
    for(const key of inputFeedback.keys())if(!keys.has(key))inputFeedback.delete(key);
    inputPanel.update(inputTargets.map(target=>({key:inputKey(target.target),title:'Slot '+(Number(target.target?.slotId)+1)+' · '+(target.protocol==='hid'?'NA20':target.protocol==='webcast'?rxText('clientSource'):target.protocol),state:target,target:target.target,
      context:{busy:[...inputPending.values()].some(pending=>pending.key===inputKey(target.target)),feedback:inputFeedback.get(inputKey(target.target))}})),
      {surface:'receiver',synchronized:true,masterEnabled,canSetEnabled:true,canSetResolution:false,canSetInputMode:true,capability:value?.capability});
    for(const v of views.values())updateSourceControl(v);
    updateSettings();
  }
  function updateWindow(value){
    const visible=!!value?.visible,r=value?.bounds;
    windowBar.classList.toggle('visible',visible);windowBar.inert=!visible;windowBar.setAttribute('aria-hidden',String(!visible));
    windowBar.classList.toggle('without-background',value?.showBackground===false);
    showLayout=value?.showLayout!==false;
    minimize.hidden=value?.showMinimize===false;
    maximize.hidden=value?.showMaximize===false;
    if(r&&['x','y','width','height'].every(k=>Number.isFinite(r[k])))Object.assign(windowBar.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    const restore=!!value?.fullscreen;maximize.title=restore?'Restore':'Fullscreen';maximize.setAttribute('aria-label',maximize.title);
    if(maximizedIcon!==restore){maximizedIcon=restore;maximize.innerHTML=restore?'<svg viewBox="0 0 24 24"><path d="M8 5V3h13v13h-2M3 8h13v13H3z"/></svg>':'<svg viewBox="0 0 24 24"><path d="M8 3H3v5m13-5h5v5M3 16v5h5m13-5v5h-5"/></svg>';}
  }
  const pairing=document.getElementById('pairing');let lastPairing='';
  const waiting=document.getElementById('waiting-share');let lastWaiting='';
  function updateWaiting(value){
    const signature=JSON.stringify(value||null);if(signature===lastWaiting)return;lastWaiting=signature;
    const r=value?.bounds,count=value?.count;
    waiting.hidden=!(Number.isInteger(count)&&count>0&&count<=17&&r&&
      ['x','y','width','height'].every(k=>Number.isFinite(r[k]))&&r.width>0&&r.height>0);
    if(waiting.hidden)return;
    Object.assign(waiting.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    waiting.classList.toggle('compact',!!value.compact);
    waiting.querySelector('.waiting-label').textContent=count>1?'Waiting for sharing · '+count+' devices':'Waiting for sharing';
  }
)html"+LR"html(  function updatePairing(value){
    const signature=JSON.stringify([rxLocale,value]);if(signature===lastPairing)return;lastPairing=signature;
    pairing.replaceChildren();pairing.hidden=true;
    if(!value||!value.bounds||!Array.isArray(value.entries))return;
    const r=value.bounds;if(!['x','y','width','height'].every(k=>Number.isFinite(r[k]))||r.width<=0||r.height<=0)return;
    pairing.classList.toggle('airplay',!!value.airplay);
    pairing.classList.toggle('popup-covered',!!value.airplay&&!!value.coveredByPasswordPopup);
    pairing.style.setProperty('--auth-entry-width',r.width/Math.max(1,Math.min(52,Number(value.columns)||1))+'px');
    for(const entry of value.entries.slice(0,53)){
      if(!entry||typeof entry.label!=='string'||typeof entry.code!=='string'||typeof entry.status!=='string')continue;
      const node=document.createElement('div');node.className='code-entry';
      const label=document.createElement('div');label.className='code-label';label.textContent=entry.label.startsWith('NearHub Cast device fingerprint')?rxText('fingerprint'):entry.label.slice(0,96);
      const content=document.createElement('div');content.className=entry.code?'code-value':'code-status';
      content.textContent=(entry.code||entry.status).slice(0,entry.code?64:128);node.append(label,content);pairing.append(node);
    }
    Object.assign(pairing.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    pairing.hidden=!pairing.children.length;
  }
)html"+SourceControlAssetsScript()+LR"html(
  const icon=src=>'<span class="source-icon" aria-hidden="true"><span class="source-icon-art"><img src="'+src+'" alt="" draggable="false"></span></span>';
  const close='<span class="source-icon" aria-hidden="true"><span class="source-icon-art source-close"></span></span>';
  function updateSourceControl(v){
    const c=v.row.inputControl,busy=[...inputPending.values()].some(p=>p.key===inputKey(v.row.target));
    const controlVisible = c?.visible === true && c.masterEnabled !== false;
    const unavailable=controlVisible&&c.supported===false&&!c.enabled;
    if(unavailable)v.control.setAttribute('aria-disabled','true');else v.control.removeAttribute('aria-disabled');
    const tone=unavailable?'neutral':c?.tone??'neutral';
    v.control.hidden=!controlVisible;v.control.dataset.tone=tone;v.control.setAttribute('aria-pressed',String(!!c?.enabled));
    const controlIcon=tone==='success'?sourceTouchOnIcon:sourceTouchIcon;
    const image=v.control.querySelector('img');if(image.getAttribute('src')!==controlIcon)image.src=controlIcon;
    v.control.setAttribute('aria-busy',String(busy||tone==='warning'));v.control.disabled=busy;
    v.control.title=rxText(unavailable?'controlToggle':tone==='success'?'controlEnabled':tone==='warning'?'controlWaiting':c?.enabled?'controlDisable':'controlEnable');
    v.control.setAttribute('aria-label',rxText('controlToggle'));
    v.node.classList.toggle('visible',v.row.visible||controlVisible);
  }
  document.addEventListener('pointerdown',e=>{if(!e.target.closest('button'))send({type:'reveal',x:e.clientX,y:e.clientY});});
  let lastMove=null;
  document.addEventListener('pointermove',e=>{if(e.pointerType!=='mouse')return;if(lastMove&&lastMove.x===e.clientX&&lastMove.y===e.clientY)return;lastMove={x:e.clientX,y:e.clientY};send({type:'reveal',motion:true,...lastMove});});
  function action(v,kind){
    if(!live(v)||v.pending||!v.row.visible||(kind==='audio'&&v.audio.hidden))return;
    v.pending=String(++request);v.expand.disabled=v.audio.disabled=v.stop.disabled=true;
    if(kind==='expand')send({type:'source-expand',requestId:v.pending,target:v.row.target,expectedMeetingRevision:meeting?.revision??'0',expectedSettingsRevision:meeting?.settingsRevision??'0'});
    else send({type:'control',requestId:v.pending,action:kind,target:v.row.target,...(kind==='audio'?{enabled:!v.row.enabled}:{})});
  }
  function hold(v,enabled){if(live(v))send({type:'hold',held:enabled,target:v.row.target});}
  function create(row){
    const node=document.createElement('nav');node.className='toolbar';node.setAttribute('aria-label','Source controls');
    const expand=document.createElement('button'),audio=document.createElement('button'),stop=document.createElement('button');
    expand.type='button';expand.className='source-button source-expand';expand.title=rxText('sourceExpand');expand.setAttribute('aria-label',expand.title);expand.innerHTML=icon(sourceFullscreenIcon);
    audio.type=stop.type='button';audio.className='source-button source-action source-audio';stop.className='source-button source-action source-stop stop';audio.innerHTML=icon(sourceAudioOffIcon);stop.innerHTML=close;
    stop.title=rxText('sourceStop');stop.setAttribute('aria-label',stop.title);document.body.append(node);
    const control=document.createElement('button');control.type='button';control.className='source-button source-input-toggle';control.setAttribute('aria-label',rxText('controlToggle'));control.title=rxText('controlToggle');control.innerHTML=icon(sourceTouchIcon);node.append(expand,control,audio,stop);
    const v={node,expand,audio,stop,control,row,pending:null};
    control.addEventListener('click',()=>{
      const state=v.row.inputControl;if(v.control.hidden||!state)return;
      if(!state.enabled&&(!state.supported||!state.masterEnabled)){
        const key=inputKey(v.row.target);
        const target=inputTargets.find(item=>inputKey(item.target)===key);
        const message=!state.masterEnabled?rxText('noticeMasterOff'):target?.unavailableNotice||rxText('noticeSourceUnsupported');
        send({type:'touchback-notice',target:v.row.target,message});return;
      }
      inputRequest({key:inputKey(v.row.target),target:v.row.target},{type:'touchback-opt-in',enabled:!state.enabled});
    });
    // Activation uses click only: pointerdown/up never issue duplicate touch commands.
    expand.addEventListener('click',()=>action(v,'expand'));audio.addEventListener('click',()=>action(v,'audio'));stop.addEventListener('click',()=>action(v,'stop'));
    node.addEventListener('pointerenter',()=>hold(v,true));node.addEventListener('pointerleave',()=>hold(v,false));
    node.addEventListener('pointerdown',()=>hold(v,true));node.addEventListener('pointerup',e=>{if(e.pointerType!=='mouse')hold(v,false);});
    node.addEventListener('pointercancel',()=>hold(v,false));
    node.addEventListener('focusin',()=>hold(v,true));node.addEventListener('focusout',()=>hold(v,false));
    node.addEventListener('keydown',()=>hold(v,true));
    return v;
  }
)html"+LR"html(  chrome.webview.addEventListener('message',e=>{
    const m=e.data;if(!m||typeof m!=='object')return;
    if(m.type==='ack'){
      if(masterPending===m.requestId){masterPending=null;updateTouchback(inputState);}
      const pending=inputPending.get(m.requestId);
      if(pending){
        clearTimeout(pending.timer);inputPending.delete(m.requestId);
        if(m.accepted)inputFeedback.set(pending.key,'Request accepted. Status follows sender confirmation.');
        else{
          const firmware=pending.enabling&&inputTargets.find(state=>inputKey(state.target)===pending.key)?.firmwareNotice;
          const message=firmware||m.noticeText||rxText(pending.failureKey);
          inputFeedback.set(pending.key,message);
          send({type:'touchback-notice',target:pending.target,message});
        }
        updateTouchback(inputState);
      }
      if(meetingPending===m.requestId){
        const closeLayout=closeLayoutOnAccept&&m.accepted;meetingPending=null;closeLayoutOnAccept=false;
        meetingButton('result').textContent=m.accepted?(meeting?.canPersist?'Applied':'Applied for this run'):labels.failed;
        layoutResult.textContent=m.accepted?'':labels.failed;updateMeeting(meeting);
        if(closeLayout)layoutOpen(false);
      }
      for(const v of views.values())if(v.pending===m.requestId){v.pending=null;v.audio.disabled=!!v.row.audioLocked||v.row.interactive===false;v.expand.disabled=v.stop.disabled=v.row.interactive===false;
        if(!m.accepted)v.node.title='Action was not applied. Try again.';}
      return;
    }
    if(m.type!=='frame'||!Array.isArray(m.rows))return;
    if(Object.hasOwn(m,'locale'))applyLocale(m.locale);
    if(Object.hasOwn(m,'languagePreference')&&receiverLanguage.value!==m.languagePreference)receiverLanguage.value=m.languagePreference;
    document.documentElement.classList.toggle('native-material',m.nativeMaterial===true);
    internalDebug=m.internalDebug===true;
    const toast=document.getElementById('view-toast');toast.hidden=!m.viewToast?.visible;
    const tr=m.viewToast?.bounds;
    if(tr&&['x','y','width','height'].every(k=>Number.isFinite(tr[k]))&&tr.width>0&&tr.height>0)
      Object.assign(toast.style,{left:tr.x+'px',top:tr.y+'px',width:tr.width+'px',height:tr.height+'px',bottom:'auto',transform:'none'});
    const notice=m.viewToast?.text||'',title=document.getElementById('toast-layout'),detail=document.getElementById('toast-view');
    const modeLabel=m.viewToast?.layout==='Grid layout'?labels.grid:m.viewToast?.layout==='Presentation layout'?labels.presentation:m.viewToast?.layout;
    toast.dataset.notice=String(!!notice);
    toastHelp.hidden=toast.hidden||m.viewToast?.helpAction!==true;
    toast.dataset.helpAction=String(!toastHelp.hidden);
    if(Number.isFinite(m.viewToast?.helpActionHeight))toast.style.setProperty('--touchback-help-action-height',m.viewToast.helpActionHeight+'px');
    title.textContent=notice||modeLabel||'';detail.textContent=notice?'':m.viewToast?.view==='Focus view'?rxText('focusView'):m.viewToast?.view==='Sidebar view'?rxText('sidebarView'):m.viewToast?.view||'';detail.hidden=!detail.textContent;
    updateWindow(m.window);
    updateMeeting(m.meeting);
    updateTouchback(m.touchback);
    updateTouchbackHelp(m.touchbackHelp);
    updatePairing(m.pairing);
    updateWaiting(m.waitingShare);
    const live=new Set();
    for(const row of m.rows){
      const k=key(row.target);live.add(k);let v=views.get(k);if(!v){v=create(row);views.set(k,v);}v.row=row;
      const r=row.toolbar;
      // The native rail bounds include only the slots available in this frame.
      const scale = r.width / 40;
      Object.assign(v.node.style, {left:r.x+'px', top:r.y+'px', height:(r.height/scale)+'px', transform:'scale('+scale+')'});
      updateSourceControl(v);v.expand.hidden=v.stop.hidden=!row.visible;
      v.audio.hidden=!row.visible||!!row.audioHidden;
      const expanded=row.expanded===true,expandImage=v.expand.querySelector('img'),expandAsset=expanded?sourceFullscreenExitIcon:sourceFullscreenIcon;
      v.expand.setAttribute('aria-pressed',String(expanded));v.expand.setAttribute('aria-expanded',String(expanded));
      v.expand.title=rxText(expanded?'sourceCollapse':'sourceExpand');v.expand.setAttribute('aria-label',v.expand.title);
      if(expandImage.getAttribute('src')!==expandAsset)expandImage.src=expandAsset;
      v.audio.setAttribute('aria-pressed',String(row.enabled));v.audio.classList.toggle('waiting',row.enabled&&!row.effective);
      v.audio.title=rxText(row.enabled?(row.effective?'audioMute':'audioWaiting'):'audioEnable');
      v.audio.disabled=!!v.pending||!!row.audioLocked||row.interactive===false;v.expand.disabled=v.stop.disabled=!!v.pending||row.interactive===false;
      if(row.audioLocked)v.audio.title=rxText('audioLocked');
      v.audio.setAttribute('aria-label',rxText(row.enabled?'audioMute':'audioEnable'));
      v.stop.title=rxText('sourceStop');v.stop.setAttribute('aria-label',v.stop.title);
      const audioIcon=row.enabled?sourceAudioOnIcon:sourceAudioOffIcon;
      const image=v.audio.querySelector('img');if(image.getAttribute('src')!==audioIcon)image.src=audioIcon;
    }
    for(const [k,v]of views)if(!live.has(k)){
      views.delete(k);v.expand.disabled=v.audio.disabled=v.stop.disabled=true;v.node.remove();v.control.remove();
    }
  });
  send({type:'ready'});
})();
</script></body></html>)html"; return page.c_str(); }
}
