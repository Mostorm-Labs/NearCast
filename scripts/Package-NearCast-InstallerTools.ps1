[CmdletBinding()]
param(
    [string]$OutputRoot = "dist",
    [string]$PackageName = "NearCast-script-tools",
    [string]$ControlPlaneDebuggerExePath = "",
    [string]$AxtpctlExePath = ""
)

$ErrorActionPreference = "Stop"

Write-Warning "Package-NearCast-InstallerTools.ps1 is deprecated; use Package-NearCast-ScriptTools.ps1."

$scriptToolsArgs = @{
    OutputRoot = $OutputRoot
    PackageName = $PackageName
}
if (-not [string]::IsNullOrWhiteSpace($ControlPlaneDebuggerExePath)) {
    $scriptToolsArgs.ControlPlaneDebuggerExePath = $ControlPlaneDebuggerExePath
}
if (-not [string]::IsNullOrWhiteSpace($AxtpctlExePath)) {
    $scriptToolsArgs.AxtpctlExePath = $AxtpctlExePath
}

& (Join-Path $PSScriptRoot "Package-NearCast-ScriptTools.ps1") @scriptToolsArgs
