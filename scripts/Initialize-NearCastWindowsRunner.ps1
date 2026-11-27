[CmdletBinding()]
param([switch]$NativeBuild)

$ErrorActionPreference = 'Stop'
$toolRoot = Join-Path $env:LOCALAPPDATA 'NearCastReleaseCI'
$gitBin = Join-Path $env:ProgramFiles 'Git/bin'
$ghBin = Join-Path $env:ProgramFiles 'GitHub CLI'
foreach ($tool in @((Join-Path $gitBin 'bash.exe'), (Join-Path $ghBin 'gh.exe'))) {
    if (!(Test-Path -LiteralPath $tool -PathType Leaf)) { throw "Release runner tool is missing: $tool" }
}
if (!$env:GITHUB_PATH -or !$env:GITHUB_ENV) { throw 'Run this setup inside the Windows Release job.' }
@($gitBin, $ghBin) | Out-File -FilePath $env:GITHUB_PATH -Append -Encoding utf8
$portableShell = Join-Path $toolRoot 'PowerShell/pwsh.exe'
if (Test-Path -LiteralPath $portableShell -PathType Leaf) {
    $shellRuntime = Join-Path $toolRoot 'PowerShellRuntime'
    if (Test-Path -LiteralPath (Join-Path $shellRuntime 'dotnet.exe') -PathType Leaf) {
        $env:DOTNET_ROOT = $shellRuntime
        $env:DOTNET_ROOT_X64 = $shellRuntime
        @("DOTNET_ROOT=$shellRuntime", "DOTNET_ROOT_X64=$shellRuntime") |
            Out-File -FilePath $env:GITHUB_ENV -Append -Encoding utf8
    }
    (Split-Path $portableShell -Parent) | Out-File -FilePath $env:GITHUB_PATH -Append -Encoding utf8
    $releaseShell = $portableShell
} else {
    $releaseShell = (Get-Command pwsh.exe -ErrorAction SilentlyContinue).Source
}
if (!$releaseShell) { throw 'Install PowerShell 7 for the Windows release runner.' }
& $releaseShell -NoProfile -Version
if ($LASTEXITCODE -ne 0) { throw 'PowerShell 7 did not start with the configured runner runtime.' }
'PSExecutionPolicyPreference=RemoteSigned' | Out-File -FilePath $env:GITHUB_ENV -Append -Encoding utf8
if (!$NativeBuild) { return }

$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -or !$vs) { throw 'Install the Visual Studio x64 C++ tools and Windows SDK on the release runner.' }
$vsdev = Join-Path $vs 'Common7/Tools/VsDevCmd.bat'
$variables = @(
    'INCLUDE', 'LIB', 'LIBPATH', 'VCINSTALLDIR',
    'WindowsSdkDir', 'WindowsSDKVersion', 'UniversalCRTSdkDir', 'UCRTVersion'
)
$initialPaths = $env:PATH -split ';'
$lines = & $env:ComSpec /d /c ('call "{0}" -arch=amd64 -host_arch=amd64 >NUL && set' -f $vsdev)
if ($LASTEXITCODE) { throw 'Could not initialize the Visual Studio x64 environment.' }
$developerEnvironment = @{}
foreach ($line in $lines) {
    $name, $value = $line -split '=', 2
    if ($name) { $developerEnvironment[$name] = $value }
}
if (!$developerEnvironment.VCToolsInstallDir -or !$developerEnvironment.INCLUDE -or !$developerEnvironment.LIB) {
    throw 'Visual Studio did not provide C++ headers and libraries.'
}
$installedVc = $developerEnvironment.VCToolsInstallDir.TrimEnd('\')
$vc = $installedVc
if ([version]$developerEnvironment.VCToolsVersion -lt [version]'14.50') {
    $vc = Join-Path $toolRoot 'MSVC'
}
$compiler = Join-Path $vc 'bin/HostX64/x64/cl.exe'
if (!(Test-Path -LiteralPath $compiler -PathType Leaf)) { throw "MSVC 14.50 or newer is required: $compiler" }

foreach ($name in $variables) {
    if ($developerEnvironment[$name]) {
        $value = $developerEnvironment[$name].Replace($installedVc, $vc)
        "$name=$value" | Out-File -FilePath $env:GITHUB_ENV -Append -Encoding utf8
    }
}
$paths = @($developerEnvironment.Path.Replace($installedVc, $vc) -split ';' | Where-Object { $_ -and $_ -notin $initialPaths })
[array]::Reverse($paths)
$paths | Out-File -FilePath $env:GITHUB_PATH -Append -Encoding utf8
foreach ($dir in @('CMake/bin', 'Ninja')) {
    $path = Join-Path $vs "Common7/IDE/CommonExtensions/Microsoft/CMake/$dir"
    if (!(Test-Path -LiteralPath $path -PathType Container)) { throw "Install CMake C++ tools for Windows: $path" }
    $path | Out-File -FilePath $env:GITHUB_PATH -Append -Encoding utf8
}
$cargoRoot = Join-Path $toolRoot 'cargo'
$rustupRoot = Join-Path $toolRoot 'rustup'
$npmCache = Join-Path $env:LOCALAPPDATA 'npm-cache'
$pnpmStore = Join-Path $toolRoot 'pnpm-store'
@(
    "CARGO_HOME=$cargoRoot", "RUSTUP_HOME=$rustupRoot", 'CARGO_INCREMENTAL=0', 'CMAKE_BUILD_PARALLEL_LEVEL=4',
    "NPM_CONFIG_CACHE=$npmCache", "NEARCAST_PNPM_STORE_DIR=$pnpmStore"
) |
    Out-File -FilePath $env:GITHUB_ENV -Append -Encoding utf8
(Join-Path $cargoRoot 'bin') | Out-File -FilePath $env:GITHUB_PATH -Append -Encoding utf8
Write-Host "Runner npm package cache: $npmCache"
Write-Host "Runner pnpm store: $pnpmStore"
