param(
    [string]$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
)

$ErrorActionPreference = "Stop"

function Assert-FileContains {
    param(
        [string]$Path,
        [string]$Pattern,
        [string]$Message
    )
    $text = Get-Content -LiteralPath $Path -Raw
    if ($text -notmatch $Pattern) {
        throw $Message
    }
}

function Assert-FileDoesNotContain {
    param(
        [string]$Path,
        [string]$Pattern,
        [string]$Message
    )
    $text = Get-Content -LiteralPath $Path -Raw
    if ($text -match $Pattern) {
        throw $Message
    }
}

function Remove-CppComments {
    param([string]$Text)

    $withoutBlocks = [regex]::Replace($Text, '(?s)/\*.*?\*/', '')
    return [regex]::Replace($withoutBlocks, '(?m)//[^\r\n]*', '')
}

function Assert-CMakeTargetsDoNotLinkCppRuntime {
    param(
        [string]$Path,
        [string[]]$AllowedTargets
    )

    $allowed = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    foreach ($target in $AllowedTargets) {
        $null = $allowed.Add($target)
    }

    $text = Get-Content -LiteralPath $Path -Raw
    $withoutComments = [regex]::Replace($text, '(?m)#[^\r\n]*', '')
    $commands = [regex]::Matches(
        $withoutComments,
        '(?s)target_link_libraries\s*\(\s*([A-Za-z0-9_.:+-]+)\b(.*?)\)'
    )

    foreach ($command in $commands) {
        $target = $command.Groups[1].Value
        if ($allowed.Contains($target)) {
            continue
        }

        $dependencies = $command.Groups[2].Value
        if ($dependencies -cmatch '(?<![A-Za-z0-9_:])axtp_[A-Za-z0-9_]+|(?<![A-Za-z0-9_:])axtp::[A-Za-z0-9_]+') {
            throw "NearCast target '$target' must not link cpp-runtime targets directly."
        }
    }
}

function Assert-SourceTreeDoesNotUseCppRuntime {
    param(
        [string]$Root,
        [string[]]$SearchRoots,
        [string[]]$AllowedRelativePaths
    )

    $normalizedRoot = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    $allowed = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    foreach ($relativePath in $AllowedRelativePaths) {
        $null = $allowed.Add($relativePath.Replace('\', '/'))
    }

    $patterns = @(
        '(?m)#\s*include\s*[<"](?:axtp_[A-Za-z0-9_]+\.(?:h|hpp)|core/(?:protocol|runtime|support)/|json_rpc/|profiles/|sdk/|stream/|transports/)',
        '\baxtp::'
    )

    foreach ($searchRoot in $SearchRoots) {
        $fullSearchRoot = Join-Path $normalizedRoot $searchRoot
        Get-ChildItem -LiteralPath $fullSearchRoot -Recurse -File |
            Where-Object { $_.Extension -in @('.cpp', '.h', '.hpp', '.inc') } |
            ForEach-Object {
                $relativePath = $_.FullName.Substring($normalizedRoot.Length).TrimStart('\', '/').Replace('\', '/')
                if (-not $allowed.Contains($relativePath)) {
                    $text = Remove-CppComments (Get-Content -LiteralPath $_.FullName -Raw)
                    foreach ($pattern in $patterns) {
                        if ($text -cmatch $pattern) {
                            throw "NearCast production code/test must use Axent contracts instead of cpp-runtime APIs: $relativePath"
                        }
                    }
                }
            }
    }
}

$cmakeLists = Join-Path $RepoRoot "CMakeLists.txt"
$gitmodules = Join-Path $RepoRoot ".gitmodules"
$runNearCast = Join-Path $RepoRoot "scripts/Run-NearCast.bat"
$mainSource = Join-Path $RepoRoot "src/main.cpp"
$nearcastAgents = Join-Path $RepoRoot "AGENTS.md"
$nearcastBoundaries = Join-Path $RepoRoot "docs/architecture/LAYER_BOUNDARIES.md"
$nearcastReadme = Join-Path $RepoRoot "README.md"

foreach ($requiredDoc in @($nearcastAgents, $nearcastBoundaries, $nearcastReadme)) {
    if (-not (Test-Path -LiteralPath $requiredDoc -PathType Leaf)) {
        throw "NearCast layer-boundary entry document is missing: $requiredDoc"
    }
}
Assert-FileContains -Path $nearcastAgents -Pattern 'docs/architecture/LAYER_BOUNDARIES\.md' `
    -Message "NearCast AGENTS.md must point to the layer-boundary document."
Assert-FileContains -Path $nearcastReadme -Pattern 'docs/architecture/LAYER_BOUNDARIES\.md' `
    -Message "NearCast README must link the layer-boundary document."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS ON CACHE BOOL "" FORCE\)' `
    -Message "NearCast must let Axent provide concrete transport dependencies."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast production HID requires NEARCAST_ENABLE_AXENT_EMBEDDED=ON' `
    -Message "NearCast must fail configure if Axent embedded mode is disabled."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXENT_USE_EXTERNAL_AXTP_RUNTIME OFF CACHE BOOL "" FORCE\)' `
    -Message "NearCast must let Axent provide the AXTP runtime dependency tree."

Assert-FileDoesNotContain `
    -Path $cmakeLists `
    -Pattern 'AXTP_CPP_RUNTIME_BUILD_TOOLS' `
    -Message "NearCast must not reference the removed cpp-runtime BUILD_TOOLS option."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast expected Axent to provide its public control status contract' `
    -Message "NearCast must require the Axent control contract instead of cpp-runtime generated IDs."

Assert-FileDoesNotContain `
    -Path $runNearCast `
    -Pattern 'NC_HID_WS_PORT|--hid-ws-port' `
    -Message "Run-NearCast must not expose the removed HID 7010 port."

Assert-FileDoesNotContain `
    -Path $mainSource `
    -Pattern 'NEARCAST_BUILD_LEGACY_7010|HidProviderMode::Legacy|ValidateLegacy7010Options|websocketPortExplicit' `
    -Message "NearCast CLI must not retain the HID 7010 implementation or option state."

Assert-FileContains `
    -Path $mainSource `
    -Pattern '--hid-ws-port has been removed; use the Axent-backed 7020 ControlPlane' `
    -Message "The removed HID 7010 port must fail fast instead of falling through to unknown-argument handling."

Assert-FileContains `
    -Path $mainSource `
    -Pattern '(?s)arg == L"--hid-ws-port".{0,160}parsed\.valid = false' `
    -Message "The removed HID 7010 port tombstone must invalidate startup."

Assert-FileContains `
    -Path $mainSource `
    -Pattern '(?s)value == L"legacy".{0,160}parsed\.valid = false' `
    -Message "The removed legacy HID provider tombstone must invalidate startup."

Assert-FileDoesNotContain `
    -Path $cmakeLists `
    -Pattern 'NEARCAST_BUILD_LEGACY_7010|nearcast_legacy_7010|HidAxtpRuntimeHost|HidAxtpProtocolTest|HidAxtpWebSocketControlTest|axtp::media_profile|axtp::stream' `
    -Message "NearCast must not retain the removed HID 7010 provider or runtime media targets."

Assert-CMakeTargetsDoNotLinkCppRuntime `
    -Path $cmakeLists `
    -AllowedTargets @()

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast expected Axent to provide its AXTP control endpoint' `
    -Message "NearCast must require the Axent-owned AXTP control endpoint."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'axent::axtp_control_endpoint' `
    -Message "NearCast production and characterization targets must link the Axent control endpoint."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'axent::control_contract' `
    -Message "NearCast production code must link the Axent control status contract explicitly."

foreach ($controlSource in @(
        "src/control/ControlPlane.h",
        "src/control/ControlPlane.cpp"
    )) {
    Assert-FileDoesNotContain `
        -Path (Join-Path $RepoRoot $controlSource) `
        -Pattern 'axtp::|core/runtime|json_rpc|transports/websocket' `
        -Message "NearCast ControlPlane must use Axent contracts instead of cpp-runtime types: $controlSource"
}

Assert-FileDoesNotContain `
    -Path (Join-Path $RepoRoot "src/App.cpp") `
    -Pattern 'axtp::ErrorCode|axtp_ids_generated' `
    -Message "NearCast product control handlers must return Axent control status values."

Assert-FileDoesNotContain `
    -Path $cmakeLists `
    -Pattern 'add_subdirectory\(third_party/axtp-cpp-runtime' `
    -Message "NearCast must not add cpp-runtime directly; Axent owns that dependency."

Assert-FileDoesNotContain `
    -Path $gitmodules `
    -Pattern 'path = third_party/axtp-cpp-runtime' `
    -Message "NearCast must not track cpp-runtime as a duplicate top-level submodule."

Assert-FileDoesNotContain `
    -Path $gitmodules `
    -Pattern 'path = third_party/hidapi' `
    -Message "NearCast must not track hidapi as a duplicate top-level submodule."

Assert-FileDoesNotContain `
    -Path $gitmodules `
    -Pattern 'path = third_party/IXWebSocket' `
    -Message "NearCast must not track IXWebSocket as a duplicate top-level submodule."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'add_subdirectory\(third_party/axent EXCLUDE_FROM_ALL\)' `
    -Message "NearCast must add Axent as an embedded third-party source provider."

Assert-FileContains `
    -Path $gitmodules `
    -Pattern 'path = third_party/axent' `
    -Message "NearCast must track Axent as a top-level submodule."

Assert-FileContains `
    -Path $gitmodules `
    -Pattern 'url = https://github\.com/Mostorm-Labs/Axent\.git' `
    -Message "NearCast must track the Mostorm-Labs Axent repository."

Assert-FileContains `
    -Path $gitmodules `
    -Pattern 'branch = main' `
    -Message "NearCast must track the stable Axent main branch."

foreach ($requiredPath in @(
        "third_party/axent/CMakeLists.txt",
        "third_party/axent/third_party/axtp-cpp-runtime/CMakeLists.txt",
        "third_party/axent/third_party/hidapi/CMakeLists.txt",
        "third_party/axent/third_party/IXWebSocket/CMakeLists.txt"
    )) {
    $fullPath = Join-Path $RepoRoot $requiredPath
    if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
        throw "Required AXTP dependency path is missing: $requiredPath"
    }
}

Assert-SourceTreeDoesNotUseCppRuntime `
    -Root $RepoRoot `
    -SearchRoots @("src", "tests") `
    -AllowedRelativePaths @()

foreach ($removedPath in @(
        "src/hid/HidAxtpRuntimeHost.cpp",
        "src/hid/HidAxtpRuntimeHost.h",
        "tests/hid_axtp_protocol_test.cpp",
        "tests/hid_axtp_websocket_control_test.cpp"
    )) {
    if (Test-Path -LiteralPath (Join-Path $RepoRoot $removedPath)) {
        throw "Removed HID 7010 source unexpectedly exists: $removedPath"
    }
}

Write-Host "AXTP dependency boundary check passed."
