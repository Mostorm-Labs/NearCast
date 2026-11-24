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
if ($ControlPlaneDebuggerExePath -or $AxtpctlExePath) {
    Write-Warning "Use Package-NearCast-Tools.ps1 to package executable tools."
}

& (Join-Path $PSScriptRoot "Package-NearCast-ScriptTools.ps1") @scriptToolsArgs
