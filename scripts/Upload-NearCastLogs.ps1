<#
.SYNOPSIS
Collects NearCast runtime logs and saved receiver preferences for Mosapi feedback.

.DESCRIPTION
The default sources are the NearCast installation directory and its logs
subdirectory, plus the application's non-writable-directory fallback at
%LOCALAPPDATA%\nearcast\logs. Sources are merged and de-duplicated by absolute
path so installation logs cannot suppress runtime logs. The archive also includes
a snapshot of the saved RX preferences when available. It is uploaded to
/v1/upload and the returned file id is attached to /v1/feedbacks.

.EXAMPLE
.\scripts\Upload-NearCastLogs.ps1 -DryRun -OutputZip .\nearcast-logs.zip

.EXAMPLE
.\scripts\Upload-NearCastLogs.ps1 -Email developer@auditoryworks.tech -Message 'HID stopped after hotplug.'
#>
[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path ${env:ProgramFiles} 'NearCast'),
    [string]$Email = 'developer@auditoryworks.tech',
    [string]$Message = 'NearCast diagnostic log upload.',
    [string]$ApiBaseUrl = 'https://mosapi.auditoryworks.co/v1',
    [string]$MosapiToken = $env:MOSAPI_TOKEN,
    [ValidateRange(1MB, 200MB)]
    [int64]$MaxBytes = 50MB,
    [string]$OutputZip = '',
    [switch]$KeepArchive,
    [switch]$DryRun,
    [switch]$NoProxy,
    [switch]$JsonOnly,
    [switch]$NoProgress
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

try {
    Add-Type -AssemblyName System.Net.Http -ErrorAction Stop
} catch {
    throw "The Windows PowerShell System.Net.Http assembly could not be loaded: $($_.Exception.Message)"
}

try {
    [Net.ServicePointManager]::SecurityProtocol =
        [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {
}

function Write-ProgressLine {
    param([string]$Text)
    if (-not $NoProgress -and -not $JsonOnly) {
        Write-Host ("[nearcast-log-upload] {0}" -f $Text)
    }
}

function Resolve-FullPath {
    param([Parameter(Mandatory = $true)][string]$PathValue)
    return [System.IO.Path]::GetFullPath([Environment]::ExpandEnvironmentVariables($PathValue))
}

function Get-LogDirectories {
    param([string]$ApplicationDirectory)

    $result = New-Object System.Collections.Generic.List[string]
    $candidates = @(
        $ApplicationDirectory,
        (Join-Path $ApplicationDirectory 'logs')
    )
    if (-not [string]::IsNullOrWhiteSpace(${env:LOCALAPPDATA})) {
        $candidates += (Join-Path ${env:LOCALAPPDATA} 'nearcast\logs')
    }
    foreach ($candidate in $candidates) {
        if ([string]::IsNullOrWhiteSpace($candidate)) {
            continue
        }
        $full = Resolve-FullPath $candidate
        if (-not $result.Contains($full)) {
            $result.Add($full)
        }
    }
    return $result.ToArray()
}

function Get-NearCastLogFiles {
    param([string]$ApplicationDirectory)

    # Bound archive work after a crash loop; keep old logs on disk.
    if (-not ('NearCastLogCandidateCollector' -as [type])) {
        # The managed helper does not need native library search paths.
        $inheritedLib = $env:LIB
        try {
            $env:LIB = $null
            Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
public static class NearCastLogCandidateCollector {
    sealed class Order : IComparer<FileInfo> {
        public int Compare(FileInfo a, FileInfo b) {
            int n = a.LastWriteTimeUtc.CompareTo(b.LastWriteTimeUtc);
            return n != 0 ? n : StringComparer.OrdinalIgnoreCase.Compare(a.FullName, b.FullName);
        }
    }
    public sealed class Result { public FileInfo[] Files; public int Omitted; }
    public static Result Collect(string[] directories, int limit) {
        var files = new SortedSet<FileInfo>(new Order());
        int count = 0;
        foreach (string directory in directories) {
            if (!Directory.Exists(directory)) continue;
            try {
                foreach (string path in Directory.EnumerateFiles(directory, "nearcast-*.log", SearchOption.TopDirectoryOnly)) {
                    var file = new FileInfo(path);
                    count++;
                    files.Add(file);
                    if (files.Count > limit) files.Remove(files.Min);
                }
            } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
        return new Result { Files = files.Reverse().ToArray(), Omitted = Math.Max(0, count - files.Count) };
    }
}
'@
        } finally {
            $env:LIB = $inheritedLib
        }
    }
    $selection = [NearCastLogCandidateCollector]::Collect([string[]]@(Get-LogDirectories -ApplicationDirectory $ApplicationDirectory), 1000)
    $script:NearCastLogCandidatesOmitted = $selection.Omitted
    return @($selection.Files)
}

function Copy-FilePrefix {
    param(
        [Parameter(Mandatory = $true)][string]$Source,
        [Parameter(Mandatory = $true)][string]$Destination,
        [Parameter(Mandatory = $true)][int64]$MaximumBytes
    )

    $inputStream = $null
    $outputStream = $null
    $copied = [int64]0
    try {
        $inputStream = [System.IO.File]::Open($Source, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
        $outputStream = [System.IO.File]::Create($Destination)
        $buffer = New-Object byte[] (1024 * 1024)
        while ($copied -lt $MaximumBytes) {
            $remaining = $MaximumBytes - $copied
            $requested = if ($remaining -gt $buffer.Length) { $buffer.Length } else { [int]$remaining }
            $read = $inputStream.Read($buffer, 0, $requested)
            if ($read -le 0) {
                break
            }
            $outputStream.Write($buffer, 0, $read)
            $copied += $read
        }
    } finally {
        if ($null -ne $outputStream) { $outputStream.Dispose() }
        if ($null -ne $inputStream) { $inputStream.Dispose() }
    }
    return $copied
}

function Get-ApplicationVersion {
    param([string]$ApplicationDirectory)

    $exe = Join-Path $ApplicationDirectory 'nearcast.exe'
    $receiptPath = Join-Path $ApplicationDirectory 'nearcast-launch-package.json'
    if ((Test-Path -LiteralPath $exe -PathType Leaf) -and (Test-Path -LiteralPath $receiptPath -PathType Leaf)) {
        try {
            $receipt = Get-Content -LiteralPath $receiptPath -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($receipt.schemaVersion -eq 1 -and $receipt.packageVersion -and $receipt.executableSha256 -and
                (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ieq $receipt.executableSha256) {
                return [string]$receipt.packageVersion
            }
        } catch { }
    }
    $versionFile = Join-Path $ApplicationDirectory 'VERSION.txt'
    if (Test-Path -LiteralPath $versionFile -PathType Leaf) {
        $contents = (Get-Content -LiteralPath $versionFile -Raw).Trim()
        foreach ($line in @($contents -split '\r?\n')) {
            if ($line -match '^\s*version\s*=\s*(?<version>\S.*?)\s*$') {
                return $Matches.version
            }
        }
        if (-not [string]::IsNullOrWhiteSpace($contents) -and $contents -notmatch '[\r\n]') {
            return $contents
        }
    }
    if (Test-Path -LiteralPath $exe -PathType Leaf) {
        $value = (Get-Item -LiteralPath $exe).VersionInfo.FileVersion
        if (-not [string]::IsNullOrWhiteSpace($value)) {
            return $value
        }
    }
    return 'unknown'
}

function Test-ReceiverSettingsOverrides {
    param([pscustomobject]$Overrides, [int]$SchemaVersion)

    # Keep the attachment limited to the RX store's known, non-secret fields.
    $choices = @{
        layoutMode = @('grid', 'presentation')
        contentAdaptation = @('fixed', 'auto-fit')
        audioControlMode = @('manual', 'automatic')
        audioMixMode = @('exclusive', 'mix')
        profileHint = @('legacy', 'unified')
        presentationMode = @('manual', 'automatic')
        presentationSidebar = @('left', 'right')
        canvasMode = @('adaptive', 'fixed')
        topBarTrigger = @('always', 'none', 'top-click', 'canvas-click')
        startupWindowMode = @('fullscreen', 'windowed')
    }
    $booleans = @('presentationAutoEnter', 'presentationAudioFollow',
        'presentationFocusOnDoubleClick', 'presentationGridOnDoubleClick',
        'topBarShowLayout', 'topBarShowDebug', 'topBarShowMinimize', 'topBarShowMaximize', 'topBarShowCastCode', 'topBarShowBackground')
    if ($SchemaVersion -ge 3) { $booleans += 'airplayRandomPassword' }
    if ($SchemaVersion -ge 4) { $booleans += 'controlListenOnLan' }
    # An omitted base inherits the runtime default within the saved cap.
    $dimensions = @{ baseWidth = 1; baseHeight = 1; maxWidth = 16384; maxHeight = 16384 }
    foreach ($field in $Overrides.PSObject.Properties) {
        $name = $field.Name
        $value = $field.Value
        if ($choices.Keys -ccontains $name) {
            $valid = $value -is [string] -and $choices[$name] -ccontains $value
        } elseif ($booleans -ccontains $name) {
            $valid = $value -is [bool]
        } elseif ($name -ceq 'capacity') {
            $valid = ($value -is [int] -or $value -is [long]) -and $value -in @(1, 2, 4, 9, 16)
        } elseif ($name -ceq 'controlPort' -and $SchemaVersion -ge 4) {
            $valid = ($value -is [int] -or $value -is [long]) -and $value -ge 1 -and $value -le 65535
        } elseif ($dimensions.Keys -ccontains $name) {
            $valid = ($value -is [int] -or $value -is [long]) -and $value -ge 1 -and $value -le 16384
            $dimensions[$name] = $value
        } elseif ($name -ceq 'enabledProtocols') {
            $valid = $value -is [array] -and
                @($value | Where-Object { $_ -isnot [string] -or $_ -cnotin @('hid', 'airplay', 'webcast') }).Count -eq 0 -and
                @($value | Sort-Object -Unique).Count -eq $value.Count
        } elseif ($name -ceq 'airplayName' -and $SchemaVersion -ge 3) {
            $valid = $value -is [string] -and $value -notmatch '[\x00-\x1f\x7f]' -and
                [Text.Encoding]::UTF8.GetByteCount($value) -le 63
        } else {
            $valid = $false
        }
        if (-not $valid) { return $false }
    }
    return $dimensions.baseWidth -le $dimensions.maxWidth -and $dimensions.baseHeight -le $dimensions.maxHeight
}

function Read-ReceiverSettingsSnapshot {
    param([string]$Path)

    try {
        $attributes = [IO.File]::GetAttributes($Path)
        if ($attributes -band ([IO.FileAttributes]::Directory -bor [IO.FileAttributes]::ReparsePoint)) {
            return @{ state = 'invalid' }
        }
        # Respect the RX writer's atomic replacement. A read sees one file generation.
        $share = [IO.FileShare]::Read -bor [IO.FileShare]::Delete
        $stream = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, $share)
        try {
            $size = $stream.Length
            if ($size -le 0 -or $size -gt 64KB) { return @{ state = 'invalid' } }
            $reader = [IO.BinaryReader]::new($stream)
            try { $bytes = $reader.ReadBytes([int]$size) } finally { $reader.Dispose() }
            if ($bytes.Length -ne $size) { return @{ state = 'unavailable' } }
        } finally { $stream.Dispose() }
    } catch [IO.FileNotFoundException], [IO.DirectoryNotFoundException] {
        return @{ state = 'missing' }
    } catch {
        return @{ state = 'unavailable' }
    }

    try {
        $utf8 = [Text.UTF8Encoding]::new($false, $true)
        $json = $utf8.GetString($bytes).TrimStart([char]0xFEFF)
        $parseOptions = @{}
        if ((Get-Command ConvertFrom-Json).Parameters.ContainsKey('DateKind')) { $parseOptions.DateKind = 'String' }
        $document = ConvertFrom-Json -InputObject $json @parseOptions
    } catch {
        return @{ state = 'invalid' }
    }
    $invalid = @{ state = 'invalid' }
    if ($document -isnot [pscustomobject]) { return $invalid }
    $names = @($document.PSObject.Properties | ForEach-Object { $_.Name })
    if ($names -cnotcontains 'settingsSchemaVersion') { return $invalid }
    $schema = $document.settingsSchemaVersion
    if ($schema -isnot [int] -and $schema -isnot [long]) { return $invalid }
    if ($schema -gt 4) { return @{ state = 'unsupportedSchema' } }
    if ($schema -lt 1 -or $names.Count -ne 3 -or
        $names -cnotcontains 'storeRevision' -or $names -cnotcontains 'overrides') { return $invalid }
    $revision = [uint64]0
    if ($document.storeRevision -isnot [string] -or $document.storeRevision -cnotmatch '\A(?:0|[1-9][0-9]*)\z' -or
        -not [uint64]::TryParse($document.storeRevision, [ref]$revision) -or
        $document.overrides -isnot [pscustomobject] -or
        -not (Test-ReceiverSettingsOverrides -Overrides $document.overrides -SchemaVersion $schema)) { return $invalid }

    # Serialize the validated object rather than copying unexpected raw bytes.
    $content = ConvertTo-Json -InputObject $document -Depth 5
    return @{ state = 'captured'; bytes = $utf8.GetBytes($content + [Environment]::NewLine) }
}

function Add-ReceiverSettingsToArchive {
    param([string]$Staging)

    $info = [ordered]@{ primaryState = 'unavailable'; backupState = 'notChecked'; source = $null; archiveEntry = $null; bytes = 0 }
    $path = $env:NEARCAST_RX_SETTINGS_FILE
    if ([string]::IsNullOrEmpty($path)) {
        $programData = [Environment]::GetFolderPath([Environment+SpecialFolder]::CommonApplicationData)
        if ([string]::IsNullOrEmpty($programData)) { return $info }
        $path = Join-Path $programData 'NearCast\Settings\receiver-settings.json'
    }
    # Same absolute-path override used by the receiver's isolated runs.
    if ($path -notmatch '^(?:[A-Z]:[\\/]|\\\\[^\\/]+[\\/][^\\/]+[\\/])') { return $info }

    $snapshot = Read-ReceiverSettingsSnapshot -Path $path
    $info.primaryState = $snapshot.state
    $source = 'primary'
    if ($snapshot.state -notin @('captured', 'unsupportedSchema')) {
        $snapshot = Read-ReceiverSettingsSnapshot -Path ($path + '.bak')
        $info.backupState = $snapshot.state
        $source = 'backup'
    }
    if ($snapshot.state -eq 'captured') {
        $info.source = $source
        $info.archiveEntry = 'receiver-settings.json'
        $info.bytes = $snapshot.bytes.Length
        [IO.File]::WriteAllBytes((Join-Path $Staging $info.archiveEntry), $snapshot.bytes)
    }
    return $info
}

function New-DiagnosticArchive {
    param(
        [string]$ApplicationDirectory,
        [string]$ArchivePath,
        [int64]$ByteLimit
    )

    $root = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-log-upload-' + [Guid]::NewGuid().ToString('N'))
    $staging = Join-Path $root 'logs'
    New-Item -ItemType Directory -Force -Path $staging | Out-Null
    try {
        $receiverSettings = Add-ReceiverSettingsToArchive -Staging $staging
        $files = @(Get-NearCastLogFiles -ApplicationDirectory $ApplicationDirectory)
        if ($files.Count -eq 0 -and $receiverSettings.bytes -eq 0) {
            throw "No nearcast-*.log files or saved receiver settings were found for '$ApplicationDirectory'."
        }

        $remaining = $ByteLimit - $receiverSettings.bytes
        $manifestFiles = @()
        $index = 0
        foreach ($file in $files) {
            if ($remaining -le 0) {
                $manifestFiles += [pscustomobject]@{ name = $file.Name; source = $file.FullName; bytes = 0; truncated = $true; omitted = $true }
                continue
            }
            $index++
            $prefix = if ($file.FullName.StartsWith($ApplicationDirectory, [StringComparison]::OrdinalIgnoreCase)) { 'install' } else { 'fallback' }
            $safeName = ('{0:D3}-{1}-{2}' -f $index, $prefix, $file.Name)
            $destination = Join-Path $staging $safeName
            $copied = Copy-FilePrefix -Source $file.FullName -Destination $destination -MaximumBytes $remaining
            $truncated = $copied -lt $file.Length
            $remaining -= $copied
            $manifestFiles += [pscustomobject]@{
                name = $safeName
                source = $file.FullName
                bytes = $copied
                originalBytes = $file.Length
                lastWriteUtc = $file.LastWriteTimeUtc.ToString('o')
                truncated = $truncated
                omitted = $false
            }
        }

        $manifest = [ordered]@{
            format = 'nearcast-diagnostic-logs-v1'
            createdUtc = [DateTime]::UtcNow.ToString('o')
            installDir = $ApplicationDirectory
            applicationVersion = Get-ApplicationVersion -ApplicationDirectory $ApplicationDirectory
            maxBytes = $ByteLimit
            olderFilesOmittedByCount = $script:NearCastLogCandidatesOmitted
            receiverSettings = $receiverSettings
            files = @($manifestFiles)
        }
        $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $staging 'manifest.json') -Encoding UTF8

        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $archiveDirectory = Split-Path -Parent $ArchivePath
        New-Item -ItemType Directory -Force -Path $archiveDirectory | Out-Null
        if (Test-Path -LiteralPath $ArchivePath -PathType Leaf) {
            Remove-Item -LiteralPath $ArchivePath -Force
        }
        Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $ArchivePath -CompressionLevel Optimal
        return [pscustomobject]@{
            archivePath = $ArchivePath
            fileCount = @($manifestFiles | Where-Object { -not $_.omitted }).Count
            totalBytes = $ByteLimit - $remaining
            truncatedCount = @($manifestFiles | Where-Object { $_.truncated }).Count
            receiverSettings = $receiverSettings
        }
    } finally {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Test-ProxyConfigured {
    if ($NoProxy) { return $false }
    return (-not [string]::IsNullOrWhiteSpace($env:HTTPS_PROXY)) -or
        (-not [string]::IsNullOrWhiteSpace($env:HTTP_PROXY)) -or
        ($null -ne [System.Net.WebRequest]::DefaultWebProxy)
}

function New-HttpClient {
    param([switch]$Direct)
    [System.Net.ServicePointManager]::Expect100Continue = $false
    $handler = New-Object System.Net.Http.HttpClientHandler
    $proxyValue = if (-not [string]::IsNullOrWhiteSpace($env:HTTPS_PROXY)) { $env:HTTPS_PROXY } else { $env:HTTP_PROXY }
    if (-not $Direct -and -not $NoProxy -and -not [string]::IsNullOrWhiteSpace($proxyValue)) {
        $proxyUri = New-Object System.Uri($proxyValue)
        $handler.Proxy = New-Object System.Net.WebProxy($proxyUri)
        $handler.UseProxy = $true
    } elseif (-not $Direct -and -not $NoProxy) {
        $handler.Proxy = [System.Net.WebRequest]::DefaultWebProxy
        $handler.UseProxy = $null -ne $handler.Proxy
    } else {
        $handler.Proxy = $null
        $handler.UseProxy = $false
    }
    $client = New-Object System.Net.Http.HttpClient($handler)
    $client.Timeout = [TimeSpan]::FromSeconds(90)
    $client.DefaultRequestHeaders.ExpectContinue = $false
    if (-not [string]::IsNullOrWhiteSpace($MosapiToken)) {
        $client.DefaultRequestHeaders.Authorization = New-Object System.Net.Http.Headers.AuthenticationHeaderValue('Bearer', $MosapiToken)
    }
    return $client
}

function Format-ExceptionDetails {
    param([System.Exception]$Exception)
    $parts = New-Object System.Collections.Generic.List[string]
    $current = $Exception
    while ($null -ne $current) {
        if (-not [string]::IsNullOrWhiteSpace($current.Message)) {
            $parts.Add(($current.GetType().FullName + ': ' + $current.Message))
        }
        $current = $current.InnerException
    }
    return ($parts -join ' -> ')
}

function Test-TransportException {
    param([System.Exception]$Exception)
    $current = $Exception
    while ($null -ne $current) {
        if ($current -is [System.Net.Http.HttpRequestException] -or
            $current -is [System.Threading.Tasks.TaskCanceledException] -or
            $current -is [System.Net.WebException]) {
            return $true
        }
        $current = $current.InnerException
    }
    return $false
}

function Read-HttpResponse {
    param(
        [System.Net.Http.HttpResponseMessage]$Response,
        [string]$Operation
    )
    $body = $Response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
    if (-not $Response.IsSuccessStatusCode) {
        throw ("Mosapi {0} returned HTTP {1}: {2}" -f $Operation, [int]$Response.StatusCode, $body)
    }
    if ([string]::IsNullOrWhiteSpace($body)) {
        return $null
    }
    try { return ($body | ConvertFrom-Json) } catch { return $body }
}

function Find-FirstObjectId {
    param($Value)
    if ($null -eq $Value) { return $null }
    if ($Value -is [System.Collections.IDictionary]) {
        if ($Value.Contains('id') -and -not [string]::IsNullOrWhiteSpace([string]$Value['id'])) {
            return $Value['id']
        }
        foreach ($item in $Value.Values) {
            $found = Find-FirstObjectId -Value $item
            if ($null -ne $found) { return $found }
        }
        return $null
    }
    if ($Value -is [psobject] -and -not ($Value -is [string]) -and
        -not ($Value -is [System.Collections.IEnumerable])) {
        $idProperty = $Value.PSObject.Properties['id']
        if ($null -ne $idProperty -and -not [string]::IsNullOrWhiteSpace([string]$idProperty.Value)) {
            return $idProperty.Value
        }
        foreach ($property in $Value.PSObject.Properties) {
            $found = Find-FirstObjectId -Value $property.Value
            if ($null -ne $found) { return $found }
        }
        return $null
    }
    if ($Value -is [System.Collections.IEnumerable] -and -not ($Value -is [string])) {
        foreach ($item in $Value) {
            $found = Find-FirstObjectId -Value $item
            if ($null -ne $found) { return $found }
        }
    }
    return $null
}

function Invoke-MosapiUploadAttempt {
    param([string]$ArchivePath, [switch]$Direct)
    $client = New-HttpClient -Direct:$Direct
    $fileStream = $null
    $multipart = $null
    try {
        $fileName = [IO.Path]::GetFileName($ArchivePath)
        $fileStream = [IO.File]::OpenRead($ArchivePath)
        $multipart = New-Object System.Net.Http.MultipartFormDataContent
        $fileContent = New-Object System.Net.Http.StreamContent($fileStream)
        $fileContent.Headers.ContentType = New-Object System.Net.Http.Headers.MediaTypeHeaderValue('application/octet-stream')
        # Electron's FormData.append('files', Blob) sends filename="blob".
        $multipart.Add($fileContent, 'files', 'blob')
        $metadata = @{ name = $fileName; folder = 'diagnostic' } | ConvertTo-Json -Compress
        # FormData.append('fileInfo', JSON.stringify(...)) is a plain text part.
        $metadataContent = New-Object System.Net.Http.StringContent($metadata, [Text.Encoding]::UTF8)
        $metadataContent.Headers.ContentType = $null
        $multipart.Add($metadataContent, 'fileInfo')
        $response = $client.PostAsync(($ApiBaseUrl.TrimEnd('/') + '/upload'), $multipart).GetAwaiter().GetResult()
        $parsed = Read-HttpResponse -Response $response -Operation 'upload'
        $id = Find-FirstObjectId -Value $parsed
        if ($null -eq $id) {
            throw ('Mosapi upload response did not contain a file id: ' + ($parsed | ConvertTo-Json -Depth 8 -Compress))
        }
        return [pscustomobject]@{ id = $id; response = $parsed }
    } finally {
        if ($null -ne $multipart) { $multipart.Dispose() }
        if ($null -ne $fileStream) { $fileStream.Dispose() }
        if ($null -ne $client) { $client.Dispose() }
    }
}

function Invoke-MosapiUpload {
    param([string]$ArchivePath)
    try {
        return Invoke-MosapiUploadAttempt -ArchivePath $ArchivePath
    } catch {
        if (-not (Test-ProxyConfigured) -or -not (Test-TransportException -Exception $_.Exception)) { throw }
        Write-ProgressLine 'Proxy upload failed; retrying once without a proxy.'
        return Invoke-MosapiUploadAttempt -ArchivePath $ArchivePath -Direct
    }
}

function Invoke-MosapiFeedbackAttempt {
    param(
        [object]$AttachmentId,
        [string]$ApplicationDirectory,
        [string]$ApplicationVersion,
        [string]$FeedbackMessage,
        [switch]$Direct
    )
    $titleText = ($FeedbackMessage -replace '\s+', ' ').Trim()
    if ($titleText.Length -gt 50) { $titleText = $titleText.Substring(0, 50) }
    if ([string]::IsNullOrWhiteSpace($titleText)) { $titleText = 'NearCast diagnostic logs' }
    $processor = if ([string]::IsNullOrWhiteSpace($env:PROCESSOR_IDENTIFIER)) { 'Unknown' } else { $env:PROCESSOR_IDENTIFIER }
    $memory = 'Unknown'
    try {
        $computerSystem = Get-CimInstance -ClassName Win32_ComputerSystem -ErrorAction Stop
        if ($null -ne $computerSystem.TotalPhysicalMemory -and [uint64]$computerSystem.TotalPhysicalMemory -gt 0) {
            $memory = ('{0:F2} GB' -f ([uint64]$computerSystem.TotalPhysicalMemory / 1GB))
        }
    } catch {
    }
    $payload = [ordered]@{
        data = [ordered]@{
            appVersion = ('NearCast ' + $ApplicationVersion)
            client = [ordered]@{ name = 'Unknown'; email = $Email; phone = 'Unknown'; location = 'Unknown' }
            equipment = [ordered]@{
                category = 'PC'
                manufacture = 'string'
                model = [ordered]@{ name = $env:COMPUTERNAME }
                hardware = [ordered]@{ processor = $processor; memory = $memory; storage = $memory }
                software = [ordered]@{
                    systemVersion = ('win32 ' + [Environment]::OSVersion.VersionString)
                    systemType = 'win32'
                    language = 'English'
                    region = 'San Fransisco'
                }
                graphics = @([ordered]@{ type = 'GPU'; model = $processor; vendor = '' })
                displays = @([ordered]@{
                    name = 'Built-in Liquid Retina Display'
                    resolution = '2560 x 1664 Retina'
                    isMain = $true
                    connectionType = 'Internal'
                })
            }
            content = [ordered]@{
                title = ('NearCast diagnostic logs: ' + $titleText)
                message = $FeedbackMessage
                attachments = @([ordered]@{ id = $AttachmentId })
            }
            application = [ordered]@{ connect = @([ordered]@{ id = 2 }) }
            timestamp = [string][DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
        }
    }
    $json = $payload | ConvertTo-Json -Depth 12 -Compress
    Write-Verbose ("Mosapi feedback payload: {0}" -f $json)
    $client = New-HttpClient -Direct:$Direct
    try {
        $content = New-Object System.Net.Http.StringContent($json, [Text.Encoding]::UTF8, 'application/json')
        $response = $client.PostAsync(($ApiBaseUrl.TrimEnd('/') + '/feedbacks'), $content).GetAwaiter().GetResult()
        return Read-HttpResponse -Response $response -Operation 'feedback'
    } finally {
        if ($null -ne $client) { $client.Dispose() }
    }
}

function Invoke-MosapiFeedback {
    param(
        [object]$AttachmentId,
        [string]$ApplicationDirectory,
        [string]$ApplicationVersion,
        [string]$FeedbackMessage
    )
    try {
        return Invoke-MosapiFeedbackAttempt -AttachmentId $AttachmentId -ApplicationDirectory $ApplicationDirectory -ApplicationVersion $ApplicationVersion -FeedbackMessage $FeedbackMessage
    } catch {
        if (-not (Test-ProxyConfigured) -or -not (Test-TransportException -Exception $_.Exception)) { throw }
        Write-ProgressLine 'Proxy feedback request failed; retrying once without a proxy.'
        return Invoke-MosapiFeedbackAttempt -AttachmentId $AttachmentId -ApplicationDirectory $ApplicationDirectory -ApplicationVersion $ApplicationVersion -FeedbackMessage $FeedbackMessage -Direct
    }
}

$archiveWasPreserved = $false
$archivePath = ''
$uploadedAttachmentId = $null
try {
    if ([string]::IsNullOrWhiteSpace($Email) -or $Email -notmatch '^[^@\s]+@[^@\s]+\.[^@\s]+$') {
        throw "Email is invalid: $Email"
    }
    $applicationDirectory = Resolve-FullPath $InstallDir
    if (-not (Test-Path -LiteralPath $applicationDirectory -PathType Container)) {
        throw "NearCast install directory was not found: $applicationDirectory"
    }
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    if ([string]::IsNullOrWhiteSpace($OutputZip)) {
        $archivePath = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-diagnostic-' + $stamp + '.zip')
    } else {
        $archivePath = Resolve-FullPath $OutputZip
    }
    Write-ProgressLine ("Collecting logs and saved receiver settings for {0}." -f $applicationDirectory)
    $archiveInfo = New-DiagnosticArchive -ApplicationDirectory $applicationDirectory -ArchivePath $archivePath -ByteLimit $MaxBytes
    $archiveWasPreserved = $KeepArchive.IsPresent -or $DryRun.IsPresent -or
        -not [string]::IsNullOrWhiteSpace($OutputZip)
    $version = Get-ApplicationVersion -ApplicationDirectory $applicationDirectory
    $result = [ordered]@{
        success = $true
        dryRun = $DryRun.IsPresent
        installDir = $applicationDirectory
        applicationVersion = $version
        archivePath = if ($archiveWasPreserved) { $archivePath } else { '' }
        fileCount = $archiveInfo.fileCount
        totalBytes = $archiveInfo.totalBytes
        truncatedCount = $archiveInfo.truncatedCount
        receiverSettings = $archiveInfo.receiverSettings
        email = $Email
    }

    if ($DryRun) {
        Write-ProgressLine ("Dry-run archive created: {0}" -f $archivePath)
    } else {
        Write-ProgressLine 'Uploading diagnostic archive to Mosapi.'
        $upload = Invoke-MosapiUpload -ArchivePath $archivePath
        $uploadedAttachmentId = $upload.id
        Write-ProgressLine 'Submitting feedback with the uploaded archive.'
        $feedback = Invoke-MosapiFeedback -AttachmentId $upload.id -ApplicationDirectory $applicationDirectory -ApplicationVersion $version -FeedbackMessage $Message
        $result.uploadId = [string]$upload.id
        $feedbackId = Find-FirstObjectId -Value $feedback
        if ($null -ne $feedbackId) { $result.feedbackId = [string]$feedbackId }
        $result.feedbackResponse = $feedback
        Write-ProgressLine 'Diagnostic feedback submitted.'
    }

    if ($JsonOnly) { $result | ConvertTo-Json -Depth 12 } else { $result | ConvertTo-Json -Depth 12 }
    exit 0
} catch {
    $errorDetails = Format-ExceptionDetails -Exception $_.Exception
    $failure = [ordered]@{ success = $false; error = $errorDetails; archivePath = if ($archiveWasPreserved) { $archivePath } else { '' } }
    if ($null -ne $uploadedAttachmentId) { $failure.uploadId = [string]$uploadedAttachmentId }
    if ($JsonOnly) { $failure | ConvertTo-Json -Depth 8 } else { Write-Error $errorDetails }
    exit 1
} finally {
    if (-not $archiveWasPreserved -and -not [string]::IsNullOrWhiteSpace($archivePath)) {
        Remove-Item -LiteralPath $archivePath -Force -ErrorAction SilentlyContinue
    }
}
