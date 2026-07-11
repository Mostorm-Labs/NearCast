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
    -Pattern 'NearCast expects Axent to provide cpp-runtime AXTP API targets' `
    -Message "NearCast must verify AXTP API targets are available after adding Axent."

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

Write-Host "AXTP dependency boundary check passed."
