[CmdletBinding()]
param([switch]$Shallow)

$ErrorActionPreference = 'Stop'
$submodules = @('third_party/axent', 'third_party/uxplay')
$gitOptions = @('-c', 'core.longpaths=true')
$legacyUxPlayRedirect = 'url.https://github.com/Mostorm-Labs/NearCast-UxPlay.git.insteadOf=https://gitee.com/auditoryworks_hamedal/UxPlay.git'
$checkoutOptions = @('--init', '--recursive', '--checkout', '--force')
if ($Shallow) {
    $gitOptions += @('-c', $legacyUxPlayRedirect)
    $checkoutOptions += @('--depth', '1')
}

git @gitOptions submodule sync --recursive -- @submodules
if ($LASTEXITCODE -ne 0) { throw 'Could not sync the configured submodule URLs.' }
$before = @(git @gitOptions submodule status --recursive -- @submodules)
if ($LASTEXITCODE -ne 0) { throw 'Could not inspect existing submodules.' }
$pinned = @($before | Where-Object { $_.StartsWith(' ') }).Count
Write-Host "Submodules already at a pinned revision: $pinned of $($before.Count)"

git @gitOptions submodule update @checkoutOptions -- @submodules
if ($LASTEXITCODE -ne 0 -and !$Shallow) {
    Write-Warning 'Submodule checkout failed. Retrying with GitHub routing for legacy UxPlay URLs.'
    git @gitOptions -c $legacyUxPlayRedirect submodule update @checkoutOptions -- @submodules
}
if ($LASTEXITCODE -ne 0) { throw 'Could not check out the pinned submodules.' }

$status = @(git @gitOptions submodule status --recursive -- @submodules)
if ($LASTEXITCODE -ne 0 -or $status.Count -lt $submodules.Count -or
    @($status | Where-Object { $_ -notmatch '^ [0-9a-f]+ ' }).Count) {
    $status | Write-Host
    throw 'The recursive submodule checkout does not match the recorded commits.'
}

# Clean the reusable worktrees while leaving their Git objects in place.
$workspace = git rev-parse --show-toplevel
if ($LASTEXITCODE -ne 0 -or !$workspace) { throw 'Could not resolve the release checkout.' }
$workspace = [IO.Path]::GetFullPath($workspace)
$prefix = $workspace.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
$directories = @(git @gitOptions submodule foreach --quiet --recursive 'git rev-parse --show-toplevel')
if ($LASTEXITCODE -ne 0 -or $directories.Count -ne $status.Count) {
    throw 'Could not resolve the recursive submodule worktrees.'
}
foreach ($directory in $directories) {
    $path = [IO.Path]::GetFullPath($directory)
    if (!$path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Submodule is outside the release checkout: $path"
    }
    for ($parent = Get-Item -LiteralPath $path; $parent.FullName -ne $workspace; $parent = $parent.Parent) {
        if ($parent.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Unexpected reparse point in the release checkout: $($parent.FullName)"
        }
    }
    git -C $path @gitOptions config --local core.longpaths true
    if ($LASTEXITCODE -ne 0) { throw "Could not enable long paths for $path." }
    git -C $path clean -ffdx
    if ($LASTEXITCODE -ne 0) { throw "Could not clean the submodule worktree at $path." }
}

$changes = @(git status --porcelain --untracked-files=all --ignore-submodules=none -- @submodules)
if ($LASTEXITCODE -ne 0 -or $changes.Count) {
    $changes | Write-Host
    throw 'The source worktrees differ from the pinned checkout.'
}
foreach ($requiredPath in @(
    'third_party/axent/CMakeLists.txt',
    'third_party/axent/third_party/axtp-cpp-runtime/CMakeLists.txt',
    'third_party/axent/third_party/hidapi/CMakeLists.txt',
    'third_party/axent/third_party/IXWebSocket/CMakeLists.txt',
    'third_party/uxplay/uxplay.cpp'
)) {
    if (!(Test-Path -LiteralPath $requiredPath -PathType Leaf)) {
        throw "Submodule checkout is incomplete: $requiredPath"
    }
}
$status | Write-Host
