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
    'src/webcast/LocalWebCastBackend.cpp',
    'src/webcast/LocalWebCastSenderPage.h',
    'src/webcast/WebCastSignaling.h',
    'src/webcast/WinHttpWebSocket.cpp',
    'src/ui/AirPlayPasswordToast.cpp',
    'src/ui/PresentationControls.cpp',
    'control-plane-ws-debugger/src/control-console.ts',
    'control-plane-ws-debugger/src/main.ts',
    'control-plane-ws-debugger/src/workspace-shell.ts'
)
$forbidden = [regex]::new('NearCast receiver runtime|NearCast AirPlay password|NearCast Unified Presentation|NearCast native video|NearCast presentation controls|NearCast presentation gestures|NearCast toast input|NearCast product runtime|NearCast prerequisite required|NearCast GStreamer unavailable|NearCast installation identity|Starting nearcast\.|Another NearCast instance|"ProductName", "NearCast|"model","NearCast"|NearCast Tools Manager|NearCast diagnostic log upload|NearCast joined', [Text.RegularExpressions.RegexOptions]::IgnoreCase)
$failures = @()
foreach ($relative in $visibleFiles) {
    $path = Join-Path $Root $relative
    foreach ($line in @(Get-Content -LiteralPath $path)) {
        if ($forbidden.IsMatch($line)) {
            $failures += "${relative}: $line"
        }
    }
}
if ($failures.Count) {
    throw ("Visible NearCast branding remains:`n" + ($failures -join "`n"))
}
Write-Host 'NearHub Cast visible branding check passed.'
