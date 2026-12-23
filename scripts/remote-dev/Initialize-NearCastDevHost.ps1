# Run on the initiating computer. PowerShell 7 is required on macOS.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^[A-Za-z0-9][A-Za-z0-9._-]*$')][string]$SshHost,
    [Parameter(Mandatory)][string]$ExpectedComputerName,
    [Parameter(Mandatory)][string]$ExpectedAccount,
    [string]$SshConfig,
    [ValidatePattern('^[A-Za-z]:[\\/]')][string]$Root,
    [ValidatePattern('^[A-Za-z]:[\\/]')][string]$RegistrationDirectory
)

$ErrorActionPreference = 'Stop'
$pin = & (Join-Path $PSScriptRoot 'Read-NearCastFoundationPin.ps1')
$git = (Get-Command git -CommandType Application).Source
$ssh = (Get-Command ssh -CommandType Application).Source
$sftp = (Get-Command sftp -CommandType Application).Source
$null = Get-Command gh -CommandType Application
$pythonArguments = @()
$launcher = $null
if ([Environment]::OSVersion.Platform -eq [PlatformID]::Win32NT) {
    $launcher = Get-Command py -CommandType Application -ErrorAction SilentlyContinue
    if ($launcher) { $pythonArguments = @('-3') }
    $gitSsh = Join-Path (Split-Path -Parent (Split-Path -Parent $git)) 'usr/bin/ssh.exe'
    if (Test-Path -LiteralPath $gitSsh -PathType Leaf) { $ssh = $gitSsh }
}
if (!$launcher) {
    $launcher = Get-Command python3, python -All -CommandType Application -ErrorAction SilentlyContinue |
        Where-Object Source -NotMatch '[\\/]Microsoft[\\/]WindowsApps[\\/]' | Select-Object -First 1
    if (!$launcher) { throw 'The pinned upstream package builder requires Python 3.9 or later on the initiating computer.' }
}
$utf8 = [Text.UTF8Encoding]::new($false)
$OutputEncoding = $utf8
$options = @('-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=yes', '-o', 'ConnectTimeout=15',
    '-o', 'ServerAliveInterval=15', '-o', 'ServerAliveCountMax=3')
if ($SshConfig) { $options = @('-F', (Get-Item -LiteralPath $SshConfig).FullName) + $options }
$name = 'nearcast-axfoundation-' + [Guid]::NewGuid().ToString('N')
$localStage = Join-Path ([IO.Path]::GetTempPath()) $name
$settings = @{
    name = $name
    computer = $ExpectedComputerName
    account = $ExpectedAccount
    root = $Root
    registration = $RegistrationDirectory
    version = $pin.version
    sha256 = $pin.archiveSha256
    manifestSha256 = $pin.manifestSha256
}

function Invoke-NearCastSsh([string]$Body) {
    $json = ConvertTo-Json -InputObject $settings -Compress
    $data = [Convert]::ToBase64String($utf8.GetBytes($json))
    $prologue = @'
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$settings = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('DATA')) | ConvertFrom-Json
if ($env:COMPUTERNAME -ine $settings.computer -or [Security.Principal.WindowsIdentity]::GetCurrent().Name -ine $settings.account) {
    throw 'Remote Windows host or account does not match the expected identity.'
}
$stage = Join-Path ([IO.Path]::GetTempPath()) $settings.name
'@
    $command = $prologue.Replace("'DATA'", "'$data'") + "`n" + $Body
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($command))
    & $ssh -n -T @options $SshHost "powershell.exe -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand $encoded"
    if ($LASTEXITCODE -ne 0) { throw "Windows SSH command failed with exit code $LASTEXITCODE." }
}

$remoteStage = ''
$null = New-Item -ItemType Directory -Path $localStage
try {
    $preflight = Invoke-NearCastSsh @'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$temp = Get-Item -LiteralPath ([IO.Path]::GetTempPath()) -Force
if ($temp.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'The Windows transfer directory is a reparse point.' }
$drive = [IO.DriveInfo]::new($temp.PSDrive.Root)
$receivers = @(Get-Process -Name nearcast, AxiomRNPhysical -ErrorAction SilentlyContinue | Select-Object ProcessName, Id, SessionId, Path)
$null = New-Item -ItemType Directory -Path $stage
[pscustomobject]@{ stage = $stage; computer = $env:COMPUTERNAME; account = $settings.account; freeBytes = $drive.AvailableFreeSpace; running = $receivers } | ConvertTo-Json -Compress
'@ | ConvertFrom-Json
    $remoteStage = [string]$preflight.stage
    if (!$remoteStage.EndsWith("\$name", [StringComparison]::Ordinal) -or $remoteStage -match '["\r\n]') {
        throw 'Windows reported an unexpected transfer path.'
    }
    $preflight | Select-Object computer, account, freeBytes, running | ConvertTo-Json -Depth 4

    $sourceArchive = Join-Path $localStage 'source.zip'
    $source = Join-Path $localStage 'source'
    $output = Join-Path $localStage 'bundle'
    & $git -C $localStage init --bare --quiet
    if ($LASTEXITCODE -ne 0) { throw 'Could not initialize the local tools checkout.' }
    & $git -C $localStage -c 'credential.helper=' -c 'credential.helper=!gh auth git-credential' fetch --quiet --depth 1 --no-tags "https://github.com/$($pin.repository).git" $pin.commit
    if ($LASTEXITCODE -ne 0) { throw 'Could not fetch the reviewed axfoundation commit on the initiating computer.' }
    $receivedCommit = & $git -C $localStage rev-parse --verify FETCH_HEAD
    if ($LASTEXITCODE -ne 0 -or $receivedCommit -cne $pin.commit) { throw 'Fetched axfoundation commit differs from the NearCast pin.' }
    & $git -C $localStage archive --format=zip "--output=$sourceArchive" $pin.commit windows-remote-dev
    if ($LASTEXITCODE -ne 0) { throw 'Could not archive the pinned Windows tools.' }
    Expand-Archive -LiteralPath $sourceArchive -DestinationPath $source
    $builder = Join-Path $source 'windows-remote-dev/tools/build_release.py'
    & $launcher.Source @pythonArguments -I $builder build --output $output
    if ($LASTEXITCODE -ne 0) { throw 'The pinned axfoundation package could not be reproduced.' }
    $archive = Join-Path $output "axfoundation-windows-remote-dev-$($pin.version).zip"
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ine $pin.archiveSha256) {
        throw 'The reproduced axfoundation package differs from the pinned SHA-256.'
    }

    $localFile = $archive.Replace('\', '/')
    $remoteFile = '/' + $remoteStage.Replace('\', '/') + '/axfoundation.zip'
    if ($localFile -match '["\r\n]') { throw 'The initiating computer reported an unsupported temporary path.' }
    $batch = Join-Path $localStage 'sftp.batch'
    [IO.File]::WriteAllText($batch, "put `"$localFile`" `"$remoteFile`"`n", $utf8)
    & $sftp -q -b $batch @options $SshHost
    if ($LASTEXITCODE -ne 0) { throw 'SFTP could not transfer the verified axfoundation archive.' }

    Invoke-NearCastSsh @'
$archive = Join-Path $stage 'axfoundation.zip'
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ine $settings.sha256) { throw 'Transferred axfoundation archive checksum mismatch.' }
$source = Join-Path $stage 'source'
Expand-Archive -LiteralPath $archive -DestinationPath $source
if ((Get-FileHash -LiteralPath (Join-Path $source 'release.json') -Algorithm SHA256).Hash -ine $settings.manifestSha256) { throw 'Transferred axfoundation manifest checksum mismatch.' }
$bootstrap = Join-Path $source 'bootstrap.ps1'
$parameters = @{ ExpectedVersion = $settings.version; Json = $true }
if ($settings.root) { $parameters.Root = $settings.root }
if ($settings.registration) { $parameters.RegistrationDirectory = $settings.registration }
& $bootstrap @parameters
if ($LASTEXITCODE) { exit $LASTEXITCODE }
'@
} finally {
    try {
        if ($remoteStage) {
            Invoke-NearCastSsh @'
$item = Get-Item -LiteralPath $stage -Force -ErrorAction SilentlyContinue
if ($item -and $item.FullName -eq [IO.Path]::GetFullPath($stage) -and
    $item.Name -eq $settings.name -and !($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    Remove-Item -LiteralPath $item.FullName -Recurse -Force
}
'@
        }
    } finally {
        $item = Get-Item -LiteralPath $localStage -Force
        if ($item.FullName -eq [IO.Path]::GetFullPath($localStage) -and $item.Name -eq $name -and
            !($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            Remove-Item -LiteralPath $item.FullName -Recurse -Force
        }
    }
}
