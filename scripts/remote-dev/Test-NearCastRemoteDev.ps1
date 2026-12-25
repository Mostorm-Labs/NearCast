[CmdletBinding()]
param(
    [string]$TestParent = [IO.Path]::GetTempPath(),
    [ValidateSet('Visual Studio 17 2022', 'Visual Studio 18 2026')][string]$Generator = 'Visual Studio 17 2022'
)

$ErrorActionPreference = 'Stop'

function Assert-True([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function Assert-Refused([scriptblock]$Operation, [string]$Reason) {
    try { & $Operation | Out-Null }
    catch {
        if ($_.Exception.Message -notlike "*$Reason*") { throw }
        return
    }
    throw "Expected a refusal containing '$Reason'."
}

$parent = (Get-Item -LiteralPath $TestParent -Force).FullName
$root = Join-Path $parent ('nearcast-remote-test-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $root
$completed = $false
try {
    $source = Join-Path $root 'source'
    $null = New-Item -ItemType Directory -Path $source
    @'
cmake_minimum_required(VERSION 3.21)
project(NearCastRemoteFixture LANGUAGES CXX)
enable_testing()
add_executable(UnifiedControlServiceTest tool.cpp)
add_executable(WebCastSignalingProbe tool.cpp)
add_test(NAME UnifiedControlServiceTest COMMAND UnifiedControlServiceTest)
add_test(NAME LocalWebCastSenderPageTest COMMAND ${CMAKE_COMMAND} -E true)
add_test(NAME WebCastSignalingProbeHelp COMMAND WebCastSignalingProbe)
'@ | Set-Content -LiteralPath (Join-Path $source 'CMakeLists.txt') -Encoding ASCII
    'int main() { return 0; }' | Set-Content -LiteralPath (Join-Path $source 'tool.cpp') -Encoding ASCII
    $builder = Join-Path $PSScriptRoot 'Build-NearCastRemote.ps1'
    $build = @{
        SourcePath = $source; BuildPath = (Join-Path $root 'rx/windows/x64/Release'); Role = 'rx'
        Architecture = 'x64'; Configuration = 'Release'; Generator = $Generator; TestOnly = $true
        LogPath = (Join-Path $root 'logs/rx.log'); Parallel = 1
    }
    & $builder @build
    $binary = Join-Path $build.BuildPath 'Release/UnifiedControlServiceTest.exe'
    $buildTime = (Get-Item -LiteralPath $binary).LastWriteTimeUtc
    & $builder @build
    Assert-True ((Get-Item -LiteralPath $binary).LastWriteTimeUtc -eq $buildTime) 'RX rebuild did not reuse the test executable.'

    $badBuild = $build.Clone()
    $badBuild.Configuration = 'Debug'
    Assert-Refused { & $builder @badBuild } 'CMAKE_CONFIGURATION_TYPES'
    $badBuild = $build.Clone()
    $badBuild.Role = 'tx'
    Assert-Refused { & $builder @badBuild } 'NEARCAST_REMOTE_ROLE'
    $badBuild = $build.Clone()
    $badBuild.Definitions = @{ NEARCAST_ENABLE_HID_GSTREAMER = 'ON' }
    Assert-Refused { & $builder @badBuild } 'CMake cache has a different'

    $tx = $build.Clone()
    $tx.Role = 'tx'; $tx.Configuration = 'Debug'; $tx.BuildPath = Join-Path $root 'tx/windows/x64/Debug'
    $tx.LogPath = Join-Path $root 'logs/tx.log'
    & $builder @tx
    Assert-True (Test-Path -LiteralPath (Join-Path $tx.BuildPath 'Debug/WebCastSignalingProbe.exe')) 'TX did not build in its own configuration lane.'

    $hooks = Import-Module (Join-Path $PSScriptRoot 'NearCastRuntimeChecks.psm1') -Force -PassThru
    & $hooks {
        # Keep test process inventories and snapshots separate from the real desktop.
        function script:Get-CimInstance { $script:fixtureProcesses }
        function script:Get-NearCastRuntimeStatus { $script:fixtureStatus }
    }
    $packagePath = Join-Path $root 'runtime'
    & $hooks { $script:fixtureProcesses = @() }
    Assert-NearCastRuntimeIdle 0 $packagePath 1
    & $hooks {
        $script:fixtureProcesses = @([pscustomobject]@{ ProcessId = 123; SessionId = 1; ExecutablePath = 'C:\unmanaged\nearcast.exe'; CreationDate = [DateTime]::UtcNow })
    }
    Assert-Refused { Assert-NearCastRuntimeIdle 0 $packagePath 1 } 'unmanaged or ambiguous'
    & $hooks { $script:fixtureStatus = @{ sessions = @(@{ receiverState = 'media-active' }); presentation = @{ slots = @() } } }
    Assert-Refused { Assert-NearCastRuntimeIdle 123 $packagePath 1 } 'active or pending'
    & $hooks { $script:fixtureStatus = @{ sessions = @(); presentation = @{ slots = @(@{ controlTarget = @{ slotId = 0 } }) } } }
    Assert-Refused { Assert-NearCastRuntimeIdle 123 $packagePath 1 } 'active or pending'
    & $hooks { $script:fixtureStatus = @{ sessions = @(); presentation = @{ slots = @(@{ controlTarget = $null }) } } }
    Assert-NearCastRuntimeIdle 123 $packagePath 1
    & $hooks { function script:Get-NearCastRuntimeStatus { throw 'Unavailable status' } }
    Assert-Refused { Assert-NearCastRuntimeIdle 123 $packagePath 1 } 'Unavailable status'
    Remove-Module $hooks

    $portable = Join-Path $root 'portable'
    $runtimeBin = Join-Path $portable 'runtime/gstreamer/bin'
    $null = New-Item -ItemType Directory -Path $runtimeBin -Force
    'fixture dependency' | Set-Content -LiteralPath (Join-Path $runtimeBin 'fixture.dll') -Encoding ASCII
    $fixtureExe = Join-Path $portable 'nearcast.exe'
    Add-Type -TypeDefinition @'
using System.Reflection;
[assembly: AssemblyInformationalVersion("1.2.3.4")]
public static class NearCastRemoteRuntimeFixture {
    public static void Main() { }
}
'@ -OutputAssembly $fixtureExe -OutputType ConsoleApplication
    $cli = Join-Path $root 'axtpctl.exe'
    Copy-Item -LiteralPath $fixtureExe -Destination $cli
    $receipt = & (Join-Path $PSScriptRoot 'New-NearCastDevPackage.ps1') -PortablePackagePath $portable -AxtpctlPath $cli -OutputPath $packagePath
    Assert-True ($receipt.version -eq '1.2.3.4') 'Runtime package version differs from the executable.'
    $manifestPath = Join-Path $packagePath 'runtime-manifest.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    Assert-True ('runtime/gstreamer/bin' -in $manifest.pathEntries) 'Runtime dependency PATH was lost.'
    Assert-True ((Get-FileHash -LiteralPath $manifestPath).Hash -ieq $receipt.manifestSha256) 'Runtime receipt does not match the manifest.'
    foreach ($file in $manifest.files) {
        $asset = Join-Path $packagePath $file.path
        Assert-True ((Get-FileHash -LiteralPath $asset).Hash -ieq $file.sha256) "Manifest hash mismatch for $($file.path)."
    }
    $completed = $true
    Write-Host 'NearCast remote build, package and casting guard tests passed.'
} finally {
    if ($completed) {
        $testDirectory = Get-Item -LiteralPath $root -Force
        if ($testDirectory.FullName -eq [IO.Path]::GetFullPath($root) -and $testDirectory.Parent.FullName -eq $parent -and
            !($testDirectory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            Remove-Item -LiteralPath $testDirectory.FullName -Recurse -Force
        }
    } else { Write-Host "Preserved the isolated test files at '$root'." }
}
