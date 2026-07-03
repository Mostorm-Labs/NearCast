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
    -Pattern 'add_subdirectory\(third_party/IXWebSocket EXCLUDE_FROM_ALL\)' `
    -Message "NearCast must add IXWebSocket before axtp-cpp-runtime."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'add_subdirectory\(third_party/hidapi EXCLUDE_FROM_ALL\)' `
    -Message "NearCast must add hidapi before axtp-cpp-runtime."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXTP_CPP_RUNTIME_BUILD_TOOLS OFF CACHE BOOL "" FORCE\)' `
    -Message "NearCast must not build cpp-runtime tools in the product build."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast owns concrete AXTP transport dependencies' `
    -Message "NearCast must keep a CMake guard for concrete AXTP transport dependency ownership."

Assert-FileDoesNotContain `
    -Path $cmakeLists `
    -Pattern 'set\(AXTP_CPP_RUNTIME_TOOLS_FETCH_DEPS ON' `
    -Message "NearCast must not enable cpp-runtime tool dependency fetching."

Assert-FileContains `
    -Path $gitmodules `
    -Pattern 'path = third_party/hidapi' `
    -Message "NearCast must track hidapi as a top-level submodule."

Assert-FileContains `
    -Path $gitmodules `
    -Pattern 'path = third_party/IXWebSocket' `
    -Message "NearCast must track IXWebSocket as a top-level submodule."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS OFF CACHE BOOL "" FORCE\)' `
    -Message "NearCast must disable Axent concrete transport dependencies so top-level AXTP dependencies remain authoritative."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXENT_USE_EXTERNAL_AXTP_RUNTIME ON CACHE BOOL "" FORCE\)' `
    -Message "NearCast must make Axent reuse the top-level AXTP runtime."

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
    -Pattern 'branch = codex/axent-nearcast-style-foundation' `
    -Message "NearCast must track the Axent branch with parent-runtime support."

foreach ($requiredPath in @(
        "third_party/hidapi/CMakeLists.txt",
        "third_party/IXWebSocket/CMakeLists.txt",
        "third_party/axtp-cpp-runtime/CMakeLists.txt",
        "third_party/axent/CMakeLists.txt"
    )) {
    $fullPath = Join-Path $RepoRoot $requiredPath
    if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
        throw "Required AXTP dependency path is missing: $requiredPath"
    }
}

Write-Host "AXTP dependency boundary check passed."
