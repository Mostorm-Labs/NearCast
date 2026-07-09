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

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXTP_CPP_RUNTIME_BUILD_TOOLS OFF CACHE BOOL "" FORCE\)' `
    -Message "NearCast must not build cpp-runtime tools in the product build."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast expects Axent to provide cpp-runtime AXTP API targets' `
    -Message "NearCast must verify AXTP API targets are available after adding Axent."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'NearCast expects Axent to provide concrete AXTP transport targets' `
    -Message "NearCast must verify Axent provides concrete transport targets."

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
    -Pattern 'branch = codex/axent-na20-cast-integration' `
    -Message "NearCast must track the Axent branch used for NA20 cast integration."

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
