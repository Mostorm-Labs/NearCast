#pragma once


namespace nearcast::ui {
// Launcher ds-theme.scss / GlassCard.vue, commit 2bb918dd99c8532566f271d5885493416bda67fe.
// Adapted to the receiver: white codes, a subtler border and a darker single
// translucent surface. The native popup mirrors the tint with alpha 220/255.
inline const wchar_t* NearHubGlassStyles(){return LR"css(
:root{--ds-base:#0c1016;--ds-surface-1:#ffffff08;--ds-surface-2:#ffffff12;--ds-surface-3:rgba(18,21,27,.86);--ds-primary:#439bfc;--ds-primary-glass:#429bfc26;--ds-glass:#ffffff1a;--ds-glass-medium:#ffffff33;--ds-content-primary:#fff;--ds-content-secondary:#ffffffb2;--ds-content-tertiary:#94a3b8;--ds-status-error:#f44336;--ds-panel-radius:20px;--ds-card-radius:40px;--ds-panel-blur:20px;--ds-panel-border:1px solid var(--ds-glass)}
.glass-panel{background:var(--ds-surface-3);border:var(--ds-panel-border);border-radius:var(--ds-panel-radius);backdrop-filter:blur(var(--ds-panel-blur));-webkit-backdrop-filter:blur(var(--ds-panel-blur));color:var(--ds-content-primary)}
.code-entry{flex:1 0 160px;min-width:0;height:42px;text-align:center;overflow:hidden}
.code-label{font-size:11px;line-height:16px;color:var(--ds-content-tertiary);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.code-value{font:600 24px/26px Consolas,monospace;letter-spacing:3px;color:var(--ds-content-primary);white-space:nowrap}
.code-status{font-size:13px;line-height:26px;color:var(--ds-content-secondary);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
@media (prefers-reduced-transparency:reduce){.glass-panel{background:#131b26;backdrop-filter:none;-webkit-backdrop-filter:none}}
@media (forced-colors:active){.glass-panel{background:Canvas;color:CanvasText;border-color:CanvasText}.code-value,.code-label,.code-status{color:CanvasText}}
)css";}
}
