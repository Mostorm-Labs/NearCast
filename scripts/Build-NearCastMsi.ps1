[CmdletBinding()]
param(
    [string]$PackageRoot,
    [string]$OutputRoot = "dist",
    [string]$Version = "",
    [string]$ProductName = "NearHub Cast",
    [string]$Manufacturer = "Auditoryworks, Inc.",
    [string]$UpgradeCode = "C3BE0F2B-5C45-41D3-B8F0-6A5F9E2D8F6A",
    [string]$IconPath = ""
)

$ErrorActionPreference = "Stop"

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function ConvertTo-MsiVersion {
    param([string]$Value)
    if ([string]::IsNullOrWhiteSpace($Value)) {
        return "0.1.0"
    }
    $clean = $Value.Trim().TrimStart("v", "V")
    $match = [regex]::Match($clean, '(\d+)\.(\d+)\.(\d+)')
    if ($match.Success) {
        return "{0}.{1}.{2}" -f $match.Groups[1].Value, $match.Groups[2].Value, $match.Groups[3].Value
    }
    $single = [regex]::Match($clean, '(\d+)')
    if ($single.Success) {
        return "{0}.0.0" -f $single.Groups[1].Value
    }
    return "0.1.0"
}

function ConvertTo-WixId {
    param(
        [string]$Prefix,
        [string]$Value
    )
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($Value)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $hash = [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace("-", "").Substring(0, 12)
    $safe = [regex]::Replace($Value, '[^A-Za-z0-9_\.]', '_')
    if ($safe.Length -gt 36) {
        $safe = $safe.Substring(0, 36)
    }
    if ($safe -notmatch '^[A-Za-z_]') {
        $safe = "_" + $safe
    }
    return "{0}_{1}_{2}" -f $Prefix, $safe, $hash
}

function Escape-Xml {
    param([string]$Value)
    return [System.Security.SecurityElement]::Escape($Value)
}

function Get-RelativePathCompat {
    param(
        [string]$BasePath,
        [string]$TargetPath
    )

    $baseFull = Resolve-FullPath $BasePath
    $targetFull = Resolve-FullPath $TargetPath
    if ($baseFull[-1] -ne [System.IO.Path]::DirectorySeparatorChar -and
        $baseFull[-1] -ne [System.IO.Path]::AltDirectorySeparatorChar) {
        $baseFull += [System.IO.Path]::DirectorySeparatorChar
    }

    $baseUri = [System.Uri]::new($baseFull)
    $targetUri = [System.Uri]::new($targetFull)
    $relativeUri = $baseUri.MakeRelativeUri($targetUri)
    $relative = [System.Uri]::UnescapeDataString($relativeUri.ToString())
    return $relative -replace '/', [System.IO.Path]::DirectorySeparatorChar
}

function Write-DirectoryXml {
    param(
        [string]$DirectoryPath,
        [string]$DirectoryId,
        [int]$Indent,
        [System.Collections.Generic.List[string]]$ComponentIds
    )

    $pad = " " * $Indent
    $xml = New-Object System.Collections.Generic.List[string]

    $files = @(Get-ChildItem -LiteralPath $DirectoryPath -File | Sort-Object Name)
    foreach ($file in $files) {
        $relative = Get-RelativePathCompat -BasePath $script:PackageRootFull -TargetPath $file.FullName
        $componentId = ConvertTo-WixId -Prefix "cmp" -Value $relative
        $fileId = ConvertTo-WixId -Prefix "fil" -Value $relative
        $ComponentIds.Add($componentId)
        $xml.Add(("{0}<Component Id=""{1}"" Guid=""*"">" -f $pad, $componentId))
        if ([string]::Equals($relative, 'nearcast.exe', [System.StringComparison]::OrdinalIgnoreCase)) {
            $xml.Add(("{0}  <File Id=""{1}"" Source=""{2}"" KeyPath=""yes"">" -f $pad, $fileId, (Escape-Xml $file.FullName)))
            $xml.Add(("{0}    <firewall:FirewallException Id=""NearCastAirPlayFirewallDomain"" Name=""NearHub Cast AirPlay Receiver (Domain)"" Description=""Allow inbound AirPlay TCP connections to NearHub Cast on domain networks."" Protocol=""tcp"" Profile=""domain"" Scope=""any"" />" -f $pad))
            $xml.Add(("{0}    <firewall:FirewallException Id=""NearCastAirPlayFirewallPrivate"" Name=""NearHub Cast AirPlay Receiver (Private)"" Description=""Allow inbound AirPlay TCP connections to NearHub Cast on private networks."" Protocol=""tcp"" Profile=""private"" Scope=""any"" />" -f $pad))
            $xml.Add(("{0}    <firewall:FirewallException Id=""NearCastWebRtcFirewallDomain"" Name=""NearHub Cast WebRTC Media (Domain)"" Description=""Allow NearHub Cast WebRTC ICE media on domain networks."" Protocol=""udp"" Profile=""domain"" Scope=""any"" />" -f $pad))
            $xml.Add(("{0}    <firewall:FirewallException Id=""NearCastWebRtcFirewallPrivate"" Name=""NearHub Cast WebRTC Media (Private)"" Description=""Allow NearHub Cast WebRTC ICE media on private networks."" Protocol=""udp"" Profile=""private"" Scope=""any"" />" -f $pad))
            $xml.Add(("{0}  </File>" -f $pad))
        } else {
            $xml.Add(("{0}  <File Id=""{1}"" Source=""{2}"" KeyPath=""yes"" />" -f $pad, $fileId, (Escape-Xml $file.FullName)))
        }
        $xml.Add(("{0}</Component>" -f $pad))
    }

    $dirs = @(Get-ChildItem -LiteralPath $DirectoryPath -Directory | Sort-Object Name)
    foreach ($dir in $dirs) {
        $relative = Get-RelativePathCompat -BasePath $script:PackageRootFull -TargetPath $dir.FullName
        $childId = ConvertTo-WixId -Prefix "dir" -Value $relative
        $xml.Add(("{0}<Directory Id=""{1}"" Name=""{2}"">" -f $pad, $childId, (Escape-Xml $dir.Name)))
        $childXml = Write-DirectoryXml -DirectoryPath $dir.FullName -DirectoryId $childId -Indent ($Indent + 2) -ComponentIds $ComponentIds
        foreach ($line in $childXml) {
            $xml.Add($line)
        }
        $xml.Add(("{0}</Directory>" -f $pad))
    }

    return $xml.ToArray()
}

if ([string]::IsNullOrWhiteSpace($PackageRoot)) {
    throw "Pass -PackageRoot pointing to an extracted NearHub Cast package directory."
}

$PackageRootFull = Resolve-FullPath $PackageRoot
if (-not (Test-Path -LiteralPath (Join-Path $PackageRootFull "nearcast.exe") -PathType Leaf)) {
    throw "nearcast.exe was not found in package root: $PackageRootFull"
}
$launchContract = Join-Path $PackageRootFull 'nearcast-launch-contract.json'
$receiverOwnsSettings = (Test-Path -LiteralPath $launchContract -PathType Leaf) -and
    ((Get-Content -LiteralPath $launchContract -Raw -Encoding UTF8 | ConvertFrom-Json).settingsOwner -eq 'receiver')

if ([string]::IsNullOrWhiteSpace($IconPath)) {
    $IconPath = Join-Path $PSScriptRoot "..\resources\nearcast-app.ico"
}
$IconPathFull = Resolve-FullPath $IconPath
if (-not (Test-Path -LiteralPath $IconPathFull -PathType Leaf)) {
    throw "NearHub Cast MSI icon was not found: $IconPathFull"
}

$OutputRoot = Resolve-FullPath $OutputRoot
New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null

$msiVersion = ConvertTo-MsiVersion -Value $Version
$safeVersion = $(if ($Version -match '^[vV]?(\d+\.\d+\.\d+\.\d+)$') { $Matches[1] } else { $msiVersion }) -replace '[^0-9\.]', '_'
$wxsPath = Join-Path $OutputRoot "NearCast.generated.wxs"
$msiPath = Join-Path $OutputRoot ("NearCast-{0}-windows-x64.msi" -f $safeVersion)

$componentIds = New-Object System.Collections.Generic.List[string]
$directoryXml = Write-DirectoryXml -DirectoryPath $PackageRootFull -DirectoryId "INSTALLFOLDER" -Indent 8 -ComponentIds $componentIds
$componentIds.Add("cmp_RemoveLegacyNearCastExe")
$componentIds.Add("cmp_StartMenuShortcut")
if ($receiverOwnsSettings) {
    $componentIds.Add("cmp_ReceiverSettingsDirectory")
}

$featureRefs = $componentIds | ForEach-Object { "      <ComponentRef Id=""$_"" />" }

$wxs = New-Object System.Collections.Generic.List[string]
$wxs.Add('<?xml version="1.0" encoding="UTF-8"?>')
$wxs.Add('<Wix xmlns="http://wixtoolset.org/schemas/v4/wxs" xmlns:util="http://wixtoolset.org/schemas/v4/wxs/util" xmlns:firewall="http://wixtoolset.org/schemas/v4/wxs/firewall">')
$wxs.Add(('  <Package Name="{0}" Manufacturer="{1}" Version="{2}" UpgradeCode="{3}" Scope="perMachine">' -f (Escape-Xml $ProductName), (Escape-Xml $Manufacturer), $msiVersion, $UpgradeCode))
$wxs.Add('    <MajorUpgrade AllowSameVersionUpgrades="yes" DowngradeErrorMessage="A newer version is already installed." Schedule="afterInstallExecute" />')
$wxs.Add('    <util:CloseApplication Id="CloseNearCastBeforeInstall" Target="nearcast.exe" Description="NearHub Cast" CloseMessage="yes" ElevatedCloseMessage="yes" TerminateProcess="1" Timeout="10" RebootPrompt="no" />')
$wxs.Add('    <InstallExecuteSequence>')
$wxs.Add('      <Custom Action="Wix4CloseApplications_X64" After="InstallInitialize" Condition="VersionNT &gt; 400" />')
$wxs.Add('    </InstallExecuteSequence>')
$wxs.Add('    <MediaTemplate EmbedCab="yes" />')
$wxs.Add(('    <Icon Id="NearCastProductIcon" SourceFile="{0}" />' -f (Escape-Xml $IconPathFull)))
$wxs.Add('    <Property Id="ARPPRODUCTICON" Value="NearCastProductIcon" />')
$wxs.Add('    <StandardDirectory Id="ProgramFiles64Folder">')
$wxs.Add('      <Directory Id="INSTALLFOLDER" Name="NearCast">')
foreach ($line in $directoryXml) {
    $wxs.Add($line)
}
$wxs.Add('        <Component Id="cmp_RemoveLegacyNearCastExe" Guid="*">')
$wxs.Add('          <RemoveFile Id="RemoveLegacyNearCastExe" Name="nearcast.exe" On="install" />')
$wxs.Add('          <RemoveFile Id="RemoveLegacyVersionMetadata" Name="VERSION.txt" On="install" />')
$wxs.Add('          <RemoveFile Id="RemoveLegacyBuildProvenance" Name="build-provenance.json" On="install" />')
$wxs.Add('          <RegistryValue Root="HKLM" Key="Software\NearCast" Name="LegacyExeCleanup" Type="integer" Value="1" KeyPath="yes" />')
$wxs.Add('        </Component>')
$wxs.Add('      </Directory>')
$wxs.Add('    </StandardDirectory>')
if ($receiverOwnsSettings) {
    $wxs.Add('    <StandardDirectory Id="CommonAppDataFolder">')
    $wxs.Add('      <Directory Id="NearCastMachineDataFolder" Name="NearCast">')
    $wxs.Add('        <Directory Id="NearCastReceiverSettingsFolder" Name="Settings">')
    # RX owns the files. This directory survives upgrades and uninstall.
    $wxs.Add('          <Component Id="cmp_ReceiverSettingsDirectory" Guid="07D137D9-6CFA-4B56-A5A0-A7A1AB2E5B8B" Permanent="yes" KeyPath="yes">')
    $wxs.Add('            <CreateFolder>')
    $wxs.Add('              <PermissionEx Id="NearCastReceiverSettingsAcl" Sddl="D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;;0x1201ff;;;BU)(A;OICIIO;0x1301bf;;;BU)" />')
    $wxs.Add('            </CreateFolder>')
    $wxs.Add('          </Component>')
    $wxs.Add('        </Directory>')
    $wxs.Add('      </Directory>')
    $wxs.Add('    </StandardDirectory>')
}
$wxs.Add('    <StandardDirectory Id="ProgramMenuFolder">')
$wxs.Add('      <Directory Id="ApplicationProgramsFolder" Name="NearHub Cast">')
$wxs.Add('        <Component Id="cmp_StartMenuShortcut" Guid="*">')
$wxs.Add('          <Shortcut Id="NearCastShortcut" Name="NearHub Cast" Target="[INSTALLFOLDER]nearcast.exe" WorkingDirectory="INSTALLFOLDER" Icon="NearCastProductIcon" IconIndex="0" />')
$wxs.Add('          <RemoveFolder Id="ApplicationProgramsFolder" On="uninstall" />')
$wxs.Add('          <RegistryValue Root="HKLM" Key="Software\NearCast" Name="Installed" Type="integer" Value="1" KeyPath="yes" />')
$wxs.Add('        </Component>')
$wxs.Add('      </Directory>')
$wxs.Add('    </StandardDirectory>')
$wxs.Add('    <Feature Id="Main" Title="NearHub Cast" Level="1">')
foreach ($line in $featureRefs) {
    $wxs.Add($line)
}
$wxs.Add('    </Feature>')
$wxs.Add('  </Package>')
$wxs.Add('</Wix>')
$wxs | Set-Content -LiteralPath $wxsPath -Encoding UTF8

$wix = Get-Command wix.exe -ErrorAction SilentlyContinue
if (-not $wix) {
    $dotnetTools = Join-Path $env:USERPROFILE ".dotnet\tools\wix.exe"
    if (Test-Path -LiteralPath $dotnetTools -PathType Leaf) {
        $wix = Get-Item -LiteralPath $dotnetTools
    }
}
if (-not $wix) {
    throw "wix.exe was not found. Install WiX Toolset with: dotnet tool install --global wix"
}

& $wix.Source build $wxsPath -arch x64 -ext WixToolset.Util.wixext -ext WixToolset.Firewall.wixext -out $msiPath
if ($LASTEXITCODE -ne 0) {
    throw "WiX build failed with exit code $LASTEXITCODE"
}

$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $msiPath).Hash
Set-Content -LiteralPath ($msiPath + ".sha256") -Value ("{0}  {1}" -f $hash, (Split-Path -Leaf $msiPath)) -Encoding ASCII
Write-Host "Created $msiPath"
Write-Host "SHA256 $hash"
