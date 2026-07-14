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

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern '(?s)option\(NEARCAST_BUILD_LEGACY_7010.*?OFF\)' `
    -Message "NearCast must make the deprecated 7010 provider an explicit default-OFF build option."

Assert-FileDoesNotContain `
    -Path $cmakeLists `
    -Pattern 'AXTP_CPP_RUNTIME_BUILD_TOOLS' `
    -Message "NearCast must not reference the removed cpp-runtime BUILD_TOOLS option."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast expected Axent to provide its public control status contract' `
    -Message "NearCast must require the Axent control contract instead of cpp-runtime generated IDs."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NEARCAST_BUILD_LEGACY_7010=ON requires cpp-runtime target' `
    -Message "NearCast must keep cpp-runtime requirements inside the optional legacy 7010 target."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'add_library\(nearcast_legacy_7010 STATIC' `
    -Message "NearCast must isolate the deprecated Host in nearcast_legacy_7010."

Assert-FileContains `
    -Path $runNearCast `
    -Pattern 'set "NC_HID_WS_PORT="' `
    -Message "Run-NearCast must not enable the deprecated 7010 port by default."

Assert-FileDoesNotContain `
    -Path $runNearCast `
    -Pattern '(?m)^\s*call :append_default_value "--hid-ws-port"' `
    -Message "Run-NearCast must not unconditionally pass the deprecated 7010 port."

Assert-CMakeTargetsDoNotLinkCppRuntime `
    -Path $cmakeLists `
    -AllowedTargets @(
        "nearcast_legacy_7010",
        "HidAxtpProtocolTest",
        "HidAxtpWebSocketControlTest"
    )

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
    -AllowedRelativePaths @(
        "src/hid/HidAxtpRuntimeHost.cpp",
        "src/hid/HidAxtpRuntimeHost.h",
        "tests/hid_axtp_protocol_test.cpp",
        "tests/hid_axtp_websocket_control_test.cpp"
    )

Write-Host "AXTP dependency boundary check passed."
