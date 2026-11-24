[CmdletBinding()]
param(
    [string]$Root = ''
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($Root)) { $Root = Split-Path -Parent $PSScriptRoot }
$visibleFiles = @(
    'src/nearcast.rc.in',
    'src/main.cpp',
    'src/App.cpp',
    'src/casting/UnifiedCastHost.cpp',
    'src/casting/UnifiedAppConfiguration.cpp',
    'src/airplay/AirPlayReceiverHost.cpp',
    'src/webcast/LocalWebCastBackend.cpp',
    'src/webcast/LocalWebCastSenderPage.h',
    'src/webcast/WebCastSignaling.h',
    'src/webcast/WinHttpWebSocket.cpp',
    'src/ui/AirPlayPasswordToast.cpp',
    'src/ui/PresentationControls.cpp',
    'src/airplay/uxplay_runtime.cpp',
    'control-plane-ws-debugger/src/tools-workspace.ts',
    'control-plane-ws-debugger/src/control-console.ts',
    'control-plane-ws-debugger/src/main.ts',
    'control-plane-ws-debugger/src/workspace-shell.ts',
    'control-plane-ws-debugger/index.html',
    'control-plane-ws-debugger/src-tauri/tauri.conf.json'
)
$forbidden = [regex]::new('NearCast receiver runtime|NearCast AirPlay password|NearCast device fingerprint|NearCast Unified Presentation|NearCast native video|NearCast presentation controls|NearCast presentation gestures|NearCast toast input|NearCast product runtime|NearCast prerequisite required|NearCast GStreamer unavailable|NearCast installation identity|Starting nearcast\.|Another NearCast instance|"ProductName", "NearCast|"model","NearCast"|NearCast Tools Manager|NearCast diagnostic log upload|NearCast joined|NearCast Receiver|NearCast ControlPlane|NearCast Feedback|NearCast GStreamer Diagnostics|NearCast 日志|NearCast 安装目录|NearCast diagnostic log upload', [Text.RegularExpressions.RegexOptions]::IgnoreCase)
$failures = @()
foreach ($relative in $visibleFiles) {
    $path = Join-Path $Root $relative
    foreach ($line in @(Get-Content -LiteralPath $path)) {
        if ($forbidden.IsMatch($line)) {
            $failures += "${relative}: $line"
        }
    }
}
${presentationCopy} = Get-Content -Raw -LiteralPath (Join-Path $Root 'src/ui/PresentationControls.cpp')
if ($presentationCopy -notmatch 'region\.protocol=="hid"\?"NearHub Cast"') {
    throw 'The HID source label must use NearHub Cast branding.'
}
${scriptToolsText} = Get-Content -Raw -LiteralPath (Join-Path $Root 'scripts/Package-NearCast-ScriptTools.ps1')
if ($scriptToolsText -notmatch 'NearHub Cast script tools') { throw 'Missing Launcher script package branding.' }
$toolsText = Get-Content -Raw -LiteralPath (Join-Path $Root 'scripts/Package-NearCast-Tools.ps1')
foreach ($required in @('NearCast Tools', 'NearHub Cast Debugger.exe', 'NA20-NT10-Tail-Tool.exe')) {
    if ($toolsText -notmatch [regex]::Escape($required)) { throw "NearCast Tools package is missing visible product copy: $required" }
}
foreach ($forbiddenPackageCopy in @('# NearCast ControlPlane WS Debugger', '# NearCast Tools Manager', '# NearCast GStreamer diagnostics', '# NearCast mDNS diagnostics', 'NearCast ControlPlane WS Debugger Tauri release exe', 'NearCast tools manager', 'NearCast GStreamer diagnostics tool')) {
    if ($scriptToolsText -match [regex]::Escape($forbiddenPackageCopy)) { throw "Script-tools package retains old visible product copy: $forbiddenPackageCopy" }
}
if ($failures.Count) {
    throw ("Visible NearCast branding remains:`n" + ($failures -join "`n"))
}
Write-Host 'NearHub Cast visible branding check passed.'
