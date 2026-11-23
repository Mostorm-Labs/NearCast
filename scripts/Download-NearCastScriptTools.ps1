<#
.SYNOPSIS
Lists or downloads NearCast script-tools releases from Mosapi.

.EXAMPLE
.\scripts\Download-NearCastScriptTools.ps1 -List

.EXAMPLE
.\scripts\Download-NearCastScriptTools.ps1 -Latest -DownloadDir .\downloads

.EXAMPLE
.\scripts\Download-NearCastScriptTools.ps1 -Version 0.1.75 -DownloadDir .\downloads

.EXAMPLE
.\scripts\Download-NearCastScriptTools.ps1 -List -ReleaseFilter release

.DESCRIPTION
Exactly one of -List, -Latest, or -Version must be supplied. Downloads are
accepted only after validation against the matching Mosapi .sha256 asset.
Use -Force to replace an existing ZIP whose hash differs from Mosapi.
By default all Mosapi release states are returned; use -ReleaseFilter to
select all, release, alpha, or beta records. Use -GitHubTools with an exact
four-part -Version for the separate signed NearCast Tools archive.
#>
[CmdletBinding(DefaultParameterSetName = "Latest")]
param(
    [Parameter(Mandatory = $true, ParameterSetName = "List")]
    [switch]$List,

    [Parameter(Mandatory = $true, ParameterSetName = "Latest")]
    [switch]$Latest,

    [Parameter(Mandatory = $true, ParameterSetName = "Version")]
    [string]$Version,

    [Parameter(ParameterSetName = "Version")]
    [string]$UpdateId = "",

    [Parameter(ParameterSetName = "Version")]
    [switch]$GitHubTools,

    [string]$DownloadDir = (Get-Location).ProviderPath,

    # Mosapi's version sort is lexical (for example, v0.1.101 can be placed
    # after v0.1.97). Query a broad window and sort normalized versions locally.
    [ValidateRange(1, 1000)]
    [int]$ListLimit = 100,

    [string]$MosapiToken = $env:MOSAPI_TOKEN,
    [string]$MosapiEndpoint = 'https://mosapi.auditoryworks.co/v1/updates/product/nearcast-rx-windows?fields=version&fields=state&fields=type&populate[otaFiles][populate][0]=file&populate[descriptions][populate][0]=%2A&populate[0]=otaFiles.file&populate[1]=descriptions&populate[otaFiles][populate]=%2A&populate[descriptions][populate]=%2A&filters[version][$gte]=v0.1.0&limit=1',
    [ValidateSet("all", "release", "alpha", "beta")]
    [string]$ReleaseFilter = "all",
    [int]$MosapiProductId = 626,
    [string]$MosapiProductSlug = "nearcast-rx-windows",

    [switch]$Force,
    [switch]$JsonOnly,
    [switch]$NoProgress,
    [switch]$NoSystemProxy
)

$ErrorActionPreference = "Stop"
if ($env:NEARCAST_SCRIPT_TOOLS_GUI_UTF8 -eq "1") {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
}
try {
    [Net.ServicePointManager]::SecurityProtocol =
        [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {
}
if ($NoSystemProxy) {
    [System.Net.WebRequest]::DefaultWebProxy = $null
}

function Write-ProgressLine {
    param([string]$Message)

    if (-not $NoProgress -and -not $JsonOnly) {
        Write-Host ("[{0}] {1}" -f (Get-Date).ToString("HH:mm:ss"), $Message)
    }
}

function Normalize-Version {
    param([string]$Value)

    if ([string]::IsNullOrWhiteSpace($Value)) {
        return ""
    }
    $clean = $Value.Trim().TrimStart("v", "V")
    $match = [regex]::Match($clean, '(\d+\.\d+\.\d+(?:\.\d+)?)')
    if ($match.Success) {
        return $match.Groups[1].Value
    }
    return $clean
}

function Get-ObjectPropertyValue {
    param(
        $Object,
        [string]$Name
    )

    if ($null -eq $Object) {
        return $null
    }
    $property = $Object.PSObject.Properties[$Name]
    if ($null -eq $property) {
        return $null
    }
    return $property.Value
}

function Find-ObjectStringValue {
    param(
        $Object,
        [string[]]$Names
    )

    if ($null -eq $Object) {
        return ""
    }
    foreach ($name in $Names) {
        $property = $Object.PSObject.Properties[$name]
        if ($null -ne $property -and -not [string]::IsNullOrWhiteSpace([string]$property.Value)) {
            return [string]$property.Value
        }
    }
    return ""
}

function Expand-MosapiAttributes {
    param($Object)

    if ($null -eq $Object -or $Object -is [string]) {
        return $Object
    }

    $attributes = Get-ObjectPropertyValue -Object $Object -Name "attributes"
    if ($null -eq $attributes) {
        return $Object
    }

    $id = Get-ObjectPropertyValue -Object $Object -Name "id"
    if ($null -ne $id -and $null -eq (Get-ObjectPropertyValue -Object $attributes -Name "id")) {
        Add-Member -InputObject $attributes -NotePropertyName "id" -NotePropertyValue $id -Force
    }
    return $attributes
}

function Get-MosapiFileAttributes {
    param($File)

    if ($null -eq $File -or $File -is [string]) {
        return $File
    }

    $fileNode = Get-ObjectPropertyValue -Object $File -Name "file"
    if ($null -eq $fileNode) {
        return Expand-MosapiAttributes -Object $File
    }

    $dataNode = Get-ObjectPropertyValue -Object $fileNode -Name "data"
    if ($null -eq $dataNode) {
        return Expand-MosapiAttributes -Object $fileNode
    }
    return Expand-MosapiAttributes -Object $dataNode
}

function Set-UriQueryParameter {
    param(
        [string]$Uri,
        [string]$Name,
        [string]$Value
    )

    $base = $Uri
    $hash = ""
    $hashIndex = $base.IndexOf("#")
    if ($hashIndex -ge 0) {
        $hash = $base.Substring($hashIndex)
        $base = $base.Substring(0, $hashIndex)
    }

    $query = ""
    $queryIndex = $base.IndexOf("?")
    if ($queryIndex -ge 0) {
        $query = $base.Substring($queryIndex + 1)
        $base = $base.Substring(0, $queryIndex)
    }

    $encodedName = [Uri]::EscapeDataString($Name)
    $encodedValue = [Uri]::EscapeDataString($Value)
    $found = $false
    $parts = New-Object System.Collections.Generic.List[string]
    if (-not [string]::IsNullOrWhiteSpace($query)) {
        foreach ($part in ($query -split "&")) {
            if ([string]::IsNullOrWhiteSpace($part)) {
                continue
            }
            $key = ($part -split "=", 2)[0]
            if ([Uri]::UnescapeDataString($key) -eq $Name) {
                $parts.Add(("{0}={1}" -f $encodedName, $encodedValue))
                $found = $true
            } else {
                $parts.Add($part)
            }
        }
    }
    if (-not $found) {
        $parts.Add(("{0}={1}" -f $encodedName, $encodedValue))
    }
    return ("{0}?{1}{2}" -f $base, ($parts -join "&"), $hash)
}

function Set-MosapiReleaseFilterEndpoint {
    param([string]$Endpoint, [string]$Filter)

    $base = $Endpoint
    $hash = ""
    $hashIndex = $base.IndexOf("#")
    if ($hashIndex -ge 0) { $hash = $base.Substring($hashIndex); $base = $base.Substring(0, $hashIndex) }
    $query = ""
    $queryIndex = $base.IndexOf("?")
    if ($queryIndex -ge 0) { $query = $base.Substring($queryIndex + 1); $base = $base.Substring(0, $queryIndex) }
    $parts = New-Object System.Collections.Generic.List[string]
    foreach ($part in ($query -split "&")) {
        if ([string]::IsNullOrWhiteSpace($part)) { continue }
        $key = [Uri]::UnescapeDataString(($part -split "=", 2)[0])
        if ($key -ieq "filters[state][$eq]") { continue }
        $parts.Add($part)
    }
    if ($Filter -ne "all") {
        $parts.Add(([Uri]::EscapeDataString("filters[state][$eq]") + "=" + [Uri]::EscapeDataString($Filter)))
    }
    return ("{0}?{1}{2}" -f $base, ($parts -join "&"), $hash)
}

function Resolve-UriReference {
    param(
        [string]$BaseUri,
        [string]$Value
    )

    if ([string]::IsNullOrWhiteSpace($Value)) {
        return ""
    }
    if ($Value -match '^https?://') {
        return $Value
    }
    return ([Uri]::new([Uri]$BaseUri, $Value)).AbsoluteUri
}

function Get-FileNameFromUrl {
    param([string]$Url)

    $name = [System.IO.Path]::GetFileName(([Uri]$Url).AbsolutePath)
    if ([string]::IsNullOrWhiteSpace($name)) {
        throw "Cannot determine a file name from URL: $Url"
    }
    return [Uri]::UnescapeDataString($name)
}

function Invoke-RestJson {
    param(
        [string]$Uri,
        [hashtable]$Headers = @{}
    )

    $params = @{
        Uri = $Uri
        Headers = $Headers
        Method = "GET"
        ErrorAction = "Stop"
    }
    if ($PSVersionTable.PSVersion.Major -lt 6) {
        $params.UseBasicParsing = $true
    }
    return Invoke-RestMethod @params
}

function Invoke-FileDownload {
    param(
        [string]$Uri,
        [string]$OutFile
    )

    $params = @{
        Uri = $Uri
        OutFile = $OutFile
        ErrorAction = "Stop"
    }
    if ($PSVersionTable.PSVersion.Major -lt 6) {
        $params.UseBasicParsing = $true
    }
    Invoke-WebRequest @params
}

function Get-MosapiUpdateList {
    param(
        [string]$Endpoint,
        [string]$Token,
        [int]$Limit,
        [string]$ReleaseFilter = "all"
    )

    $uri = Set-UriQueryParameter -Uri (Set-MosapiReleaseFilterEndpoint -Endpoint $Endpoint -Filter $ReleaseFilter) -Name "limit" -Value ([string]$Limit)
    $headers = @{}
    if (-not [string]::IsNullOrWhiteSpace($Token)) {
        $headers["Authorization"] = "Bearer $Token"
    }
    Write-ProgressLine "Querying Mosapi updates: $uri"
    $response = Invoke-RestJson -Uri $uri -Headers $headers
    if ($null -ne $response.data) {
        return @($response.data | ForEach-Object { Expand-MosapiAttributes -Object $_ })
    }
    if ($null -ne $response.updates) {
        return @($response.updates | ForEach-Object { Expand-MosapiAttributes -Object $_ })
    }
    if ($response -is [System.Array]) {
        return @($response | ForEach-Object { Expand-MosapiAttributes -Object $_ })
    }
    return @(Expand-MosapiAttributes -Object $response)
}

function Test-MosapiUpdateMatchesProduct {
    param(
        $Update,
        [int]$ProductId,
        [string]$ProductSlug
    )

    $ids = @($Update.productId, $Update.product_id, $Update.product.id) |
        Where-Object { $null -ne $_ -and "$_" -ne "" }
    $slugs = @($Update.productSlug, $Update.product_slug, $Update.slug, $Update.product.slug) |
        Where-Object { -not [string]::IsNullOrWhiteSpace([string]$_) }

    if (@($ids | Where-Object { [int]$_ -eq $ProductId }).Count -gt 0) {
        return $true
    }
    if (@($slugs | Where-Object { [string]$_ -eq $ProductSlug }).Count -gt 0) {
        return $true
    }
    return ($ids.Count -eq 0 -and $slugs.Count -eq 0)
}

function Test-MosapiUpdateMatchesReleaseFilter {
    param($Update, [string]$Filter)
    if ($Filter -eq "all") { return $true }
    $states = @($Update.state, $Update.status, $Update.type, $Update.channel) |
        Where-Object { -not [string]::IsNullOrWhiteSpace([string]$_) }
    return @($states | Where-Object { [string]$_ -ieq $Filter }).Count -gt 0
}

function Get-MosapiOtaFiles {
    param($Update)

    foreach ($name in @("otaFiles", "ota_files", "files", "assets")) {
        $value = Get-ObjectPropertyValue -Object $Update -Name $name
        if ($null -ne $value) {
            return @($value)
        }
    }
    return @()
}

function Get-MosapiFileUrl {
    param(
        $File,
        [string]$BaseUri
    )

    if ($File -is [string]) {
        return Resolve-UriReference -BaseUri $BaseUri -Value $File
    }
    $attributes = Get-MosapiFileAttributes -File $File
    $value = Find-ObjectStringValue -Object $attributes -Names @(
        "url", "downloadUrl", "download_url", "src", "path", "fileUrl", "file_url"
    )
    if ([string]::IsNullOrWhiteSpace($value)) {
        $value = Find-ObjectStringValue -Object $File -Names @(
            "url", "downloadUrl", "download_url", "src", "path", "fileUrl", "file_url"
        )
    }
    return Resolve-UriReference -BaseUri $BaseUri -Value $value
}

function Get-MosapiFileName {
    param(
        $File,
        [string]$Url
    )

    if ($File -is [string]) {
        if ($File -match '^https?://') {
            return Get-FileNameFromUrl -Url $File
        }
        return [System.IO.Path]::GetFileName(($File -split '\?', 2)[0])
    }

    $attributes = Get-MosapiFileAttributes -File $File
    $name = Find-ObjectStringValue -Object $attributes -Names @(
        "name", "fileName", "file_name", "filename", "originalName", "original_name"
    )
    if ([string]::IsNullOrWhiteSpace($name)) {
        $name = Find-ObjectStringValue -Object $File -Names @(
            "name", "fileName", "file_name", "filename", "originalName", "original_name", "type"
        )
    }
    if (-not [string]::IsNullOrWhiteSpace($name)) {
        return $name
    }
    return Get-FileNameFromUrl -Url $Url
}

function Get-VersionSortKey {
    param([string]$VersionValue)

    $normalized = Normalize-Version $VersionValue
    if ($normalized -match '^(\d+)\.(\d+)\.(\d+)(?:\.(\d+))?') {
        # Fixed-width numeric components make Sort-Object compare 0.1.101
        # after 0.1.99 instead of comparing the textual representation.
        return "{0:D10}.{1:D10}.{2:D10}.{3:D10}" -f [int64]$matches[1], [int64]$matches[2], [int64]$matches[3], $(if ($matches[4]) { [int64]$matches[4] } else { 0 })
    }
    return "0000000000.0000000000.0000000000.0000000000"
}

function ConvertTo-NearCastRelease {
    param(
        $Update,
        [string]$Endpoint
    )

    $files = foreach ($file in (Get-MosapiOtaFiles -Update $Update)) {
        $url = Get-MosapiFileUrl -File $file -BaseUri $Endpoint
        if (-not [string]::IsNullOrWhiteSpace($url)) {
            [pscustomobject]@{
                name = Get-MosapiFileName -File $file -Url $url
                url = $url
            }
        }
    }

    $zipMatches = @($files | Where-Object {
        $_.name -match '(?i)^NearCast-.+-script-tools\.zip$'
    } | Sort-Object name | Select-Object -First 1)
    $msiMatches = @($files | Where-Object {
        $_.name -match '(?i)^NearCast-.+-windows-x64\.msi$'
    } | Sort-Object name | Select-Object -First 1)
    if ($zipMatches.Count -eq 0 -and $msiMatches.Count -eq 0) {
        return $null
    }
    $zip = if ($zipMatches.Count -gt 0) { $zipMatches[0] } else { $null }
    $msi = if ($msiMatches.Count -gt 0) { $msiMatches[0] } else { $null }

    $zipSha = @()
    if ($null -ne $zip) {
        $zipSha = @($files | Where-Object { $_.name -eq "$($zip.name).sha256" } | Select-Object -First 1)
    }
    if ($null -ne $zip -and $zipSha.Count -eq 0) {
        $zipSha = @($files | Where-Object {
            $_.name -match '(?i)^NearCast-.+-script-tools\.zip\.sha256$'
        } | Sort-Object name | Select-Object -First 1)
    }

    $msiSha = @()
    if ($null -ne $msi) {
        $msiSha = @($files | Where-Object { $_.name -eq "$($msi.name).sha256" } | Select-Object -First 1)
    }
    if ($null -ne $msi -and $msiSha.Count -eq 0) {
        $msiSha = @($files | Where-Object {
            $_.name -match '(?i)^NearCast-.+-windows-x64\.msi\.sha256$'
        } | Sort-Object name | Select-Object -First 1)
    }

    $versionValue = Find-ObjectStringValue -Object $Update -Names @("version", "name", "title")
    $normalizedVersion = Normalize-Version $versionValue
    if ([string]::IsNullOrWhiteSpace($normalizedVersion) -and $null -ne $zip -and
        $zip.name -match '(?i)^NearCast-v?(.+)-script-tools\.zip$') {
        $normalizedVersion = Normalize-Version $matches[1]
    }
    if ([string]::IsNullOrWhiteSpace($normalizedVersion) -and $null -ne $msi -and
        $msi.name -match '(?i)^NearCast-(.+)-windows-x64\.msi$') {
        $normalizedVersion = Normalize-Version $matches[1]
    }

    return [pscustomobject]@{
        version = $normalizedVersion
        rawVersion = $versionValue
        state = Find-ObjectStringValue -Object $Update -Names @("state", "status")
        type = Find-ObjectStringValue -Object $Update -Names @("type", "channel")
        updateId = Find-ObjectStringValue -Object $Update -Names @("id", "_id", "uuid")
        publishedAt = Find-ObjectStringValue -Object $Update -Names @(
            "publishedAt", "published_at", "releaseDate", "release_date", "createdAt", "created_at", "updatedAt", "updated_at", "date"
        )
        zipName = if ($null -ne $zip) { [string]$zip.name } else { "" }
        zipUrl = if ($null -ne $zip) { [string]$zip.url } else { "" }
        sha256Name = if ($zipSha.Count -gt 0) { [string]$zipSha[0].name } else { "" }
        sha256Url = if ($zipSha.Count -gt 0) { [string]$zipSha[0].url } else { "" }
        hasSha256 = ($zipSha.Count -gt 0)
        msiName = if ($null -ne $msi) { [string]$msi.name } else { "" }
        msiUrl = if ($null -ne $msi) { [string]$msi.url } else { "" }
        msiSha256Name = if ($msiSha.Count -gt 0) { [string]$msiSha[0].name } else { "" }
        msiSha256Url = if ($msiSha.Count -gt 0) { [string]$msiSha[0].url } else { "" }
        hasMsiSha256 = ($msiSha.Count -gt 0)
    }
}

function Get-AvailableNearCastReleases {
    param([int]$QueryLimit)

    $updates = Get-MosapiUpdateList `
        -Endpoint $MosapiEndpoint `
        -Token $MosapiToken `
        -Limit $QueryLimit `
        -ReleaseFilter $ReleaseFilter

    $releases = foreach ($update in $updates) {
        if (Test-MosapiUpdateMatchesProduct `
            -Update $update `
            -ProductId $MosapiProductId `
            -ProductSlug $MosapiProductSlug) {
            if (Test-MosapiUpdateMatchesReleaseFilter -Update $update -Filter $ReleaseFilter) {
                ConvertTo-NearCastRelease -Update $update -Endpoint $MosapiEndpoint
            }
        }
    }
    return @($releases | Where-Object { $null -ne $_ } | Sort-Object `
        -Property @{ Expression = { Get-VersionSortKey -VersionValue $_.version }; Descending = $true })
}

function Read-ExpectedSha256 {
    param([string]$Path, [string]$ExpectedName)

    $content = (Get-Content -LiteralPath $Path -Raw).Trim()
    $pattern = if ($ExpectedName) {
        "(?i)^([a-f0-9]{64})\s+\*?$([regex]::Escape($ExpectedName))$"
    } else { '(?i)\b([a-f0-9]{64})\b' }
    $match = [regex]::Match($content, $pattern)
    if (-not $match.Success) {
        throw "SHA256 file does not contain a valid SHA256 hash: $Path"
    }
    return $match.Groups[1].Value.ToUpperInvariant()
}

function Save-ScriptToolsRelease {
    param($Release)

    if (-not $Release.hasSha256) {
        throw "Mosapi release $($Release.version) does not contain a matching script-tools SHA256 asset."
    }

    $zipLeafName = [System.IO.Path]::GetFileName($Release.zipName)
    $shaLeafName = [System.IO.Path]::GetFileName($Release.sha256Name)
    if ($zipLeafName -ne $Release.zipName -or $shaLeafName -ne $Release.sha256Name) {
        throw "Mosapi returned an unsafe script-tools file name."
    }

    $directory = [System.IO.Path]::GetFullPath($DownloadDir)
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
    $zipPath = Join-Path $directory $zipLeafName
    $shaPath = Join-Path $directory $shaLeafName
    $token = [Guid]::NewGuid().ToString("N")
    $zipTemp = Join-Path $directory (".{0}.{1}.download" -f $zipLeafName, $token)
    $shaTemp = Join-Path $directory (".{0}.{1}.download" -f $shaLeafName, $token)
    $downloadSkipped = $false

    try {
        Write-ProgressLine "Downloading SHA256: $($Release.sha256Url)"
        Invoke-FileDownload -Uri $Release.sha256Url -OutFile $shaTemp
        $expectedName = if ($GitHubTools) { $Release.zipName }
        $expected = Read-ExpectedSha256 -Path $shaTemp -ExpectedName $expectedName

        if ((Test-Path -LiteralPath $zipPath -PathType Leaf) -and -not $Force) {
            $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash.ToUpperInvariant()
            if ($actual -ne $expected) {
                throw "Existing file has a different SHA256: $zipPath. Use -Force to replace it."
            }
            $downloadSkipped = $true
            Write-ProgressLine "Existing $label ZIP is valid; download skipped: $zipPath"
        } else {
            Write-ProgressLine "Downloading $label ZIP: $($Release.zipUrl)"
            Invoke-FileDownload -Uri $Release.zipUrl -OutFile $zipTemp
            $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipTemp).Hash.ToUpperInvariant()
            if ($actual -ne $expected) {
                throw "Downloaded $label ZIP SHA256 mismatch. Expected $expected, actual $actual."
            }
            Move-Item -LiteralPath $zipTemp -Destination $zipPath -Force
        }

        Move-Item -LiteralPath $shaTemp -Destination $shaPath -Force
        return [pscustomobject]@{
            success = $true
            source = if ($GitHubTools) { 'GitHub' } else { 'Mosapi' }
            version = $Release.version
            updateId = $Release.updateId
            zipPath = [System.IO.Path]::GetFullPath($zipPath)
            sha256Path = [System.IO.Path]::GetFullPath($shaPath)
            sha256 = $expected
            downloadSkipped = $downloadSkipped
        }
    } finally {
        Remove-Item -LiteralPath $zipTemp -Force -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $shaTemp -Force -ErrorAction SilentlyContinue
    }
}

if ($List) {
    $queryLimit = [Math]::Min(1000, [Math]::Max($ListLimit, $ListLimit * 2))
    $items = @(Get-AvailableNearCastReleases -QueryLimit $queryLimit | Select-Object -First $ListLimit)
    if ($JsonOnly) {
        [ordered]@{
            success = $true
            source = "Mosapi"
            count = $items.Count
            versions = $items
        } | ConvertTo-Json -Depth 8
    } else {
        $items |
            Select-Object version, state, type, updateId, msiName, hasMsiSha256, zipName, hasSha256 |
            Format-Table -AutoSize
    }
    return
}

if ($GitHubTools) {
    if ($Version -notmatch '^v?(\d{1,6}(?:\.\d{1,6}){3})$') {
        throw 'Select or enter an exact four-part version for NearCast Tools.'
    }
    $versionNumber = $Matches[1]
    $tag = "v$versionNumber"
    $toolsZipName = "NearCast-Tools-$tag-windows-x64.zip"
    $assetUrl = "https://github.com/Mostorm-Labs/NearCast/releases/download/$tag/$toolsZipName"
    $selected = [pscustomobject]@{
        version = $versionNumber
        zipName = $toolsZipName
        sha256Name = "$toolsZipName.sha256"
        zipUrl = $assetUrl
        sha256Url = "$assetUrl.sha256"
        hasSha256 = $true
    }
} else {
    $available = @(Get-AvailableNearCastReleases -QueryLimit 1000)
    if ($available.Count -eq 0) {
        throw "Mosapi did not return any NearCast script-tools releases."
    }

    if ($PSCmdlet.ParameterSetName -eq "Version") {
        $requestedVersion = Normalize-Version $Version
        $selected = @($available | Where-Object {
            $_.version -eq $requestedVersion -and (!$UpdateId -or $_.updateId -ceq $UpdateId)
        } | Select-Object -First 1)
        if ($selected.Count -eq 0) {
            if ($UpdateId) { throw "The selected Mosapi release is no longer available. Query versions again." }
            throw "Mosapi did not return script-tools for NearCast $requestedVersion. Run -List to see available versions."
        }
        $selected = $selected[0]
    } else {
        $selected = @($available | Where-Object { $_.hasSha256 } | Select-Object -First 1)
        if ($selected.Count -eq 0) {
            throw "Mosapi did not return a NearCast script-tools release with a matching SHA256 asset."
        }
        $selected = $selected[0]
    }
}

$label = if ($GitHubTools) { 'NearCast Tools' } else { 'NearCast script-tools' }
Write-ProgressLine ("Resolved {0} version {1}." -f $label, $selected.version)
try {
    $result = Save-ScriptToolsRelease -Release $selected
} catch {
    if ($GitHubTools -and $_.Exception.Response.StatusCode -eq 404) {
        throw "GitHub release $tag does not offer the NearCast Tools ZIP and SHA256."
    }
    throw
}
if ($JsonOnly) {
    $result | ConvertTo-Json -Depth 6
} else {
    Write-Host ("Downloaded: {0}" -f $result.zipPath)
    Write-Host ("SHA256:    {0}" -f $result.sha256)
}
