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

function Assert-SourceTreeDoesNotUseRuntimeMedia {
    param(
        [string]$Root,
        [string[]]$SearchRoots,
        [string[]]$AllowedRelativePaths
    )

    $normalizedRoot = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    $allowed = @{}
    foreach ($relativePath in $AllowedRelativePaths) {
        $allowed[$relativePath.Replace('\', '/')] = $true
    }

    $patterns = @(
        '(?m)#\s*include\s*[<"](?:profiles/media|stream)/',
        '\baxtp::(?:mediahost|stream)::',
        '\baxtp::StreamPayload\b'
    )

    foreach ($searchRoot in $SearchRoots) {
        $fullSearchRoot = Join-Path $normalizedRoot $searchRoot
        Get-ChildItem -LiteralPath $fullSearchRoot -Recurse -File |
            Where-Object { $_.Extension -in @('.cpp', '.h', '.hpp', '.inc') } |
            ForEach-Object {
                $relativePath = $_.FullName.Substring($normalizedRoot.Length).TrimStart('\', '/').Replace('\', '/')
                if (-not $allowed.ContainsKey($relativePath)) {
                    $text = Remove-CppComments (Get-Content -LiteralPath $_.FullName -Raw)
                    foreach ($pattern in $patterns) {
                        if ($text -match $pattern) {
                            throw "NearCast production code/test must use encoded-media DTOs instead of cpp-runtime media types: $relativePath"
                        }
                    }
                }
            }
    }
}

$cmakeLists = Join-Path $RepoRoot "CMakeLists.txt"
$gitmodules = Join-Path $RepoRoot ".gitmodules"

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
    -Pattern 'NearCast expects Axent to provide the cpp-runtime AXTP SDK used by remaining generated IDs' `
    -Message "NearCast must keep the AXTP SDK explicit while production sources still use generated IDs."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast legacy 7010 characterization tests require the cpp-runtime media profile' `
    -Message "NearCast must document that the remaining media profile requirement belongs only to legacy 7010 tests."

Assert-FileDoesNotContain `
    -Path $cmakeLists `
    -Pattern '(?s)target_link_libraries\s*\(\s*(?:nearcast|AxentMediaBridgeTest|AxentMediaLifecycleShadowTest|EmbeddedAxentSourceTest)\b[^)]*(?:axtp_media_profile|axtp::media_profile|axtp_stream|axtp::stream)' `
    -Message "NearCast production media targets must not link cpp-runtime media profile or Host stream targets."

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
    -Pattern 'NearCast expects Axent to provide its concrete HID transport target' `
    -Message "NearCast must verify Axent provides the concrete HID transport used by its media source."

Assert-FileDoesNotContain `
    -Path $cmakeLists `
    -Pattern 'axtp_json_rpc|axtp::transport_websocket_ix' `
    -Message "NearCast CMake must not link cpp-runtime JSON-RPC or WebSocket control targets directly."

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

Assert-SourceTreeDoesNotUseRuntimeMedia `
    -Root $RepoRoot `
    -SearchRoots @("src", "tests") `
    -AllowedRelativePaths @(
        "src/hid/HidAxtpRuntimeHost.cpp",
        "src/hid/HidAxtpRuntimeHost.h",
        "tests/hid_axtp_protocol_test.cpp",
        "tests/hid_axtp_websocket_control_test.cpp"
    )

Write-Host "AXTP dependency boundary check passed."
