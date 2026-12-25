[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateSet('Check', 'Reconnect', 'Build', 'Status', 'Cleanup', 'Deploy', 'Rollback')][string]$Action,
    [ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9._-]*$')][string]$Task,
    [string]$Root,
    [string]$RegistrationDirectory,
    [string]$Branch,
    [ValidatePattern('^[a-fA-F0-9]{40}$')][string]$ExpectedCommit,
    [ValidateSet('rx', 'tx')][string]$Role = 'rx',
    [ValidateSet('x64', 'ARM64')][string]$Architecture = 'x64',
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel')][string]$Configuration = 'Release',
    [ValidateSet('Visual Studio 17 2022', 'Visual Studio 18 2026')][string]$Generator = 'Visual Studio 17 2022',
    [string]$ToolchainFile,
    [hashtable]$Definitions = @{},
    [ValidateRange(1, 32)][int]$Parallel = 2,
    [switch]$AllowDirty,
    [switch]$TestOnly,
    [switch]$PackageReady,
    [string]$PackagePath,
    [ValidatePattern('^[a-fA-F0-9]{64}$')][string]$ManifestSha256,
    [switch]$Activate,
    [switch]$AuthorizeSwitch,
    [int]$SessionId,
    [string[]]$CleanupPath,
    [switch]$ApplyCleanup
)

$ErrorActionPreference = 'Stop'
if ($Action -notin @('Check', 'Status') -and !$Task) { throw "$Action requires the stable NearCast -Task." }
$pin = & (Join-Path $PSScriptRoot 'Read-NearCastFoundationPin.ps1')
if (!$RegistrationDirectory) {
    $RegistrationDirectory = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'axfoundation/windows-remote-dev'
}
$registrationPath = Join-Path $RegistrationDirectory 'device.json'
if (!(Test-Path -LiteralPath $registrationPath -PathType Leaf)) {
    throw 'The device has no registered axfoundation environment. Run Initialize-NearCastDevHost.ps1 on the initiating computer.'
}
# Use the pointer only to locate the pinned tool. The upstream discovery call validates the registration.
$pointer = Get-Content -LiteralPath $registrationPath -Raw -Encoding UTF8 | ConvertFrom-Json
if ($pointer.root -notmatch '^[A-Za-z]:[\\/]') { throw 'The registered axfoundation root is missing or invalid.' }
$registeredRoot = [IO.Path]::GetFullPath($pointer.root)
if ($Root -and [IO.Path]::GetFullPath($Root).TrimEnd('\', '/') -ine $registeredRoot.TrimEnd('\', '/')) {
    throw 'The requested root differs from the axfoundation device registration.'
}
$toolsPath = Join-Path $registeredRoot "tools/axfoundation/$($pin.version)"
if (!(Test-Path -LiteralPath (Join-Path $toolsPath 'status.ps1') -PathType Leaf)) {
    throw "The registered device lacks the pinned axfoundation tools version $($pin.version)."
}
if ((Get-FileHash -LiteralPath (Join-Path $toolsPath 'release.json') -Algorithm SHA256).Hash -ine $pin.manifestSha256) {
    throw 'The installed axfoundation manifest differs from the reviewed NearCast pin.'
}

function Invoke-AxFoundation([string]$Tool, [hashtable]$Arguments) {
    $global:LASTEXITCODE = 0
    $result = & (Join-Path $toolsPath "$Tool.ps1") @Arguments -RegistrationDirectory $RegistrationDirectory -Json
    if ($LASTEXITCODE -ne 0) {
        if ($result) { Write-Host ($result -join [Environment]::NewLine) }
        throw "axfoundation $Tool exited with code $LASTEXITCODE."
    }
    $result | ConvertFrom-Json -ErrorAction Stop
}

function Get-NearCastToolchainIdentity {
    $report = Invoke-AxFoundation 'doctor' @{ Root = $registeredRoot }
    $locations = @(foreach ($name in @('MSVC', 'WindowsSDK', 'CMake')) {
        $tool = $report.tools | Where-Object name -eq $name
        if (!$tool.selected.version -or $tool.state -eq 'incompatible') {
            throw "axfoundation could not verify a compatible $name. Run Invoke-NearCastDev.ps1 -Action Check."
        }
        "$name $($tool.selected.version) $($tool.selected.path)"
        $tool.locations | ForEach-Object { "$($_.version) $($_.path)" } | Sort-Object
    })
    $sha256 = [Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes($locations -join "`n")
        'msvc-sdk-cmake:' + [BitConverter]::ToString($sha256.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
    } finally { $sha256.Dispose() }
}

$device = Invoke-AxFoundation 'status' @{ Discover = $true }
if ($device.toolVersion -cne $pin.version -or $device.root.TrimEnd('\', '/') -ine $registeredRoot.TrimEnd('\', '/') -or
    $device.toolsPath.TrimEnd('\', '/') -ine $toolsPath.TrimEnd('\', '/')) {
    throw 'The registered axfoundation version or path differs from the NearCast pin.'
}
$parameters = @{ Root = $registeredRoot; Project = 'nearcast' }
if ($Task) { $parameters.Task = $Task }
$workspaceOptions = $parameters.Clone()
if ($Branch) { $workspaceOptions.Branch = $Branch }
if ($ExpectedCommit) { $workspaceOptions.ExpectedCommit = $ExpectedCommit }

switch ($Action) {
    'Check' {
        [ordered]@{
            doctor = Invoke-AxFoundation 'doctor' @{ Root = $registeredRoot }
            status = Invoke-AxFoundation 'status' @{ Root = $registeredRoot }
        } | ConvertTo-Json -Depth 20
    }
    'Status' { Invoke-AxFoundation 'status' $parameters | ConvertTo-Json -Depth 20 }
    'Reconnect' {
        $workspaceOptions.Action = 'Inspect'
        [ordered]@{
            workspace = Invoke-AxFoundation 'workspace' $workspaceOptions
            status = Invoke-AxFoundation 'status' $parameters
        } | ConvertTo-Json -Depth 20
    }
    'Build' {
        if ($PackageReady -and ($Role -ne 'rx' -or $TestOnly)) {
            throw 'PackageReady requires a full RX build with its GStreamer SDK configured.'
        }
        $workspaceOptions.Toolchain = Get-NearCastToolchainIdentity
        $lock = $parameters.Clone()
        $lock.Scope = 'Workspace'
        $lock.Action = 'Acquire'
        $lease = Invoke-AxFoundation 'lock' $lock
        if (!$lease.id) { throw 'axfoundation did not return a workspace lease ID.' }
        $lock.LeaseId = $lease.id
        try {
            $workspaceOptions.Action = 'Inspect'
            $workspace = (Invoke-AxFoundation 'workspace' $workspaceOptions).workspace
            $checkout = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../..')).FullName
            if ($workspace.path.TrimEnd('\', '/') -ine $checkout.TrimEnd('\', '/')) {
                throw "Run the NearCast build entry point from the registered task checkout '$($workspace.path)'."
            }
            $workspaceOptions.Action = 'Build'
            $workspaceOptions.LeaseId = $lease.id
            $workspaceOptions.Target = $Role
            $workspaceOptions.Platform = 'windows'
            $workspaceOptions.Architecture = $Architecture
            $workspaceOptions.Configuration = $Configuration
            $workspaceOptions.Generator = $Generator
            if ($ToolchainFile) {
                $ToolchainFile = (Get-Item -LiteralPath $ToolchainFile).FullName
                $workspaceOptions.ToolchainFile = $ToolchainFile
            }
            if ($AllowDirty) { $workspaceOptions.AllowDirty = $true }
            $result = Invoke-AxFoundation 'workspace' $workspaceOptions
            $logName = 'build-{0}-{1}-{2}-{3}.log' -f $Role, $Architecture, $Configuration, [Guid]::NewGuid().ToString('N')
            $logPath = Join-Path $registeredRoot "logs/nearcast/$Task/$logName"
            $lock.Action = 'Heartbeat'
            Invoke-AxFoundation 'lock' $lock | Out-Null
            & (Join-Path $PSScriptRoot 'Build-NearCastRemote.ps1') -SourcePath $result.build.source -BuildPath $result.build.path `
                -Role $Role -Architecture $Architecture -Configuration $Configuration -Generator $Generator `
                -Definitions $Definitions -Toolchain $ToolchainFile -LogPath $logPath -Parallel $Parallel `
                -TestOnly:$TestOnly -PackageReady:$PackageReady
            [pscustomobject]@{ workspace = $workspace.path; commit = $workspace.commit; build = $result.build.path; log = $logPath } |
                ConvertTo-Json
        } finally {
            $lock.Action = 'Release'
            Invoke-AxFoundation 'lock' $lock | Out-Null
        }
    }
    'Cleanup' {
        if ($CleanupPath) { $parameters.Path = $CleanupPath }
        if ($ApplyCleanup) {
            if (!$CleanupPath) { throw 'Supply the exact task-owned path that was reviewed in the cleanup preview.' }
            $parameters.Apply = $true
            $parameters.ConfirmRegenerable = $true
        }
        Invoke-AxFoundation 'cleanup' $parameters | ConvertTo-Json -Depth 20
    }
    'Deploy' {
        if (!$PackagePath -or !$ManifestSha256) { throw 'Deploy requires the prepared package path and manifest SHA-256.' }
        if ($Activate -and (!$AuthorizeSwitch -or $SessionId -le 0)) {
            throw 'Foreground activation requires explicit switch authorization and a verified interactive session ID.'
        }
        $parameters.PackagePath = (Get-Item -LiteralPath $PackagePath).FullName
        $parameters.ManifestSha256 = $ManifestSha256
        $manifest = Join-Path $parameters.PackagePath 'runtime-manifest.json'
        if ((Get-FileHash -LiteralPath $manifest -Algorithm SHA256).Hash -ine $ManifestSha256) {
            throw 'The runtime manifest differs from the prepared package receipt.'
        }
        $package = Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($package.project -cne 'nearcast' -or $package.entrypoint -cne 'nearcast.exe' -or
            $package.guardCheck -cne 'Guard-NearCastRuntime.ps1' -or $package.healthCheck -cne 'Test-NearCastRuntimeHealth.ps1') {
            throw 'Prepare a NearCast runtime package with New-NearCastDevPackage.ps1 before staging or switching.'
        }
        $parameters.Version = $package.version
        if ($Activate) {
            $parameters.Activate = $true
            $parameters.AuthorizeSwitch = $true
            $parameters.Mode = 'Foreground'
            $parameters.SessionId = $SessionId
        }
        Invoke-AxFoundation 'deploy' $parameters | ConvertTo-Json -Depth 20
    }
    'Rollback' {
        if (!$AuthorizeSwitch -or $SessionId -le 0) {
            throw 'Foreground rollback requires explicit switch authorization and a verified interactive session ID.'
        }
        $parameters.AuthorizeSwitch = $true
        $parameters.Mode = 'Foreground'
        $parameters.SessionId = $SessionId
        Invoke-AxFoundation 'rollback' $parameters | ConvertTo-Json -Depth 20
    }
}
