[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^v\d+\.\d+\.\d+\.\d+$')][string]$Tag,
    [Parameter(Mandatory)][string]$ArtifactRoot,
    [Parameter(Mandatory)][ValidateSet('Prepare','Publish')][string]$Stage
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = (Get-Item -LiteralPath $ArtifactRoot).FullName.TrimEnd([IO.Path]::DirectorySeparatorChar)
$scratch = [IO.Path]::GetFullPath((Join-Path $root ('.nearcast-signing-' + [guid]::NewGuid().ToString('N'))))
if ([IO.Path]::GetDirectoryName($scratch) -ne $root) { throw 'Invalid tooling archive staging location.' }
$legacyName = "NearCast-$Tag-script-tools.zip"
$toolsName = "NearCast-Tools-$Tag-windows-x64.zip"
$expectedTools = @('NearHub Cast Debugger.exe','axtpctl.exe','axdptool.exe','axdp.dll','NA20-NT10-Tail-Tool.exe','Invoke-NearCastMdnsDiagnostics.ps1','README.txt')

function Expand-VerifiedArchive([string]$Name, [string]$Destination) {
    $zip = Join-Path $root $Name
    $checksum = (Get-Content -LiteralPath "$zip.sha256" -Raw).Trim()
    if ($checksum -ine "$((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)  $Name") {
        throw "Checksum mismatch for $Name."
    }
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $Destination)
}

function Assert-ToolPayload([string]$Directory) {
    $entries = @(Get-ChildItem -LiteralPath $Directory -Force)
    if (($entries | Where-Object { $_.PSIsContainer -or !$_.Length }) -or
        (Compare-Object $expectedTools @($entries.Name) -CaseSensitive)) {
        throw 'Unexpected NearCast Tools payload.'
    }
}

function Assert-ScriptPayload([string]$Directory) {
    $binary = Get-ChildItem -LiteralPath $Directory -File -Recurse -Force |
        Where-Object Extension -in '.exe','.dll','.msi' | Select-Object -First 1
    if ($binary) { throw "Unexpected binary in the Launcher script bundle: $($binary.Name)." }
}

function Compress-StagedArchive([string]$Directory, [string]$Name) {
    $draft = Join-Path $scratch $Name
    [IO.Compression.ZipFile]::CreateFromDirectory($Directory, $draft, [IO.Compression.CompressionLevel]::Optimal, $false)
    $hash = (Get-FileHash -LiteralPath $draft -Algorithm SHA256).Hash
    [IO.File]::WriteAllLines("$draft.sha256", [string[]]@("$hash  $Name"), [Text.Encoding]::ASCII)
}

$null = New-Item -ItemType Directory -Path $scratch
try {
    $scripts = Join-Path $scratch 'scripts'
    Expand-VerifiedArchive $legacyName $scripts
    $embedded = Join-Path $scripts '_nearcast-tools'
    $archives = @($legacyName)
    if ($Stage -eq 'Prepare') {
        if (Test-Path -LiteralPath $embedded) { throw 'The script archive already contains a signer payload.' }
        Assert-ScriptPayload $scripts
        Expand-VerifiedArchive $toolsName $embedded
        Assert-ToolPayload $embedded
    } else {
        Assert-ToolPayload $embedded
        $tools = Join-Path $scratch 'tools'
        Move-Item -LiteralPath $embedded -Destination $tools
        Assert-ScriptPayload $scripts
        Compress-StagedArchive $tools $toolsName
        $archives += $toolsName
    }

    # The reviewed signer accepts one tools transport archive and signs its
    # EXEs recursively. Publish packs the signed bytes into two public ZIPs.
    Compress-StagedArchive $scripts $legacyName
    foreach ($name in $archives) {
        foreach ($file in $name, "$name.sha256") {
            Move-Item -LiteralPath (Join-Path $scratch $file) -Destination (Join-Path $root $file) -Force
        }
    }
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
