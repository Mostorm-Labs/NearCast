param([string]$SourceRoot = (Split-Path $PSScriptRoot -Parent))
$ErrorActionPreference = 'Stop'
$scripts = $PSScriptRoot
function Assert($Condition, $Message) { if (!$Condition) { throw $Message } }
function Expect-Failure([scriptblock]$Action, [string]$Message) {
    $failed = $false
    try { & $Action | Out-Null } catch { $failed = $true }
    Assert $failed $Message
    $global:LASTEXITCODE = 0
}
foreach ($name in @('Initialize-NearCastDevelopmentRelease.ps1','Set-DevelopmentBuildInputs.ps1','Package-NearCast-Windows.ps1')) {
    $tokens = $null; $parseErrors = $null
    [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $scripts $name), [ref]$tokens, [ref]$parseErrors) | Out-Null
    Assert (!$parseErrors.Count) "PowerShell syntax error: $name $parseErrors"
}
$tempRoot = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-development-release-' + [guid]::NewGuid().ToString('N'))
$saved = @{}
foreach ($name in @('GITHUB_RUN_ATTEMPT','GITHUB_RUN_NUMBER','GITHUB_WORKFLOW','GITHUB_REF','GITHUB_ENV','GITHUB_OUTPUT','RUNNER_TEMP','AXTP_SPEC_PATH','AXTP_SPEC_SOURCE_MODE','NEARCAST_AIRPLAY_DEPS_URL','NEARCAST_AIRPLAY_DEPS_SHA256','NEARCAST_TEST_PATCHED_AUDIO_SHA256','NEARCAST_RELEASE_VERSION')) {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
$previousLocation = Get-Location
$workflow = Get-Content (Join-Path (Split-Path $scripts -Parent) '.github/workflows/windows-release.yml') -Raw
Assert ($workflow.Contains('nearcast-airplay-payload-v2-')) 'Dependency cache namespace must exclude legacy whole-root payloads'
Assert (!$workflow.Contains('path: third_party/prebuilt/airplay')) 'Dependency cache must not overwrite tracked root documentation'
Assert ($workflow -match '(?m)^      self_hosted:\n(?:        .+\n)*        default: true$') 'Windows Release must default to the signing host'
Assert ($workflow.IndexOf('Verify protocol build inputs') -lt $workflow.IndexOf('Identify release channel')) 'Validate the protocol contract before reserving a build number'
Assert ($workflow.Contains('resume_signed_tag:') -and $workflow.Contains('Restore verified signed packages')) 'A signed batch must have a publishing-only entry point'
function FixtureGit {
    $result = & git.exe @args
    if ($LASTEXITCODE -ne 0) { throw "Fixture git failed: $($args -join ' ')" }
    return $result
}
try {
    New-Item -ItemType Directory -Path $tempRoot | Out-Null
    $bare = Join-Path $tempRoot 'remote.git'
    $source = Join-Path $tempRoot 'source'
    FixtureGit init --bare $bare | Out-Null
    FixtureGit init -b main $source | Out-Null
    Set-Location $source
    FixtureGit config user.email 'test@example.invalid' | Out-Null
    FixtureGit config user.name 'Release test' | Out-Null
    FixtureGit config core.autocrlf false | Out-Null
    FixtureGit remote add origin $bare | Out-Null
    Set-Content source.txt 'base'
    '{"logicalVersion":"1.0.12","build":998}' | Set-Content build-version.json -Encoding utf8NoBOM
    FixtureGit add source.txt build-version.json | Out-Null
    FixtureGit commit -m base | Out-Null
    FixtureGit push origin main | Out-Null
    FixtureGit switch -c codex/source | Out-Null
    Set-Content source.txt 'development'
    FixtureGit commit -am development | Out-Null
    $sourceCommit = FixtureGit rev-parse HEAD
    FixtureGit push origin codex/source | Out-Null
    $tooling = Join-Path $source '.release-tooling'
    FixtureGit clone --no-hardlinks $source $tooling | Out-Null
    FixtureGit -C $tooling config user.email 'test@example.invalid' | Out-Null
    FixtureGit -C $tooling config user.name 'Release test' | Out-Null
    New-Item -ItemType Directory (Join-Path $tooling 'scripts') | Out-Null
    Copy-Item (Join-Path $scripts 'Initialize-NearCastDevelopmentRelease.ps1') (Join-Path $tooling 'scripts')
    Copy-Item (Join-Path $scripts 'build-version.mjs') (Join-Path $tooling 'scripts')
    Copy-Item (Join-Path $scripts 'release-git-read.mjs') (Join-Path $tooling 'scripts')
    FixtureGit -C $tooling add scripts | Out-Null
    FixtureGit -C $tooling commit -m tooling | Out-Null
    $toolingCommit = FixtureGit -C $tooling rev-parse HEAD
    $env:GITHUB_RUN_ATTEMPT = '1'
    $env:GITHUB_RUN_NUMBER = '999'
    $env:GITHUB_WORKFLOW = 'Windows Release'
    $env:GITHUB_OUTPUT = Join-Path $tempRoot 'output'
    $env:GITHUB_ENV = Join-Path $tempRoot 'env'
    $env:RUNNER_TEMP = $tempRoot
    $initialize = Join-Path $tooling 'scripts/Initialize-NearCastDevelopmentRelease.ps1'
    $params = @{ Version = '1.0.12'; SourceBranch = 'codex/source'; SourceCommit = $sourceCommit; ToolingCommit = $toolingCommit }
    & $initialize @params -ValidateOnly
    Assert (!(FixtureGit ls-remote --heads origin refs/heads/build-counter)) 'Source validation consumed a build number'
    Assert (!(Test-Path -LiteralPath $env:GITHUB_OUTPUT)) 'Source validation produced release outputs'
    & $initialize @params
    $output = Get-Content $env:GITHUB_OUTPUT -Raw
    Assert ($output.Contains('tag=v1.0.12.999') -and $output.Contains('prerelease=true') -and $output.Contains('make-latest=false') -and $output.Contains('mosapi-channel=alpha')) 'Prerelease identity is incorrect'
    $env:NEARCAST_RELEASE_VERSION='1.0.12.999'
    $env:GITHUB_RUN_NUMBER='12345' # This value must have no effect on the file allocation.
    $env:GITHUB_RUN_ATTEMPT = '2'
    Expect-Failure { & $initialize @params } 'Rerun must fail'
    $env:GITHUB_RUN_ATTEMPT = '1'
    $badParams = $params.Clone(); $badParams.SourceBranch = 'main'
    Expect-Failure { & $initialize @badParams } 'Main branch must fail'
    $badParams = $params.Clone(); $badParams.SourceCommit = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'
    Expect-Failure { & $initialize @badParams } 'Incorrect source identity must fail'
    Set-Content source.txt 'dirty'
    Expect-Failure { & $initialize @params } 'Dirty source must fail'
    FixtureGit restore source.txt | Out-Null
    & $initialize @params -CreateTag
    Assert ((FixtureGit rev-parse 'v1.0.12.999^{commit}') -eq $sourceCommit) 'Tag did not target exact product source'
    Expect-Failure { & $initialize @params -CreateTag } 'Existing immutable tag must fail'

    FixtureGit push origin "${sourceCommit}:refs/heads/codex-develop" | Out-Null
    $integrationParams = $params.Clone()
    $integrationParams.SourceBranch = 'codex-develop'
    $env:GITHUB_REF = 'refs/heads/codex-develop'
    Expect-Failure { & $initialize @integrationParams } 'Integration source and tooling commits must match'

    FixtureGit fetch --no-tags $tooling $toolingCommit | Out-Null
    FixtureGit switch -c codex-develop $toolingCommit | Out-Null
    FixtureGit push origin codex-develop | Out-Null
    $integrationParams.SourceCommit = $toolingCommit
    $env:GITHUB_REF = 'refs/heads/main'
    Expect-Failure { & $initialize @integrationParams } 'An integration prerelease must be dispatched from codex-develop'

    $env:GITHUB_REF = 'refs/heads/codex-develop'
    $env:GITHUB_OUTPUT = Join-Path $tempRoot 'integration-output'
    & $initialize @integrationParams
    $integrationOutput = Get-Content $env:GITHUB_OUTPUT -Raw
    Assert ($integrationOutput.Contains('tag=v1.0.12.1000') -and $integrationOutput.Contains('prerelease=true') -and $integrationOutput.Contains('make-latest=false') -and $integrationOutput.Contains('mosapi-channel=alpha')) 'Integration build must reserve a new alpha prerelease'
    $env:NEARCAST_RELEASE_VERSION = '1.0.12.1000'
    & $initialize @integrationParams -CreateTag
    Assert ((FixtureGit rev-parse 'v1.0.12.1000^{commit}') -eq $toolingCommit) 'Integration tag must target the validated codex-develop commit'

    FixtureGit push origin 'HEAD:refs/heads/main' | Out-Null
    Expect-Failure { & $initialize @integrationParams } 'Integration source already merged into main must fail'

    # A minimal real snapshot exercises hash verification and generated identity.
    $runtime = Join-Path $source 'third_party/axent/third_party/axtp-cpp-runtime'
    $spec = Join-Path $source 'third_party/axent/third_party/axtp'
    New-Item -ItemType Directory -Force (Join-Path $runtime 'devtools/scripts'), (Join-Path $runtime 'generated'), $spec, (Join-Path $source 'resources/dependencies') | Out-Null
    Copy-Item (Join-Path $SourceRoot 'third_party/axent/third_party/axtp-cpp-runtime/devtools/scripts/axtp-spec-input.mjs') (Join-Path $runtime 'devtools/scripts')
    [IO.File]::WriteAllText((Join-Path $spec 'input.txt'), 'protocol', [Text.UTF8Encoding]::new($false))
    $digest = (Get-FileHash (Join-Path $spec 'input.txt') -Algorithm SHA256).Hash.ToLowerInvariant()
    $listing = "input.txt`t$digest`n"
    $hasher = [Security.Cryptography.SHA256]::Create()
    $snapshotDigest = ([BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($listing)))).Replace('-','').ToLowerInvariant()
    $hasher.Dispose()
    $binding = @{ sourceMode='local-development-snapshot'; published=$false; repository='https://github.com/Mostorm-Labs/axtp'; baselineCommit=('a' * 40); snapshotSha256=$snapshotDigest; version="0.18.0-dev.$($snapshotDigest.Substring(0,12))" }
    $binding | ConvertTo-Json | Set-Content (Join-Path $runtime 'AXTP_SPEC.local.json') -Encoding utf8
    $snapshot = $binding.Clone(); $snapshot.schemaVersion=1; $snapshot.files=@(@{path='input.txt'; sha256=$digest; size=8})
    $snapshot | ConvertTo-Json -Depth 6 | Set-Content (Join-Path $spec '.axtp-local-snapshot.json') -Encoding utf8
    $identity = @{ axtpSpec = @{ repository=$binding.repository; sourceMode=$binding.sourceMode; published=$false; commit=$binding.baselineCommit; snapshotSha256=$snapshotDigest; version=$binding.version; tag="local-dev/$($snapshotDigest.Substring(0,12))" } }
    $manifestPath = Join-Path $runtime 'generated/axtp_generated_manifest.json'
    $identity | ConvertTo-Json -Depth 6 | Set-Content $manifestPath -Encoding utf8
    @{ url='https://example.invalid/sdk.zip'; sha256=('b' * 64); patchedAudioSha256=('c' * 64) } | ConvertTo-Json | Set-Content (Join-Path $source 'resources/dependencies/windows-unified.lock.json') -Encoding utf8
    & (Join-Path $scripts 'Set-DevelopmentBuildInputs.ps1') -SourceRoot $source
    [IO.File]::WriteAllText((Join-Path $spec 'input.txt'), 'tampered')
    Expect-Failure { & (Join-Path $scripts 'Set-DevelopmentBuildInputs.ps1') -SourceRoot $source } 'Tampered snapshot must fail'
    [IO.File]::WriteAllText((Join-Path $spec 'input.txt'), 'protocol')
    $identity.axtpSpec.commit = 'b' * 40
    $identity | ConvertTo-Json -Depth 6 | Set-Content $manifestPath -Encoding utf8
    Expect-Failure { & (Join-Path $scripts 'Set-DevelopmentBuildInputs.ps1') -SourceRoot $source } 'Mismatched generated identity must fail'

    $identity.axtpSpec.sourceMode = 'release'
    $identity.axtpSpec.published = $true
    $identity | ConvertTo-Json -Depth 6 | Set-Content $manifestPath -Encoding utf8
    New-Item -ItemType Directory -Force (Join-Path $source 'scripts') | Out-Null
    '$env:AXTP_SPEC_SOURCE_MODE = "release"' | Set-Content (Join-Path $source 'scripts/Set-UnifiedBuildInputs.ps1')
    & (Join-Path $scripts 'Set-DevelopmentBuildInputs.ps1') -SourceRoot $source -ArtifactOnly
    Assert ($env:AXTP_SPEC_SOURCE_MODE -eq 'release') 'Artifact-only build should verify the published protocol binding'
    Expect-Failure { & (Join-Path $scripts 'Set-DevelopmentBuildInputs.ps1') -SourceRoot $source } 'The published fixture must not satisfy the development publication guard'

    $packager = Get-Content (Join-Path $scripts 'Package-NearCast-Windows.ps1') -Raw
    Assert ($packager.Contains("elseif (`$protocolManifest.axtpSpec.sourceMode -ne 'release' -or !`$protocolManifest.axtpSpec.published) { throw 'Package requires a released AXTP spec binding' }")) 'Default formal packaging guard missing'
    Write-Host 'Development release source, immutable tag, rerun, snapshot tamper and generated identity checks passed.'
} finally {
    Set-Location $previousLocation
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    $resolved = [IO.Path]::GetFullPath($tempRoot)
    $parent = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    if (!$resolved.StartsWith($parent, [StringComparison]::OrdinalIgnoreCase) -or (Split-Path $resolved -Leaf) -notlike 'nearcast-development-release-*') { throw 'Unsafe fixture cleanup path' }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
