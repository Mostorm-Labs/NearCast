[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PortablePackagePath,
    [Parameter(Mandatory)][string]$AxtpctlPath,
    [Parameter(Mandatory)][string]$OutputPath,
    [ValidateRange(1, 65535)][int]$ControlPort = 7020
)

$ErrorActionPreference = 'Stop'

function Assert-PlainPath([string]$Path) {
    for ($parent = $Path; $parent; $parent = [IO.Path]::GetDirectoryName($parent)) {
        $item = Get-Item -LiteralPath $parent -Force -ErrorAction Stop
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Runtime packaging cannot traverse a junction or symlink: '$parent'."
        }
    }
}

$portable = (Get-Item -LiteralPath $PortablePackagePath -Force -ErrorAction Stop).FullName
$cli = Get-Item -LiteralPath $AxtpctlPath -Force -ErrorAction Stop
$output = $PSCmdlet.GetUnresolvedProviderPathFromPSPath($OutputPath)
$outputParent = Split-Path -Parent $output
if (!$outputParent -or (Test-Path -LiteralPath $output)) { throw 'Choose a new runtime package directory.' }
Assert-PlainPath $portable
Assert-PlainPath $cli.FullName
Assert-PlainPath $outputParent
if ($output.StartsWith($portable.TrimEnd('\', '/') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The output package must be outside the source package.'
}

$receiver = Get-Item -LiteralPath (Join-Path $portable 'nearcast.exe') -Force
$version = $receiver.VersionInfo.ProductVersion
if ($receiver.Attributes -band [IO.FileAttributes]::ReparsePoint -or $version -notmatch '^\d+\.\d+\.\d+\.\d+$') {
    throw 'The input must contain a regular NearCast EXE with a four-field product version.'
}
if ($cli.PSIsContainer -or $cli.Name -ine 'axtpctl.exe') { throw 'Supply the Axent CLI from the matching build.' }

$hooks = @('Guard-NearCastRuntime.ps1', 'Test-NearCastRuntimeHealth.ps1',
    'NearCastRuntimeChecks.psm1', 'nearcast-status-query.json')
$reserved = @('runtime-manifest.json', 'axtpctl.exe') + $hooks
$pending = [Collections.Generic.Queue[string]]::new()
$pending.Enqueue($portable)
$payload = [ordered]@{}
while ($pending.Count) {
    foreach ($item in (Get-ChildItem -LiteralPath $pending.Dequeue() -Force)) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Runtime package contains a junction or symlink: '$($item.FullName)'."
        }
        $relative = $item.FullName.Substring($portable.TrimEnd('\', '/').Length + 1).Replace('\', '/')
        if ($relative -in $reserved) { throw "Source package already contains '$relative'." }
        if ($item.PSIsContainer) { $pending.Enqueue($item.FullName) }
        else { $payload[$relative] = $item.FullName }
    }
}
$payload['axtpctl.exe'] = $cli.FullName
foreach ($hook in $hooks) { $payload[$hook] = Join-Path $PSScriptRoot $hook }

$null = New-Item -ItemType Directory -Path $output -ErrorAction Stop
$files = @(foreach ($relative in ($payload.Keys | Sort-Object)) {
    $target = Join-Path $output $relative
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force
    Copy-Item -LiteralPath $payload[$relative] -Destination $target -ErrorAction Stop
    [ordered]@{
        path = $relative
        bytes = (Get-Item -LiteralPath $target).Length
        sha256 = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()
    }
})
$pathEntries = @(foreach ($directory in @('runtime/gstreamer/bin', 'runtime/vcpkg/bin', 'runtime/dnssd/Bin', 'runtime/webview2')) {
    if ($payload.Keys -like "$directory/*") { $directory }
})
$manifest = [ordered]@{
    schemaVersion = 1
    project = 'nearcast'
    version = $version
    entrypoint = 'nearcast.exe'
    arguments = @('--profile', 'unified', '--control-bind', '127.0.0.1', '--control-port', [string]$ControlPort)
    pathEntries = $pathEntries
    guardCheck = 'Guard-NearCastRuntime.ps1'
    healthCheck = 'Test-NearCastRuntimeHealth.ps1'
    files = $files
}
$manifestPath = Join-Path $output 'runtime-manifest.json'
[IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false))
[pscustomobject]@{
    path = $output
    version = $version
    manifestSha256 = (Get-FileHash -LiteralPath $manifestPath -Algorithm SHA256).Hash.ToLowerInvariant()
}
