#pragma once


namespace nearcast::ui {
// Launcher ds-theme.scss / GlassCard.vue, commit 2bb918dd99c8532566f271d5885493416bda67fe.
// Base theme remains shared by the existing source/waiting controls.
// Receiver chrome material: Launcher Figma VyCrgYgQadCLdj5nSjt0mJ,
// 6790:1557 (title), 6790:1561 (button), 6790:1575 (floating panel).
inline constexpr unsigned char ChromeOverlayAlpha=204; // Black at 80%.
inline constexpr unsigned char ChromeTitleAlpha=140;   // Black at 55%.
inline constexpr unsigned char ChromeStrokeAlpha=51;   // White at 20%.
inline constexpr unsigned char ChromeMatteAlpha=219;    // Slate at 86%.
inline constexpr unsigned char ChromeMatteTintTop=26,ChromeMatteTintBottom=5;
inline constexpr unsigned char ChromeMatteStrokeAlpha=26;
inline const wchar_t* NearHubGlassStyles(){return LR"css(
:root{--ds-base:#0c1016;--ds-surface-1:#ffffff08;--ds-surface-2:#ffffff12;--ds-surface-3:rgba(18,21,27,.86);--ds-primary:#439bfc;--ds-primary-glass:#429bfc26;--ds-glass:#ffffff1a;--ds-glass-medium:#ffffff33;--ds-content-primary:#fff;--ds-content-secondary:#ffffffb2;--ds-content-tertiary:#94a3b8;--ds-status-error:#f44336;--ds-panel-radius:20px;--ds-card-radius:40px;--ds-panel-blur:20px;--ds-panel-border:1px solid var(--ds-glass)}
:root{--rx-chrome-title:rgba(0,0,0,.55);--rx-chrome-overlay:rgba(0,0,0,.8);--rx-chrome-stroke:rgba(255,255,255,.2);--rx-chrome-blur:50px;--rx-chrome-radius:16px;--rx-chrome-button:rgba(255,255,255,.05);--rx-chrome-button-stroke:rgba(255,255,255,.1);--rx-chrome-button-shadow:0 2px 30px rgba(0,0,0,.1)}
:root{--rx-matte-fill:linear-gradient(rgba(255,255,255,.1),rgba(255,255,255,.02)),rgba(28,30,34,.86);--rx-matte-stroke:rgba(255,255,255,.1);--rx-chrome-button-shadow:inset 0 0 0 .5px rgba(0,0,0,.2)}
.glass-panel{background:var(--ds-surface-3);border:var(--ds-panel-border);border-radius:var(--ds-panel-radius);backdrop-filter:blur(var(--ds-panel-blur));-webkit-backdrop-filter:blur(var(--ds-panel-blur));color:var(--ds-content-primary)}
.code-entry{flex:1 0 160px;min-width:0;height:42px;text-align:center;overflow:hidden}
.code-label{font-size:11px;line-height:16px;color:var(--ds-content-tertiary);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.code-value{font:600 24px/26px Consolas,monospace;letter-spacing:3px;color:var(--ds-content-primary);white-space:nowrap}
.code-status{font-size:13px;line-height:26px;color:var(--ds-content-secondary);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
@media (prefers-reduced-transparency:reduce){.glass-panel{background:#131b26;backdrop-filter:none;-webkit-backdrop-filter:none}}
@media (prefers-reduced-transparency:reduce){:root #window-toolbar,:root #meeting-menu,:root #view-toast{background:#000;backdrop-filter:none;-webkit-backdrop-filter:none}}
@media (forced-colors:active){.glass-panel{background:Canvas;color:CanvasText;border-color:CanvasText}.code-value,.code-label,.code-status{color:CanvasText}}
@media (forced-colors:active){:root #window-toolbar,:root #meeting-menu,:root #view-toast{background:Canvas;color:CanvasText;border-color:CanvasText;backdrop-filter:none;-webkit-backdrop-filter:none}:root #window-toolbar button{background:ButtonFace;color:ButtonText;border-color:ButtonText;box-shadow:none}}
)css";}
}
