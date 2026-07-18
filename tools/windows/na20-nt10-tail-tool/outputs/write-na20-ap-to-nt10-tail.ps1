[CmdletBinding()]
param(
    [string]$AxtpctlPath = '',
    [string]$AxdptoolPath = '',
    [string]$AxdptoolZip = '',
    [AllowEmptyString()][string]$Nt10MacAddress = ' '
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($AxtpctlPath)) {
    $AxtpctlPath = Join-Path $PSScriptRoot 'tools\axtpctl.exe'
}
if ([string]::IsNullOrWhiteSpace($AxdptoolPath)) {
    $AxdptoolPath = Join-Path $PSScriptRoot 'tools\axdptool.exe'
}
if ([string]::IsNullOrWhiteSpace($AxdptoolZip)) {
    $AxdptoolZip = Join-Path $PSScriptRoot 'tools\axdptool.zip'
}

function Resolve-Axdptool {
    param(
        [Parameter(Mandatory = $true)][string]$ToolPath,
        [Parameter(Mandatory = $true)][string]$ZipPath
    )

    if (Test-Path -LiteralPath $ToolPath -PathType Leaf) {
        return (Resolve-Path -LiteralPath $ToolPath).Path
    }
    if (-not (Test-Path -LiteralPath $ZipPath -PathType Leaf)) {
        throw "axdptool.exe not found: $ToolPath; ZIP not found: $ZipPath"
    }

    $extractRoot = Join-Path ([System.IO.Path]::GetTempPath()) 'axdptool-nearcast'
    New-Item -ItemType Directory -Path $extractRoot -Force | Out-Null
    Expand-Archive -LiteralPath $ZipPath -DestinationPath $extractRoot -Force
    $extracted = Join-Path $extractRoot 'axdptool.exe'
    if (-not (Test-Path -LiteralPath $extracted -PathType Leaf)) {
        throw "axdptool.exe was not found inside ZIP: $ZipPath"
    }
    return (Resolve-Path -LiteralPath $extracted).Path
}

function Invoke-NativeCapture {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [Parameter(Mandatory = $true)][AllowEmptyString()][AllowEmptyCollection()][string[]]$ArgumentList
    )

    $stdout = & $FilePath @ArgumentList 2>$null | Out-String
    $exitCode = $LASTEXITCODE
    if ($exitCode -ne 0) {
        throw "Command failed (exit code $exitCode): $FilePath $($ArgumentList -join ' ')"
    }
    return $stdout.Trim()
}

function ConvertFrom-JsonPayload {
    param([Parameter(Mandatory = $true)][string]$Text)

    if ([string]::IsNullOrWhiteSpace($Text)) {
        throw 'Tool returned no output.'
    }
    try {
        return ($Text | ConvertFrom-Json)
    }
    catch {
        $start = $Text.IndexOf('{')
        $end = $Text.LastIndexOf('}')
        if ($start -lt 0 -or $end -le $start) {
            throw "Unable to parse tool JSON: $Text"
        }
        try {
            return ($Text.Substring($start, $end - $start + 1) | ConvertFrom-Json)
        }
        catch {
            throw "Unable to parse tool JSON: $Text"
        }
    }
}

if (-not (Test-Path -LiteralPath $AxtpctlPath -PathType Leaf)) {
    throw "axtpctl.exe not found: $AxtpctlPath"
}

$resolvedAxdptool = Resolve-Axdptool -ToolPath $AxdptoolPath -ZipPath $AxdptoolZip
$Nt10IpAddress = '192.168.11.10'
$PairType = 5
if ([string]::IsNullOrWhiteSpace($Nt10MacAddress)) {
    $Nt10MacAddress = ' '
}

Write-Host 'Reading NA20 AP configuration...' -ForegroundColor Cyan
$apOutput = Invoke-NativeCapture -FilePath $AxtpctlPath -ArgumentList @(
    '-c', 'network.getApConfig',
    '--vid', '0x0581',
    '--pid', '0x2582',
    '--output', 'json',
    '--no-log'
)
$ap = ConvertFrom-JsonPayload -Text $apOutput
$apResult = $ap.d.result
$ssid = [string]$apResult.ssid
$wifiPassword = [string]$apResult.credential.value
if ([string]::IsNullOrWhiteSpace($ssid)) {
    throw 'NA20 AP configuration has no ssid.'
}
if ([string]::IsNullOrWhiteSpace($wifiPassword)) {
    throw 'NA20 AP configuration has no credential.value (WiFi password).'
}

Write-Host ("SSID read: {0}" -f $ssid) -ForegroundColor Green
Write-Host 'Writing information to NT10 tail...' -ForegroundColor Cyan

$tailArgs = @(
    '-v', '0x0627',
    '-p', '0xA6A0',
    '-m', 'settailwifiinfo',
    '-a', $ssid, $wifiPassword, $Nt10MacAddress, $Nt10IpAddress, ([string]$PairType)
)
$tailOutput = Invoke-NativeCapture -FilePath $resolvedAxdptool -ArgumentList $tailArgs
Write-Host $tailOutput

$tail = $null
try {
    $tail = ConvertFrom-JsonPayload -Text $tailOutput
}
catch {
    Write-Warning $_.Exception.Message
}
if ($null -ne $tail -and $null -ne $tail.d.status -and $tail.d.status.code -ne 100) {
    throw "axdptool returned failure status: $($tail.d.status | ConvertTo-Json -Compress)"
}

Write-Host 'Done: NA20 WiFi information was written to NT10 tail.' -ForegroundColor Green
