[CmdletBinding()]
param(
    [string[]]$Path,
    [switch]$Check
)

$ErrorActionPreference = 'Stop'
$toolRoot = $env:NEARCAST_WINDOWS_SIGNING_TOOL_DIR
if (!$toolRoot -and $env:RUNNER_TEMP) {
    $toolRoot = [IO.Path]::GetFullPath((Join-Path $env:RUNNER_TEMP '..\..\signingtool'))
}
if (!$toolRoot -or !(Test-Path -LiteralPath $toolRoot -PathType Container)) {
    throw 'Signing tool directory is missing. Check WINDOWS_SIGNING_TOOL_DIR on the signing runner.'
}
$toolFiles = @('AutoSign.bat', 'cer.cer', 'signtool.exe')
foreach ($name in $toolFiles) {
    if (!(Test-Path -LiteralPath (Join-Path $toolRoot $name) -PathType Leaf)) {
        throw "Signing tool directory is missing $name."
    }
}
$certificate = [Security.Cryptography.X509Certificates.X509Certificate2]::new((Join-Path $toolRoot 'cer.cer'))
if ([DateTime]::Now -lt $certificate.NotBefore -or [DateTime]::Now -ge $certificate.NotAfter) {
    throw 'The Windows signing certificate is outside its validity period.'
}
if ($Check) {
    Write-Host "Signing tools are available. Certificate expires $($certificate.NotAfter.ToString('yyyy-MM-dd'))."
    return
}
if (!$Path) { throw 'Pass at least one executable or MSI to sign.' }
$files = @(Get-Item -LiteralPath $Path)
foreach ($file in $files) {
    if ($file.PSIsContainer -or $file.Extension -notin '.exe', '.msi') {
        throw "Expected an executable or MSI: $($file.Name)"
    }
}

$temp = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [IO.Path]::GetTempPath() }
$tempRoot = (Get-Item -LiteralPath $temp).FullName
$stage = [IO.Path]::GetFullPath((Join-Path $tempRoot ('nearcast-autosign-' + [guid]::NewGuid())))
if ([IO.Path]::GetDirectoryName($stage) -ne $tempRoot) { throw 'Invalid AutoSign staging location.' }
$acl = [Security.AccessControl.DirectorySecurity]::new()
$acl.SetAccessRuleProtection($true, $false)
$identity = [Security.Principal.WindowsIdentity]::GetCurrent().User
$acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new(
    $identity, 'FullControl', 'ContainerInherit, ObjectInherit', 'None', 'Allow'))
[IO.Directory]::CreateDirectory($stage, $acl) | Out-Null
try {
    foreach ($name in $toolFiles) {
        Copy-Item -LiteralPath (Join-Path $toolRoot $name) -Destination $stage
    }
    $queue = New-Item -ItemType Directory -Path (Join-Path $stage 'all_files')
    $stagedFiles = @(for ($index = 0; $index -lt $files.Count; $index++) {
        $stagedFile = Join-Path $queue.FullName ("file-$index" + $files[$index].Extension)
        Copy-Item -LiteralPath $files[$index].FullName -Destination $stagedFile
        $stagedFile
    })

    Push-Location -LiteralPath $stage
    try {
        # AutoSign pauses and uses host credentials. Keep stdin closed and its output out of the log.
        & $env:ComSpec /d /c 'call AutoSign.bat <NUL >NUL 2>&1'
        if ($LASTEXITCODE -ne 0) { throw 'AutoSign failed. Check the token, certificate and timestamp server on the runner.' }
    } finally {
        Pop-Location
    }

    for ($index = 0; $index -lt $files.Count; $index++) {
        $signature = Get-AuthenticodeSignature -LiteralPath $stagedFiles[$index]
        if ($signature.Status -ne 'Valid' -or
            $signature.SignerCertificate.Thumbprint -ne $certificate.Thumbprint -or
            !$signature.TimeStamperCertificate) {
            throw "Authenticode verification failed for '$($files[$index].Name)' ($($signature.Status))."
        }
    }
    for ($index = 0; $index -lt $files.Count; $index++) {
        Copy-Item -LiteralPath $stagedFiles[$index] -Destination $files[$index].FullName -Force
        Write-Host "Verified Authenticode signature and timestamp for $($files[$index].Name)."
    }
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
