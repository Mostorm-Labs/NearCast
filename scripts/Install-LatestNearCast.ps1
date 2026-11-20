[CmdletBinding()]
param(
    [ValidateSet("GitHub", "Mosapi", "Auto")]
    [string]$Source = "Mosapi",

    [string]$DownloadDir = (Get-Location).ProviderPath,
    [string]$InstallDir = "$env:ProgramFiles\NearCast",
    [string]$GitHubRepo = "Mostorm-Labs/NearCast",
    [string]$MosapiToken = $env:MOSAPI_TOKEN,
    [string]$MosapiEndpoint = 'https://mosapi.auditoryworks.co/v1/updates/product/nearcast-rx-windows?fields=version&fields=state&fields=type&populate[otaFiles][populate][0]=file&populate[descriptions][populate][0]=%2A&populate[0]=otaFiles.file&populate[1]=descriptions&populate[otaFiles][populate]=%2A&populate[descriptions][populate]=%2A&filters[version][$gte]=v0.1.0&limit=1',
    [ValidateSet("all", "release", "alpha", "beta")]
    [string]$ReleaseFilter = "all",
    [int]$MosapiProductId = 626,
    [string]$MosapiProductSlug = "nearcast-rx-windows",

    [switch]$Elevate,
    [switch]$JsonOnly,
    [switch]$NoProgress,
    [switch]$ProgressEvents,
    [switch]$NoSystemProxy,
    [switch]$ForceDownload,
    [switch]$DownloadOnly,
    [switch]$List,
    [string]$Version = "",

    # Mosapi's version sort is lexical, so query a broad window and sort
    # normalized versions locally before selecting or displaying a release.
    [ValidateRange(1, 1000)]
    [int]$ListLimit = 100,

    [switch]$SkipCloseNearCast,

    [string]$ResultPath = "",

    [ValidateRange(3, 120)]
    [int]$CloseTimeoutSeconds = 20,

    [ValidateRange(1, 30)]
    [int]$PollSeconds = 1,

    [string]$UpdateId = ""
)

# ReleaseFilter controls which Mosapi state/channel records are considered.
# The default all value is intentional so release records are not hidden.

$ErrorActionPreference = "Stop"
if ($env:NEARCAST_SCRIPT_TOOLS_GUI_UTF8 -eq "1") {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
}

$prerequisiteModulePath = Join-Path $PSScriptRoot 'NearCast-InstallPrerequisites.psm1'
$script:PrerequisiteModuleAvailable = Test-Path -LiteralPath $prerequisiteModulePath -PathType Leaf
$script:PrerequisiteMode = if ($script:PrerequisiteModuleAvailable) { 'InstalledDependencyGate' } else { 'LegacyStartupFallback' }
if ($script:PrerequisiteModuleAvailable) {
    try {
        Import-Module $prerequisiteModulePath -Force -ErrorAction Stop
        if ($null -eq (Get-Command Invoke-NearCastInstalledPrerequisites -ErrorAction SilentlyContinue)) {
            throw 'Invoke-NearCastInstalledPrerequisites was not exported by the module.'
        }
    } catch {
        throw "NearCast prerequisite module could not be loaded: $($_.Exception.Message)"
    }
}
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {
}
if ($NoSystemProxy) {
    [System.Net.WebRequest]::DefaultWebProxy = $null
}

function Join-ProcessArguments {
    param([string[]]$Arguments)

    $quoted = foreach ($argument in $Arguments) {
        if ($null -eq $argument) {
            '""'
        } elseif ($argument -notmatch '[\s"]') {
            $argument
        } else {
            '"' + ($argument -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
        }
    }
    return ($quoted -join " ")
}

function ConvertTo-PowerShellSingleQuotedString {
    param([string]$Value)
    return "'" + ($Value -replace "'", "''") + "'"
}

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function Test-IsAdministrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Write-ProgressLine {
    param([string]$Message)
    if (-not $script:QuietProgress) {
        Write-Host ("[{0}] {1}" -f (Get-Date).ToString("HH:mm:ss"), $Message)
    }
}

function Write-GuiProgressEvent {
    param(
        [string]$Type,
        [hashtable]$Data = @{}
    )

    if (-not $ProgressEvents) {
        return
    }

    $eventData = [ordered]@{ type = $Type }
    foreach ($key in $Data.Keys) {
        $eventData[$key] = $Data[$key]
    }
    [Console]::Error.WriteLine('__NEARCAST_PROGRESS__' + ($eventData | ConvertTo-Json -Compress -Depth 4))
}

function ConvertTo-JsonText {
    param($Value)
    return ($Value | ConvertTo-Json -Depth 12)
}

function Save-Result {
    param($Result)

    $json = ConvertTo-JsonText $Result
    if (-not [string]::IsNullOrWhiteSpace($Result.resultPath)) {
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Result.resultPath) | Out-Null
        Set-Content -LiteralPath $Result.resultPath -Value $json -Encoding UTF8
    }
    Write-Output $json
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

function Get-VersionFromMsiFileName {
    param([string]$Path)

    $name = Split-Path -Leaf $Path
    if ($name -match '^NearCast-(.+)-windows-x64\.msi$') {
        return Normalize-Version $matches[1]
    }
    return ""
}

function ConvertTo-VersionObject {
    param([string]$Value)

    $clean = Normalize-Version $Value
    if ([string]::IsNullOrWhiteSpace($clean)) {
        return $null
    }

    $match = [regex]::Match($clean, '^(\d+)\.(\d+)\.(\d+)(?:\.(\d+))?')
    if (-not $match.Success) {
        return $null
    }

    $major = [int]$match.Groups[1].Value
    $minor = [int]$match.Groups[2].Value
    $build = [int]$match.Groups[3].Value
    $revision = if ($match.Groups[4].Success) { [int]$match.Groups[4].Value } else { 0 }
    return [System.Version]::new($major, $minor, $build, $revision)
}

function Compare-VersionValues {
    param(
        [string]$Left,
        [string]$Right
    )

    $leftVersion = ConvertTo-VersionObject $Left
    $rightVersion = ConvertTo-VersionObject $Right
    if ($null -eq $leftVersion -or $null -eq $rightVersion) {
        return $null
    }
    return $leftVersion.CompareTo($rightVersion)
}

function New-BaseResult {
    return [ordered]@{
        success = $false
        reason = ""
        source = ""
        version = ""
        updateId = ""
        msiPath = ""
        sha256Matched = $false
        downloadSkipped = $false
        installResult = $null
        nearCastInstalled = $false
        dependenciesReady = $(if ($script:PrerequisiteModuleAvailable) { $false } else { $null })
        dependencyCheckSkipped = $false
        prerequisiteMode = $script:PrerequisiteMode
        prerequisiteModuleAvailable = $script:PrerequisiteModuleAvailable
        compatibilityWarning = ''
        vcRuntime = $null
        bonjour = $null
        gstreamer = $null
        rebootRequired = $false
        logPath = ""
        resultPath = ""
        error = ""
        startedAtUtc = $script:StartedAtUtc
        finishedAtUtc = ""
        durationSeconds = $null
        download = $null
    }
}

function Complete-Result {
    param(
        $Result,
        [string]$Reason,
        [string]$ErrorMessage = "",
        [int]$ExitCode = 1
    )

    $finished = Get-Date
    $Result.success = $false
    $Result.reason = $Reason
    $Result.error = $ErrorMessage
    $Result.finishedAtUtc = $finished.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    $Result.durationSeconds = [Math]::Round(($finished - $script:Started).TotalSeconds, 3)
    Save-Result $Result
    exit $ExitCode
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

function Get-FileNameFromUrl {
    param([string]$Url)

    $uri = [Uri]$Url
    $name = [System.IO.Path]::GetFileName($uri.AbsolutePath)
    if ([string]::IsNullOrWhiteSpace($name)) {
        throw "Cannot determine file name from URL: $Url"
    }
    return [Uri]::UnescapeDataString($name)
}

function Get-FileNameFromPathOrUrl {
    param([string]$Value)

    if ($Value -match '^https?://') {
        return Get-FileNameFromUrl -Url $Value
    }

    $withoutQuery = ($Value -split '\?', 2)[0]
    $name = [System.IO.Path]::GetFileName($withoutQuery)
    if ([string]::IsNullOrWhiteSpace($name)) {
        throw "Cannot determine file name from value: $Value"
    }
    return $name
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
    $base = New-Object -TypeName System.Uri -ArgumentList $BaseUri
    $resolved = New-Object -TypeName System.Uri -ArgumentList $base, $Value
    return $resolved.AbsoluteUri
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
    $base = $Endpoint; $hash = ""
    $hashIndex = $base.IndexOf("#")
    if ($hashIndex -ge 0) { $hash = $base.Substring($hashIndex); $base = $base.Substring(0, $hashIndex) }
    $query = ""; $queryIndex = $base.IndexOf("?")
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

function Expand-MosapiAttributes {
    param($Object)

    if ($null -eq $Object -or $Object -is [string]) {
        return $Object
    }

    $attributes = Get-ObjectPropertyValue -Object $Object -Name "attributes"
    if ($null -eq $attributes) {
        return $Object
    }

    if ($null -ne (Get-ObjectPropertyValue -Object $Object -Name "id") -and
        $null -eq (Get-ObjectPropertyValue -Object $attributes -Name "id")) {
        Add-Member -InputObject $attributes -NotePropertyName "id" -NotePropertyValue $Object.id -Force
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

function Get-GitHubLatestPackage {
    param([string]$Repository)

    Write-ProgressLine "Resolving latest NearCast release from GitHub repo $Repository..."
    $headers = @{
        "User-Agent" = "NearCast-LatestInstaller"
        "Accept" = "application/vnd.github+json"
    }
    $release = Invoke-RestJson -Uri "https://api.github.com/repos/$Repository/releases/latest" -Headers $headers
    $assets = @($release.assets)
    $msiAsset = $assets |
        Where-Object { $_.name -match '^NearCast-.+-windows-x64\.msi$' } |
        Sort-Object -Property name |
        Select-Object -First 1
    if ($null -eq $msiAsset) {
        throw "Latest GitHub release does not contain NearCast-*-windows-x64.msi."
    }

    $shaAsset = $assets |
        Where-Object { $_.name -eq "$($msiAsset.name).sha256" } |
        Select-Object -First 1
    if ($null -eq $shaAsset) {
        $shaAsset = $assets |
            Where-Object { $_.name -match '^NearCast-.+-windows-x64\.msi\.sha256$' } |
            Sort-Object -Property name |
            Select-Object -First 1
    }
    if ($null -eq $shaAsset) {
        throw "Latest GitHub release does not contain a matching .msi.sha256 asset."
    }

    $version = Normalize-Version $release.tag_name
    if ([string]::IsNullOrWhiteSpace($version) -and $msiAsset.name -match '^NearCast-(.+)-windows-x64\.msi$') {
        $version = Normalize-Version $matches[1]
    }

    return [ordered]@{
        source = "GitHub"
        version = $version
        releaseName = [string]$release.name
        releaseTag = [string]$release.tag_name
        msiName = [string]$msiAsset.name
        msiUrl = [string]$msiAsset.browser_download_url
        sha256Name = [string]$shaAsset.name
        sha256Url = [string]$shaAsset.browser_download_url
    }
}

function Get-MosapiUpdatesUri {
    param([string]$Endpoint)

    $builder = [UriBuilder]$Endpoint
    $path = $builder.Path.TrimEnd("/")
    if ($path -match '/updates(/|$)') {
        return $builder.Uri.AbsoluteUri
    }
    if ($path -match '/upload$') {
        $path = $path.Substring(0, $path.Length - "/upload".Length)
    }
    $builder.Path = ($path.TrimEnd("/") + "/updates")
    $builder.Query = ""
    return $builder.Uri.AbsoluteUri
}

function Get-MosapiUpdateList {
    param(
        [string]$UpdatesUri,
        [string]$Token
    )

    $headers = @{}
    if (-not [string]::IsNullOrWhiteSpace($Token)) {
        $headers["Authorization"] = "Bearer $Token"
    }
    $response = Invoke-RestJson -Uri $UpdatesUri -Headers $headers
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

    $candidateIds = @(
        $Update.productId,
        $Update.product_id,
        $Update.product.id
    ) | Where-Object { $null -ne $_ -and "$_" -ne "" }

    $candidateSlugs = @(
        $Update.productSlug,
        $Update.product_slug,
        $Update.slug,
        $Update.product.slug
    ) | Where-Object { -not [string]::IsNullOrWhiteSpace([string]$_) }

    $idMatches = $false
    foreach ($id in $candidateIds) {
        if ([int]$id -eq $ProductId) {
            $idMatches = $true
            break
        }
    }

    $slugMatches = $false
    foreach ($slug in $candidateSlugs) {
        if ([string]$slug -eq $ProductSlug) {
            $slugMatches = $true
            break
        }
    }

    if ($idMatches -or $slugMatches) {
        return $true
    }

    return ($candidateIds.Count -eq 0 -and $candidateSlugs.Count -eq 0)
}

function Test-MosapiUpdateMatchesReleaseFilter {
    param($Update, [string]$Filter)
    if ($Filter -eq "all") { return $true }
    $states = @($Update.state, $Update.status, $Update.type, $Update.channel) |
        Where-Object { -not [string]::IsNullOrWhiteSpace([string]$_) }
    return @($states | Where-Object { [string]$_ -ieq $Filter }).Count -gt 0
}

function Get-MosapiSortKey {
    param($Update)

    $dateValue = Find-ObjectStringValue -Object $Update -Names @("publishedAt", "published_at", "releaseDate", "release_date", "createdAt", "created_at", "updatedAt", "updated_at", "date")
    $versionValue = Find-ObjectStringValue -Object $Update -Names @("version", "name", "title")

    $ticks = 0
    if (-not [string]::IsNullOrWhiteSpace($dateValue)) {
        try {
            $ticks = ([DateTimeOffset]::Parse($dateValue)).UtcTicks
        } catch {
            $ticks = 0
        }
    }

    $version = Normalize-Version $versionValue
    # Compare X.Y.Z.Build numerically. The API's lexical version sort is not
    # reliable: for example, 0.1.101 may sort before/after 0.1.99 depending
    # on the backend representation. Date and id are only tie breakers.
    $versionKey = "0000000000.0000000000.0000000000.0000000000"
    if ($version -match '^(\d+)\.(\d+)\.(\d+)(?:\.(\d+))?') {
        $versionKey = "{0:D10}.{1:D10}.{2:D10}.{3:D10}" -f [int64]$matches[1], [int64]$matches[2], [int64]$matches[3], $(if ($matches[4]) { [int64]$matches[4] } else { 0 })
    }

    $idValue = 0L
    $idText = Find-ObjectStringValue -Object $Update -Names @("id", "_id", "uuid")
    [void][int64]::TryParse($idText, [Globalization.NumberStyles]::Integer, [Globalization.CultureInfo]::InvariantCulture, [ref]$idValue)
    return "{0}-{1:D20}-{2:D20}" -f $versionKey, $ticks, $idValue
}

function Get-MosapiOtaFiles {
    param($Update)

    $otaFiles = $Update.otaFiles
    if ($null -eq $otaFiles) {
        $otaFiles = $Update.ota_files
    }
    if ($null -eq $otaFiles) {
        $otaFiles = $Update.files
    }
    if ($null -eq $otaFiles) {
        $otaFiles = $Update.assets
    }
    return @($otaFiles)
}

function Get-MosapiFileUrl {
    param(
        $File,
        [string]$BaseUri
    )

    if ($File -is [string]) {
        return Resolve-UriReference -BaseUri $BaseUri -Value $File
    }

    $fileAttributes = Get-MosapiFileAttributes -File $File
    $value = Find-ObjectStringValue -Object $fileAttributes -Names @("url", "downloadUrl", "download_url", "src", "path", "fileUrl", "file_url")
    if ([string]::IsNullOrWhiteSpace($value)) {
        $value = Find-ObjectStringValue -Object $File -Names @("url", "downloadUrl", "download_url", "src", "path", "fileUrl", "file_url")
    }
    return Resolve-UriReference -BaseUri $BaseUri -Value $value
}

function Get-MosapiFileName {
    param(
        $File,
        [string]$Url
    )

    if ($File -is [string]) {
        return Get-FileNameFromPathOrUrl -Value $File
    }

    $fileAttributes = Get-MosapiFileAttributes -File $File
    $name = Find-ObjectStringValue -Object $fileAttributes -Names @("name", "fileName", "file_name", "filename", "originalName", "original_name")
    if ([string]::IsNullOrWhiteSpace($name)) {
        $name = Find-ObjectStringValue -Object $File -Names @("name", "fileName", "file_name", "filename", "originalName", "original_name", "type")
    }
    if (-not [string]::IsNullOrWhiteSpace($name)) {
        return $name
    }
    return Get-FileNameFromUrl -Url $Url
}

function Get-MosapiLatestPackage {
    param(
        [string]$Endpoint,
        [string]$Token,
        [int]$ProductId,
        [string]$ProductSlug,
        [string]$Version = "",
        [string]$UpdateId = "",
        [string]$ReleaseFilter = "all"
    )

    $requestedVersion = Normalize-Version $Version
    # Do not trust Mosapi's lexical version ordering for either -latest or a
    # specific version lookup. The local numeric sort below is authoritative.
    $queryLimit = "1000"
    $updatesUri = Set-UriQueryParameter -Uri (Set-MosapiReleaseFilterEndpoint -Endpoint (Get-MosapiUpdatesUri -Endpoint $Endpoint) -Filter $ReleaseFilter) -Name "limit" -Value $queryLimit
    if ([string]::IsNullOrWhiteSpace($requestedVersion)) {
        Write-ProgressLine "Resolving latest NearCast update from Mosapi $updatesUri..."
    } else {
        Write-ProgressLine "Resolving NearCast version $requestedVersion from Mosapi $updatesUri..."
    }
    $updates = Get-MosapiUpdateList -UpdatesUri $updatesUri -Token $Token
    $matchingUpdates = @($updates | Where-Object {
        (Test-MosapiUpdateMatchesProduct -Update $_ -ProductId $ProductId -ProductSlug $ProductSlug) -and
        (Test-MosapiUpdateMatchesReleaseFilter -Update $_ -Filter $ReleaseFilter) -and
        (!$UpdateId -or (Find-ObjectStringValue -Object $_ -Names @("id", "_id", "uuid")) -ceq $UpdateId)
    })
    if ($matchingUpdates.Count -eq 0) {
        if ($UpdateId) { throw "The selected Mosapi release is no longer available. Query versions again." }
        throw "Mosapi did not return updates matching product id $ProductId or slug $ProductSlug."
    }

    if (-not [string]::IsNullOrWhiteSpace($requestedVersion)) {
        $matchingUpdates = @($matchingUpdates | Where-Object {
            $candidateVersion = Normalize-Version (Find-ObjectStringValue -Object $_ -Names @("version", "name", "title"))
            if ([string]::IsNullOrWhiteSpace($candidateVersion)) {
                $candidateVersion = ""
                $candidateFiles = Get-MosapiOtaFiles -Update $_
                foreach ($candidateFile in $candidateFiles) {
                    $candidateUrl = Get-MosapiFileUrl -File $candidateFile -BaseUri $Endpoint
                    if (-not [string]::IsNullOrWhiteSpace($candidateUrl)) {
                        $candidateName = Get-MosapiFileName -File $candidateFile -Url $candidateUrl
                        if ($candidateName -match 'NearCast-(.+)-windows-x64\.msi') {
                            $candidateVersion = Normalize-Version $matches[1]
                            break
                        }
                    }
                }
            }
            $candidateVersion -eq $requestedVersion
        })
        if ($matchingUpdates.Count -eq 0) {
            throw "Mosapi did not return NearCast version $requestedVersion. Run -List to see available versions."
        }
    }

    $latest = $matchingUpdates |
        Sort-Object -Property @{ Expression = { Get-MosapiSortKey -Update $_ }; Descending = $true } |
        Select-Object -First 1

    $otaFiles = Get-MosapiOtaFiles -Update $latest
    if ($otaFiles.Count -eq 0) {
        throw "Latest Mosapi update does not contain otaFiles."
    }

    $fileInfos = foreach ($file in $otaFiles) {
        $url = Get-MosapiFileUrl -File $file -BaseUri $Endpoint
        if (-not [string]::IsNullOrWhiteSpace($url)) {
            [pscustomobject]@{
                file = $file
                url = $url
                name = Get-MosapiFileName -File $file -Url $url
            }
        }
    }

    $msiPattern = if ($UpdateId) { '^NearCast-.+-windows-x64\.msi$' } else { '\.msi$' }
    $msiFile = @($fileInfos | Where-Object { $_.name -match $msiPattern } | Sort-Object -Property name | Select-Object -First 1)
    if ($msiFile.Count -eq 0) {
        throw "Latest Mosapi update does not contain an MSI in otaFiles."
    }
    $msiFile = $msiFile[0]

    $shaFile = @($fileInfos | Where-Object { $_.name -eq "$($msiFile.name).sha256" } | Select-Object -First 1)
    if ($shaFile.Count -eq 0) {
        $shaPattern = $msiPattern.TrimEnd('$') + '\.sha256$'
        $shaFile = @($fileInfos | Where-Object { $_.name -match $shaPattern } | Sort-Object -Property name | Select-Object -First 1)
    }
    if ($shaFile.Count -eq 0) {
        throw "Latest Mosapi update does not contain an MSI .sha256 in otaFiles."
    }
    $shaFile = $shaFile[0]

    $version = Normalize-Version (Find-ObjectStringValue -Object $latest -Names @("version", "name", "title"))
    if ([string]::IsNullOrWhiteSpace($version) -and $msiFile.name -match 'NearCast-(.+)-windows-x64\.msi') {
        $version = Normalize-Version $matches[1]
    }

    return [ordered]@{
        source = "Mosapi"
        version = $version
        updateId = Find-ObjectStringValue -Object $latest -Names @("id", "_id", "uuid")
        msiName = [string]$msiFile.name
        msiUrl = [string]$msiFile.url
        sha256Name = [string]$shaFile.name
        sha256Url = [string]$shaFile.url
    }
}

function Get-MosapiUpdateVersions {
    param(
        [string]$Endpoint,
        [string]$Token,
        [int]$ProductId,
        [string]$ProductSlug,
        [int]$Limit,
        [string]$ReleaseFilter = "all"
    )

    $updatesUri = Set-UriQueryParameter -Uri (Set-MosapiReleaseFilterEndpoint -Endpoint (Get-MosapiUpdatesUri -Endpoint $Endpoint) -Filter $ReleaseFilter) -Name "limit" -Value ([string]$Limit)
    Write-ProgressLine "Listing NearCast updates from Mosapi $updatesUri..."
    $updates = Get-MosapiUpdateList -UpdatesUri $updatesUri -Token $Token
    $matchingUpdates = @($updates | Where-Object {
        (Test-MosapiUpdateMatchesProduct -Update $_ -ProductId $ProductId -ProductSlug $ProductSlug) -and
        (Test-MosapiUpdateMatchesReleaseFilter -Update $_ -Filter $ReleaseFilter)
    })
    $sortedUpdates = @(
        $matchingUpdates |
            Sort-Object -Property @{ Expression = { Get-MosapiSortKey -Update $_ }; Descending = $true } |
            Select-Object -First $Limit
    )

    $items = foreach ($update in $sortedUpdates) {
        $otaFiles = Get-MosapiOtaFiles -Update $update
        $fileInfos = foreach ($file in $otaFiles) {
            $url = Get-MosapiFileUrl -File $file -BaseUri $Endpoint
            if (-not [string]::IsNullOrWhiteSpace($url)) {
                [pscustomobject]@{
                    name = Get-MosapiFileName -File $file -Url $url
                    url = $url
                }
            }
        }
        $msiFile = @($fileInfos | Where-Object { $_.name -match '\.msi$' -and $_.name -notmatch '\.sha256$' } | Sort-Object -Property name | Select-Object -First 1)
        $shaFile = @($fileInfos | Where-Object { $_.name -match '\.msi\.sha256$' } | Sort-Object -Property name | Select-Object -First 1)
        $version = Normalize-Version (Find-ObjectStringValue -Object $update -Names @("version", "name", "title"))
        if ([string]::IsNullOrWhiteSpace($version) -and $msiFile.Count -gt 0 -and $msiFile[0].name -match 'NearCast-(.+)-windows-x64\.msi') {
            $version = Normalize-Version $matches[1]
        }

        [pscustomobject]@{
            version = $version
            rawVersion = Find-ObjectStringValue -Object $update -Names @("version", "name", "title")
            state = Find-ObjectStringValue -Object $update -Names @("state", "status")
            type = Find-ObjectStringValue -Object $update -Names @("type", "channel")
            updateId = Find-ObjectStringValue -Object $update -Names @("id", "_id", "uuid")
            publishedAt = Find-ObjectStringValue -Object $update -Names @("publishedAt", "published_at", "releaseDate", "release_date", "createdAt", "created_at", "updatedAt", "updated_at", "date")
            msiName = if ($msiFile.Count -gt 0) { [string]$msiFile[0].name } else { "" }
            hasSha256 = ($shaFile.Count -gt 0)
        }
    }

    return [ordered]@{
        success = $true
        source = "Mosapi"
        endpoint = $updatesUri
        limit = $Limit
        count = @($items).Count
        versions = @($items)
    }
}

function Resolve-LatestPackage {
    param(
        [string]$RequestedSource,
        [string]$Repository,
        [string]$Token,
        [string]$Endpoint,
        [int]$ProductId,
        [string]$ProductSlug,
        [string]$Version = "",
        [string]$UpdateId = "",
        [string]$ReleaseFilter = "all"
    )

    if (-not [string]::IsNullOrWhiteSpace($Version) -and $RequestedSource -ne "Mosapi") {
        throw "-Version is only supported with -Source Mosapi."
    }
    if ($UpdateId -and !(Normalize-Version $Version)) {
        throw "-UpdateId requires -Version."
    }

    if ($RequestedSource -eq "GitHub") {
        return Get-GitHubLatestPackage -Repository $Repository
    }

    if ($RequestedSource -eq "Mosapi") {
        return Get-MosapiLatestPackage -Endpoint $Endpoint -Token $Token -ProductId $ProductId -ProductSlug $ProductSlug -Version $Version -UpdateId $UpdateId -ReleaseFilter $ReleaseFilter
    }

    try {
        return Get-MosapiLatestPackage -Endpoint $Endpoint -Token $Token -ProductId $ProductId -ProductSlug $ProductSlug -Version $Version -ReleaseFilter $ReleaseFilter
    } catch {
        Write-ProgressLine "Mosapi lookup failed in Auto mode, falling back to GitHub: $($_.Exception.Message)"
    }

    return Get-GitHubLatestPackage -Repository $Repository
}

function Invoke-FileDownload {
    param(
        [string]$Uri,
        [string]$OutFile,
        [hashtable]$Headers = @{},
        [switch]$ReportProgress
    )

    if (-not $ReportProgress -or -not $ProgressEvents) {
        $params = @{
            Uri = $Uri
            OutFile = $OutFile
            ErrorAction = "Stop"
        }
        if ($Headers.Count -gt 0) {
            $params["Headers"] = $Headers
        }
        if ($PSVersionTable.PSVersion.Major -lt 6) {
            $params.UseBasicParsing = $true
        }
        Invoke-WebRequest @params
        return
    }

    $partialPath = "$OutFile.nearcast-download"
    Remove-Item -LiteralPath $partialPath -Force -ErrorAction SilentlyContinue
    $client = New-Object System.Net.WebClient
    if ($NoSystemProxy) {
        $client.Proxy = $null
    }
    foreach ($key in $Headers.Keys) {
        $client.Headers[[string]$key] = [string]$Headers[$key]
    }

    $responseStream = $null
    $output = $null
    try {
        $responseStream = $client.OpenRead($Uri)
        $totalBytes = [int64]$client.ResponseHeaders['Content-Length']
        Write-GuiProgressEvent -Type 'download-start' -Data @{
            path = $OutFile
            totalBytes = $totalBytes
        }

        $output = New-Object System.IO.FileStream(
            $partialPath,
            [System.IO.FileMode]::Create,
            [System.IO.FileAccess]::Write,
            [System.IO.FileShare]::None)
        $buffer = New-Object byte[] (1024 * 1024)
        $receivedBytes = [int64]0
        $lastPercent = -1
        while (($read = $responseStream.Read($buffer, 0, $buffer.Length)) -gt 0) {
            $output.Write($buffer, 0, $read)
            $receivedBytes += $read
            $percent = if ($totalBytes -gt 0) {
                [Math]::Min(100, [int][Math]::Floor(($receivedBytes * 100.0) / $totalBytes))
            } else {
                0
            }
            if ($percent -ne $lastPercent) {
                Write-GuiProgressEvent -Type 'download-progress' -Data @{
                    path = $OutFile
                    percent = $percent
                    receivedBytes = $receivedBytes
                    totalBytes = $totalBytes
                }
                $lastPercent = $percent
            }
        }
        $output.Flush()
        $output.Dispose()
        $output = $null
        Move-Item -LiteralPath $partialPath -Destination $OutFile -Force
        Write-GuiProgressEvent -Type 'download-complete' -Data @{
            path = $OutFile
            receivedBytes = $receivedBytes
            totalBytes = $totalBytes
        }
    } finally {
        if ($null -ne $output) { $output.Dispose() }
        if ($null -ne $responseStream) { $responseStream.Dispose() }
        $client.Dispose()
        Remove-Item -LiteralPath $partialPath -Force -ErrorAction SilentlyContinue
    }
}

function Read-ExpectedSha256 {
    param([string]$Sha256Path)

    if (-not (Test-Path -LiteralPath $Sha256Path -PathType Leaf)) {
        throw "SHA256 file was not found: $Sha256Path"
    }

    $content = (Get-Content -LiteralPath $Sha256Path -Raw).Trim()
    $match = [regex]::Match($content, '(?i)\b([a-f0-9]{64})\b')
    if (-not $match.Success) {
        throw "SHA256 file does not contain a valid SHA256 hash: $Sha256Path"
    }
    return $match.Groups[1].Value.ToUpperInvariant()
}

function Test-MsiSha256 {
    param(
        [string]$MsiPath,
        [string]$Sha256Path
    )

    $expected = Read-ExpectedSha256 -Sha256Path $Sha256Path
    $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $MsiPath).Hash.ToUpperInvariant()
    return [ordered]@{
        matched = ($actual -eq $expected)
        expected = $expected
        actual = $actual
    }
}

function Get-DownloadedPackagePaths {
    param(
        $Package,
        [string]$Directory
    )

    $msiName = $Package.msiName
    $shaName = $Package.sha256Name
    if ([string]::IsNullOrWhiteSpace($msiName)) {
        $msiName = Get-FileNameFromUrl -Url $Package.msiUrl
    }
    if ([string]::IsNullOrWhiteSpace($shaName)) {
        $shaName = "$msiName.sha256"
    }

    return [ordered]@{
        msiPath = Join-Path $Directory $msiName
        sha256Path = Join-Path $Directory $shaName
    }
}

function Save-SelectedPackageFiles {
    param(
        $Package,
        [string]$Directory,
        [hashtable]$Headers,
        [switch]$Force
    )

    foreach ($name in $Package.msiName, $Package.sha256Name) {
        if ($name -ne [IO.Path]::GetFileName($name) -or $name.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0) {
            throw "Mosapi returned an unsafe installer file name."
        }
    }
    $paths = Get-DownloadedPackagePaths -Package $Package -Directory $Directory
    $token = [guid]::NewGuid().ToString("N")
    $msiTemp = Join-Path $Directory (".$token.msi.download")
    $shaTemp = Join-Path $Directory (".$token.sha256.download")
    $reuse = [IO.File]::Exists($paths.msiPath) -and !$Force
    try {
        # The same filename can belong to several release records. A cached
        # MSI and its cached checksum alone do not identify the selected release.
        Invoke-FileDownload -Uri $Package.sha256Url -OutFile $shaTemp -Headers $Headers
        $expected = Read-ExpectedSha256 -Sha256Path $shaTemp
        if ($reuse) {
            Write-GuiProgressEvent -Type 'download-reused' -Data @{ path = $paths.msiPath }
            $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $paths.msiPath).Hash
            if ($actual -ne $expected) {
                throw "The existing MSI does not match the selected release. Select Replace mismatched downloads or use -ForceDownload."
            }
        } else {
            Invoke-FileDownload -Uri $Package.msiUrl -OutFile $msiTemp -Headers $Headers -ReportProgress
            $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $msiTemp).Hash
            if ($actual -ne $expected) { throw "Downloaded MSI SHA256 does not match the selected release." }
            Move-Item -LiteralPath $msiTemp -Destination $paths.msiPath -Force
        }
        Move-Item -LiteralPath $shaTemp -Destination $paths.sha256Path -Force
        return [ordered]@{msiPath=$paths.msiPath;sha256Path=$paths.sha256Path;downloadSkipped=$reuse}
    } finally {
        Remove-Item -LiteralPath $msiTemp,$shaTemp -Force -ErrorAction SilentlyContinue
    }
}

function Save-PackageFiles {
    param(
        $Package,
        [string]$Directory,
        [hashtable]$Headers = @{},
        [switch]$Force,
        [switch]$MatchPublishedHash
    )

    New-Item -ItemType Directory -Force -Path $Directory | Out-Null
    if ($MatchPublishedHash) {
        return Save-SelectedPackageFiles -Package $Package -Directory $Directory -Headers $Headers -Force:$Force
    }
    $paths = Get-DownloadedPackagePaths -Package $Package -Directory $Directory
    $msiExists = Test-Path -LiteralPath $paths.msiPath -PathType Leaf
    $shaExists = Test-Path -LiteralPath $paths.sha256Path -PathType Leaf
    $skipped = ($msiExists -and $shaExists -and -not $Force)

    if ($skipped) {
        Write-ProgressLine "Installer package already exists, skipping download: $($paths.msiPath)"
        Write-GuiProgressEvent -Type 'download-reused' -Data @{ path = $paths.msiPath }
    } else {
        Write-ProgressLine "Downloading MSI from $($Package.msiUrl)"
        Invoke-FileDownload -Uri $Package.msiUrl -OutFile $paths.msiPath -Headers $Headers -ReportProgress
        Write-ProgressLine "Downloading SHA256 from $($Package.sha256Url)"
        Invoke-FileDownload -Uri $Package.sha256Url -OutFile $paths.sha256Path -Headers $Headers
    }

    return [ordered]@{
        msiPath = $paths.msiPath
        sha256Path = $paths.sha256Path
        downloadSkipped = $skipped
    }
}

function Get-ExecutableInfo {
    param([string]$ExePath)

    $info = [ordered]@{
        path = $ExePath
        exists = $false
        versionOutput = ""
        productVersion = ""
        fileVersion = ""
        fileBuildPart = $null
        sha256 = ""
    }

    if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
        return $info
    }

    $info.exists = $true
    try {
        $info.versionOutput = (& $ExePath --version 2>&1 | Out-String).Trim()
    } catch {
        $info.versionOutput = $_.Exception.Message
    }

    try {
        $versionInfo = (Get-Item -LiteralPath $ExePath).VersionInfo
        $info.productVersion = $versionInfo.ProductVersion
        $info.fileVersion = $versionInfo.FileVersion
        $info.fileBuildPart = $versionInfo.FileBuildPart
    } catch {
    }

    try {
        $info.sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $ExePath).Hash
    } catch {
    }

    return $info
}

function Get-LogSummary {
    param([string]$Path)

    $summary = [ordered]@{
        exists = $false
        msiStatusCode = $null
        mainEngineExitCode = $null
        productVersion = ""
        productMessage = ""
        nearcastFileDecision = ""
        closeApplicationSeen = $false
        closeApplicationResult = ""
        removeFilesSeen = $false
        cleanupComponentSeen = $false
        removeExistingProductsSeen = $false
        insufficientPrivileges = $false
        userCancelled = $false
        anotherInstallInProgress = $false
        fileNotReplaced = $false
        returnValue3Seen = $false
        failureLines = @()
    }

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return $summary
    }

    $summary.exists = $true
    $lines = @(Get-Content -LiteralPath $Path -ErrorAction SilentlyContinue)
    $failures = New-Object System.Collections.Generic.List[string]

    foreach ($line in $lines) {
        if ($line -match 'Installation success or error status:\s*(\d+)') {
            $summary.msiStatusCode = [int]$matches[1]
        }
        if ($line -match 'MainEngineThread is returning\s+(-?\d+)') {
            $summary.mainEngineExitCode = [int]$matches[1]
        }
        if ($line -match 'Product Version:\s*([0-9]+\.[0-9]+\.[0-9]+)') {
            $summary.productVersion = $matches[1]
        }
        if ($line -match 'Product:\s*NearCast\s*--\s*(.+)$') {
            $summary.productMessage = $matches[1].Trim()
        }
        if ($line -match 'Wix4CloseApplications') {
            $summary.closeApplicationSeen = $true
            if ($line -match 'Return value\s+(\d+)') {
                $summary.closeApplicationResult = $matches[1]
            }
        }
        if ($line -match 'Doing action:\s*RemoveFiles|Action start .*RemoveFiles') {
            $summary.removeFilesSeen = $true
        }
        if ($line -match 'cmp_RemoveLegacyNearCastExe|RemoveLegacyNearCastExe') {
            $summary.cleanupComponentSeen = $true
        }
        if ($line -match 'RemoveExistingProducts') {
            $summary.removeExistingProductsSeen = $true
        }
        if ($line -match 'File:\s*.*\\NearCast\\nearcast\.exe;\s*(.+)$') {
            $summary.nearcastFileDecision = $matches[1].Trim()
            if ($line -match "Won't Overwrite") {
                $summary.fileNotReplaced = $true
            }
        }
        if ($line -match 'insufficient privileges|Error 1925') {
            $summary.insufficientPrivileges = $true
        }
        if ($line -match 'User cancelled|User canceled|error status:\s*1602') {
            $summary.userCancelled = $true
        }
        if ($line -match 'another installation is already in progress|error status:\s*1618') {
            $summary.anotherInstallInProgress = $true
        }
        if ($line -match 'Return value 3') {
            $summary.returnValue3Seen = $true
        }

        $isNoise = $line -match 'Note:\s*1:\s*2228'
        $looksBad = $line -match '(?i)(installation failed|error status:\s*[1-9]\d*|Return value 3|insufficient privileges|Error 1925|Won''t Overwrite.*nearcast\.exe)'
        if ($looksBad -and -not $isNoise) {
            $failures.Add($line)
        }
    }

    if ($failures.Count -gt 0) {
        $start = [Math]::Max(0, $failures.Count - 20)
        $summary.failureLines = @($failures.GetRange($start, $failures.Count - $start))
    }

    return $summary
}

function Get-FailureReason {
    param(
        [int]$ExitCode,
        $LogSummary,
        $Validation
    )

    if ($ExitCode -eq 0 -or $ExitCode -eq 3010) {
        if ($Validation.versionMatched) {
            if ($ExitCode -eq 3010) {
                return "SuccessRebootRequired"
            }
            return "Success"
        }
        return "InstallCompletedButValidationFailed"
    }

    if ($ExitCode -eq 740 -or $LogSummary.insufficientPrivileges) {
        return "ElevationRequiredOrInsufficientPrivileges"
    }
    if ($ExitCode -eq 1602 -or $LogSummary.userCancelled) {
        return "UserCancelled"
    }
    if ($ExitCode -eq 1618 -or $LogSummary.anotherInstallInProgress) {
        return "AnotherInstallInProgress"
    }
    if ($ExitCode -eq 1619) {
        return "MsiPackageCouldNotBeOpened"
    }
    if ($ExitCode -eq 1638) {
        return "AnotherVersionAlreadyInstalled"
    }
    if ($LogSummary.fileNotReplaced) {
        return "NearCastExeWasNotReplaced"
    }
    if ($LogSummary.returnValue3Seen) {
        return "MsiFatalActionFailure"
    }
    return "MsiExecFailed"
}

function Test-VersionMatch {
    param(
        $ExecutableInfo,
        [string]$Expected,
        [string]$MsiProductVersion
    )

    $expectedClean = Normalize-Version $Expected
    if ([string]::IsNullOrWhiteSpace($expectedClean)) {
        $expectedClean = Normalize-Version $MsiProductVersion
    }

    $result = [ordered]@{
        expectedVersion = $expectedClean
        versionMatched = $false
        message = ""
    }

    if (-not $ExecutableInfo.exists) {
        $result.message = "Installed nearcast.exe was not found."
        return $result
    }

    if ([string]::IsNullOrWhiteSpace($expectedClean)) {
        $hasAnyVersion = -not [string]::IsNullOrWhiteSpace($ExecutableInfo.productVersion) -or
            -not [string]::IsNullOrWhiteSpace($ExecutableInfo.fileVersion) -or
            -not [string]::IsNullOrWhiteSpace($ExecutableInfo.versionOutput)
        $result.versionMatched = $hasAnyVersion
        $result.message = if ($hasAnyVersion) { "Executable exists and exposes version data." } else { "Executable exists but exposes no version data." }
        return $result
    }

    $versionOutput = [string]$ExecutableInfo.versionOutput
    $productVersion = [string]$ExecutableInfo.productVersion
    $fileVersion = [string]$ExecutableInfo.fileVersion
    $expectedWithPrefix = "v$expectedClean"
    $match = $false

    if ($productVersion -eq $expectedClean -or $productVersion -eq $expectedWithPrefix) {
        $match = $true
    }
    if ($fileVersion -eq $expectedClean -or ($expectedClean -match '^\d+\.\d+\.\d+$' -and $fileVersion -eq "$expectedClean.0")) {
        $match = $true
    }
    if ($versionOutput -match ('(?<![0-9.])v?' + [regex]::Escape($expectedClean) + '(?![0-9.])')) {
        $match = $true
    }

    $result.versionMatched = $match
    $result.message = if ($match) {
        "Installed nearcast.exe matches expected version $expectedClean."
    } else {
        "Installed nearcast.exe does not match expected version $expectedClean."
    }
    return $result
}

function Get-LatestInstallerPhase {
    param([string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return ""
    }

    $tail = @(Get-Content -LiteralPath $Path -Tail 80 -ErrorAction SilentlyContinue)
    for ($index = $tail.Count - 1; $index -ge 0; --$index) {
        $line = $tail[$index]
        if ($line -match 'File:\s*.*\\NearCast\\nearcast\.exe;\s*(.+)$') {
            return "nearcast.exe: $($matches[1].Trim())"
        }
        if ($line -match 'Product:\s*NearCast\s*--\s*(.+)$') {
            return "NearCast: $($matches[1].Trim())"
        }
        if ($line -match 'Doing action:\s*([A-Za-z0-9_]+)') {
            return "MSI action: $($matches[1])"
        }
        if ($line -match 'Action start .*:\s*([A-Za-z0-9_]+)\.') {
            return "MSI action: $($matches[1])"
        }
    }
    return ""
}

function Get-NearCastProcessSnapshot {
    $processes = @(Get-Process -Name "nearcast" -ErrorAction SilentlyContinue)
    foreach ($process in $processes) {
        $path = ""
        try {
            $path = [string]$process.MainModule.FileName
        } catch {
        }
        [pscustomobject]@{
            id = $process.Id
            path = $path
            mainWindowHandle = $process.MainWindowHandle.ToInt64()
            mainWindowTitle = [string]$process.MainWindowTitle
            responding = $process.Responding
        }
    }
}

function Wait-NearCastProcessesExit {
    param(
        [DateTime]$Deadline,
        [int]$StableMilliseconds = 1000
    )

    $emptySince = $null
    do {
        $remaining = @(Get-NearCastProcessSnapshot)
        if ($remaining.Count -eq 0) {
            if ($null -eq $emptySince) {
                $emptySince = Get-Date
            }
            if (((Get-Date) - $emptySince).TotalMilliseconds -ge $StableMilliseconds) {
                return $true
            }
        } else {
            $emptySince = $null
        }
        Start-Sleep -Milliseconds 250
    } while ((Get-Date) -lt $Deadline)

    return (@(Get-NearCastProcessSnapshot).Count -eq 0)
}

function Stop-NearCastBeforeInstall {
    param([int]$TimeoutSeconds)

    $result = [ordered]@{
        attempted = $true
        skipped = $false
        found = $false
        killAttempted = $false
        killed = $false
        stillRunning = $false
        initialProcesses = @()
        killedProcessIds = @()
        remainingProcesses = @()
        errors = @()
    }

    if ($SkipCloseNearCast) {
        $result.attempted = $false
        $result.skipped = $true
        return $result
    }

    $initial = @(Get-NearCastProcessSnapshot)
    $result.initialProcesses = @($initial)
    if ($initial.Count -eq 0) {
        return $result
    }

    $result.found = $true
    Write-ProgressLine ("Killing running NearCast before install. processes={0}" -f $initial.Count)

    $forceDeadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do {
        $remaining = @(Get-NearCastProcessSnapshot)
        if ($remaining.Count -eq 0) {
            break
        }

        foreach ($snapshot in $remaining) {
            try {
                $result.killAttempted = $true
                Stop-Process -Id $snapshot.id -Force -ErrorAction Stop
                $result.killed = $true
                $result.killedProcessIds += $snapshot.id
            } catch {
                $result.errors += ("Stop-Process pid={0}: {1}" -f $snapshot.id, $_.Exception.Message)
            }
        }

        Start-Sleep -Milliseconds 500
    } while ((Get-Date) -lt $forceDeadline)

    Wait-NearCastProcessesExit -Deadline (Get-Date).AddSeconds(2) -StableMilliseconds 1000 | Out-Null
    $final = @(Get-NearCastProcessSnapshot)
    $result.remainingProcesses = @($final)
    $result.stillRunning = ($final.Count -gt 0)
    return $result
}

function Get-NearCastInstalledProducts {
    $registryPaths = @(
        "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*",
        "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*"
    )

    $products = foreach ($registryPath in $registryPaths) {
        $items = @(Get-ItemProperty -Path $registryPath -ErrorAction SilentlyContinue)
        foreach ($item in $items) {
            $displayName = [string]$item.DisplayName
            if ([string]::IsNullOrWhiteSpace($displayName) -or ($displayName -notlike "NearCast*" -and $displayName -notlike "NearHub Cast*")) {
                continue
            }

            $productCode = ""
            if ([string]$item.PSChildName -match '^\{[0-9A-Fa-f-]{36}\}$') {
                $productCode = [string]$item.PSChildName
            } elseif ([string]$item.UninstallString -match '\{[0-9A-Fa-f-]{36}\}') {
                $productCode = $matches[0]
            } elseif ([string]$item.QuietUninstallString -match '\{[0-9A-Fa-f-]{36}\}') {
                $productCode = $matches[0]
            }

            # MSI exposes only X.Y.Z. Prefer the installed executable's full
            # version when it belongs to the same logical product version.
            $installedVersion = [string]$item.DisplayVersion
            $installLocation = [string]$item.InstallLocation
            if ([string]::IsNullOrWhiteSpace($installLocation)) {
                $installLocation = Join-Path $env:ProgramFiles 'NearCast'
            }
            $installedExe = Join-Path $installLocation 'nearcast.exe'
            if (Test-Path -LiteralPath $installedExe -PathType Leaf) {
                $fileVersion = (Get-Item -LiteralPath $installedExe).VersionInfo.ProductVersion
                $logical = Normalize-Version $installedVersion
                $full = Normalize-Version $fileVersion
                if ($logical -match '^\d+\.\d+\.\d+$' -and $full -match ('^' + [regex]::Escape($logical) + '\.\d+$')) {
                    $installedVersion = $full
                }
            }
            [pscustomobject]@{
                displayName = $displayName
                displayVersion = $installedVersion
                publisher = [string]$item.Publisher
                installLocation = [string]$item.InstallLocation
                productCode = $productCode
                uninstallString = [string]$item.UninstallString
                quietUninstallString = [string]$item.QuietUninstallString
                registryKey = [string]$item.PSPath
            }
        }
    }

    return @(
        $products |
            Sort-Object -Property productCode, displayName, displayVersion -Unique |
            Sort-Object -Property `
                @{ Expression = { if ($_.displayName -eq "NearCast") { 0 } else { 1 } } },
                @{ Expression = {
                    $version = ConvertTo-VersionObject $_.displayVersion
                    if ($null -eq $version) { [System.Version]::new(0, 0, 0, 0) } else { $version }
                }; Descending = $true }
    )
}

function Invoke-PreInstallDowngradeUninstall {
    param(
        [string]$TargetVersion,
        [string]$InstallLogPath
    )

    $targetClean = Normalize-Version $TargetVersion
    $result = [ordered]@{
        attempted = $false
        needed = $false
        success = $true
        targetVersion = $targetClean
        skippedReason = ""
        installedProducts = @()
        uninstallAttempts = @()
        errors = @()
    }

    $targetVersionObject = ConvertTo-VersionObject $targetClean
    if ($null -eq $targetVersionObject) {
        $result.skippedReason = "TargetVersionUnavailable"
        return $result
    }

    $products = @(Get-NearCastInstalledProducts)
    $result.installedProducts = @($products)
    if ($products.Count -eq 0) {
        $result.skippedReason = "NoInstalledNearCast"
        return $result
    }

    $newerProducts = New-Object System.Collections.Generic.List[object]
    foreach ($product in $products) {
        $comparison = Compare-VersionValues -Left $product.displayVersion -Right $targetClean
        if ($null -ne $comparison -and $comparison -gt 0) {
            $newerProducts.Add($product)
        }
    }

    if ($newerProducts.Count -eq 0) {
        $result.skippedReason = "InstalledVersionNotNewer"
        return $result
    }

    $result.needed = $true
    $result.attempted = $true

    $logDirectory = Split-Path -Parent $InstallLogPath
    $baseName = [System.IO.Path]::GetFileNameWithoutExtension($InstallLogPath)
    foreach ($product in $newerProducts) {
        $safeVersion = Normalize-Version $product.displayVersion
        if ([string]::IsNullOrWhiteSpace($safeVersion)) {
            $safeVersion = "unknown"
        }
        $safeCode = if ([string]::IsNullOrWhiteSpace($product.productCode)) {
            "no-product-code"
        } else {
            ($product.productCode -replace '[{}]', '' -replace '[^0-9A-Za-z-]', '')
        }
        $uninstallLogPath = Join-Path $logDirectory ("{0}-downgrade-uninstall-{1}-{2}.log" -f $baseName, $safeVersion, $safeCode)
        $attempt = [ordered]@{
            displayName = $product.displayName
            installedVersion = $product.displayVersion
            targetVersion = $targetClean
            productCode = $product.productCode
            logPath = $uninstallLogPath
            exitCode = $null
            success = $false
            error = ""
        }

        if ([string]::IsNullOrWhiteSpace($product.productCode)) {
            $attempt.error = "Cannot find MSI product code for installed NearCast."
            $result.errors += $attempt.error
            $result.uninstallAttempts += $attempt
            $result.success = $false
            continue
        }

        Write-ProgressLine ("Installed NearCast {0} is newer than target {1}; uninstalling before downgrade." -f $product.displayVersion, $targetClean)
        Remove-Item -LiteralPath $uninstallLogPath -Force -ErrorAction SilentlyContinue
        $msiArgs = @("/x", $product.productCode, "/qn", "/norestart", "/L*V", $uninstallLogPath)
        try {
            $process = Start-Process -FilePath msiexec.exe -ArgumentList (Join-ProcessArguments $msiArgs) -Wait -PassThru -WindowStyle Hidden
            $attempt.exitCode = $process.ExitCode
            $attempt.success = ($process.ExitCode -eq 0 -or $process.ExitCode -eq 3010)
            if (-not $attempt.success) {
                $attempt.error = "msiexec uninstall failed with exit code $($process.ExitCode)."
                $result.errors += $attempt.error
                $result.success = $false
            }
        } catch {
            $attempt.error = $_.Exception.Message
            $result.errors += $attempt.error
            $result.success = $false
        }

        $result.uninstallAttempts += $attempt
    }

    return $result
}

function New-InstallResult {
    param(
        [string]$MsiPath,
        [string]$LogPath,
        [string]$ResultPath,
        [string]$InstallDirectory
    )

    return [ordered]@{
        success = $false
        reason = ""
        error = ""
        startedAtUtc = $script:StartedAtUtc
        finishedAtUtc = ""
        durationSeconds = $null
        isAdministrator = $script:IsAdmin
        elevatedRequested = [bool]$Elevate
        msiPath = $MsiPath
        logPath = $LogPath
        resultPath = $ResultPath
        installDir = $InstallDirectory
        preInstallClose = $null
        preInstallDowngrade = $null
        msiexecExitCode = $null
        nearCastInstalled = $false
        dependenciesReady = $(if ($script:PrerequisiteModuleAvailable) { $false } else { $null })
        dependencyCheckSkipped = $false
        prerequisiteMode = $script:PrerequisiteMode
        prerequisiteModuleAvailable = $script:PrerequisiteModuleAvailable
        compatibilityWarning = ''
        vcRuntime = $null
        bonjour = $null
        gstreamer = $null
        rebootRequired = $false
        logSummary = $null
        installedExe = $null
        validation = $null
    }
}

function Invoke-ElevatedSelf {
    param(
        $Result,
        [string]$MsiPath,
        [string]$Sha256Path,
        [string]$LogPath,
        [string]$ResultPath,
        [string]$ResolvedInstallDir
    )

    $scriptPath = $PSCommandPath
    if ([string]::IsNullOrWhiteSpace($scriptPath)) {
        throw "Cannot elevate because PSCommandPath is empty."
    }

    $scriptInvocation = @(
        "&",
        (ConvertTo-PowerShellSingleQuotedString $scriptPath),
        "-Source", (ConvertTo-PowerShellSingleQuotedString $Result.source),
        "-DownloadDir", (ConvertTo-PowerShellSingleQuotedString (Split-Path -Parent $MsiPath)),
        "-InstallDir", (ConvertTo-PowerShellSingleQuotedString $ResolvedInstallDir),
        "-GitHubRepo", (ConvertTo-PowerShellSingleQuotedString $GitHubRepo),
        "-MosapiEndpoint", (ConvertTo-PowerShellSingleQuotedString $MosapiEndpoint),
        "-MosapiProductId", [string]$MosapiProductId,
        "-MosapiProductSlug", (ConvertTo-PowerShellSingleQuotedString $MosapiProductSlug),
        "-ReleaseFilter", (ConvertTo-PowerShellSingleQuotedString $ReleaseFilter),
        "-CloseTimeoutSeconds", [string]$CloseTimeoutSeconds,
        "-PollSeconds", [string]$PollSeconds
    )
    if (-not [string]::IsNullOrWhiteSpace($Version)) {
        $scriptInvocation += @("-Version", (ConvertTo-PowerShellSingleQuotedString $Version))
    }
    if ($SkipCloseNearCast) {
        $scriptInvocation += "-SkipCloseNearCast"
    }
    if ($JsonOnly) {
        $scriptInvocation += "-JsonOnly"
    }
    if ($NoProgress) {
        $scriptInvocation += "-NoProgress"
    }
    if ($NoSystemProxy) {
        $scriptInvocation += "-NoSystemProxy"
    }

    $commands = @(
        '$ErrorActionPreference = ''Stop''',
        ('$env:NEARCAST_LATEST_INSTALL_RESOLVED = {0}' -f (ConvertTo-PowerShellSingleQuotedString "1")),
        ('$env:NEARCAST_LATEST_SOURCE = {0}' -f (ConvertTo-PowerShellSingleQuotedString $Result.source)),
        ('$env:NEARCAST_LATEST_VERSION = {0}' -f (ConvertTo-PowerShellSingleQuotedString $Result.version)),
        ('$env:NEARCAST_LATEST_UPDATE_ID = {0}' -f (ConvertTo-PowerShellSingleQuotedString $Result.updateId)),
        ('$env:NEARCAST_LATEST_MSI_PATH = {0}' -f (ConvertTo-PowerShellSingleQuotedString $MsiPath)),
        ('$env:NEARCAST_LATEST_SHA256_PATH = {0}' -f (ConvertTo-PowerShellSingleQuotedString $Sha256Path)),
        ('$env:NEARCAST_LATEST_LOG_PATH = {0}' -f (ConvertTo-PowerShellSingleQuotedString $LogPath)),
        ('$env:NEARCAST_LATEST_RESULT_PATH = {0}' -f (ConvertTo-PowerShellSingleQuotedString $ResultPath)),
        ('$env:NEARCAST_LATEST_DOWNLOAD_SKIPPED = {0}' -f (ConvertTo-PowerShellSingleQuotedString ([string][bool]$Result.downloadSkipped))),
        ($scriptInvocation -join " ")
    )
    $args = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", ($commands -join "; "))

    Write-ProgressLine "Requesting elevation through UAC..."
    try {
        $process = Start-Process -FilePath powershell.exe -ArgumentList (Join-ProcessArguments $args) -Verb RunAs -Wait -PassThru
    } catch {
        $installResult = New-InstallResult -MsiPath $MsiPath -LogPath $LogPath -ResultPath $ResultPath -InstallDirectory $ResolvedInstallDir
        $installResult.reason = "UserCancelledOrElevationFailed"
        $installResult.error = $_.Exception.Message
        $installResult.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        $Result.installResult = $installResult
        Complete-Result -Result $Result -Reason "UserCancelledOrElevationFailed" -ErrorMessage $_.Exception.Message -ExitCode 740
    }

    if (Test-Path -LiteralPath $ResultPath -PathType Leaf) {
        Get-Content -LiteralPath $ResultPath -Raw
    }
    exit $process.ExitCode
}

function Invoke-NearCastMsiInstall {
    param(
        $TopLevelResult,
        [string]$MsiPath,
        [string]$Sha256Path,
        [string]$LogPath,
        [string]$ResultPath,
        [string]$ResolvedInstallDir,
        [string]$ExpectedVersion
    )

    if ([string]::IsNullOrWhiteSpace($ExpectedVersion)) {
        $ExpectedVersion = Get-VersionFromMsiFileName -Path $MsiPath
    }

    if (-not $script:IsAdmin) {
        $installResult = New-InstallResult -MsiPath $MsiPath -LogPath $LogPath -ResultPath $ResultPath -InstallDirectory $ResolvedInstallDir
        if ($Elevate) {
            $TopLevelResult.installResult = $installResult
            Invoke-ElevatedSelf -Result $TopLevelResult -MsiPath $MsiPath -Sha256Path $Sha256Path -LogPath $LogPath -ResultPath $ResultPath -ResolvedInstallDir $ResolvedInstallDir
        }

        $installResult.reason = "ElevationRequired"
        $installResult.error = "NearCast MSI is per-machine and requires an elevated PowerShell session. Re-run as administrator or pass -Elevate for an interactive UAC prompt."
        $installResult.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        $TopLevelResult.installResult = $installResult
        Complete-Result -Result $TopLevelResult -Reason "ElevationRequired" -ErrorMessage $installResult.error -ExitCode 740
    }

    $installResult = New-InstallResult -MsiPath $MsiPath -LogPath $LogPath -ResultPath $ResultPath -InstallDirectory $ResolvedInstallDir
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogPath) | Out-Null
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $ResultPath) | Out-Null
    Remove-Item -LiteralPath $LogPath -Force -ErrorAction SilentlyContinue

    $preInstallClose = Stop-NearCastBeforeInstall -TimeoutSeconds $CloseTimeoutSeconds
    $installResult.preInstallClose = $preInstallClose
    if ($preInstallClose.stillRunning) {
        $installResult.reason = "NearCastStillRunning"
        $installResult.error = "nearcast.exe is still running after pre-install close attempts."
        $installResult.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        $installResult.durationSeconds = [Math]::Round(((Get-Date) - $script:Started).TotalSeconds, 3)
        return $installResult
    }

    $preInstallDowngrade = Invoke-PreInstallDowngradeUninstall -TargetVersion $ExpectedVersion -InstallLogPath $LogPath
    $installResult.preInstallDowngrade = $preInstallDowngrade
    if (-not $preInstallDowngrade.success) {
        $installResult.reason = "DowngradeUninstallFailed"
        $installResult.error = ($preInstallDowngrade.errors -join "; ")
        $installResult.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        $installResult.durationSeconds = [Math]::Round(((Get-Date) - $script:Started).TotalSeconds, 3)
        return $installResult
    }

    Write-ProgressLine "Starting NearCast MSI install."
    Write-ProgressLine "MSI: $MsiPath"
    Write-ProgressLine "Log: $LogPath"

    $msiArgs = @("/i", $MsiPath, "/qn", "/norestart", "/L*V", $LogPath)
    $msiProcess = Start-Process -FilePath msiexec.exe -ArgumentList (Join-ProcessArguments $msiArgs) -PassThru -WindowStyle Hidden
    $lastPhase = ""

    while (-not $msiProcess.HasExited) {
        Start-Sleep -Seconds $PollSeconds
        $phase = Get-LatestInstallerPhase -Path $LogPath
        if (-not [string]::IsNullOrWhiteSpace($phase) -and $phase -ne $lastPhase) {
            Write-ProgressLine $phase
            $lastPhase = $phase
        }
        try {
            $msiProcess.Refresh()
        } catch {
            break
        }
    }

    $msiProcess.WaitForExit()
    $exitCode = $msiProcess.ExitCode
    $logSummary = Get-LogSummary -Path $LogPath
    $exePath = Join-Path $ResolvedInstallDir "nearcast.exe"
    $installedExe = Get-ExecutableInfo -ExePath $exePath
    $validation = Test-VersionMatch -ExecutableInfo $installedExe -Expected $ExpectedVersion -MsiProductVersion $logSummary.productVersion
    $reason = Get-FailureReason -ExitCode $exitCode -LogSummary $logSummary -Validation $validation

    $installResult.msiexecExitCode = $exitCode
    $installResult.rebootRequired = ($exitCode -eq 3010)
    $installResult.logSummary = $logSummary
    $installResult.installedExe = $installedExe
    $installResult.validation = $validation
    $installResult.reason = $reason
    $msiSucceeded = ($exitCode -eq 0 -or $exitCode -eq 3010) -and $validation.versionMatched
    $installResult.nearCastInstalled = $msiSucceeded
    $installResult.success = $msiSucceeded

    if ($msiSucceeded -and $script:PrerequisiteModuleAvailable) {
        try {
            $prerequisites = Invoke-NearCastInstalledPrerequisites `
                -InstallDir $ResolvedInstallDir `
                -StatusCallback { param($Message) Write-ProgressLine $Message }
            $installResult.dependenciesReady = [bool]$prerequisites.dependenciesReady
            $installResult.vcRuntime = $prerequisites.vcRuntime
            $installResult.bonjour = $prerequisites.bonjour
            $installResult.gstreamer = $prerequisites.gstreamer
            $installResult.rebootRequired = [bool]($installResult.rebootRequired -or $prerequisites.rebootRequired)
            if (-not $prerequisites.success) {
                $installResult.success = $false
                $installResult.reason = 'NearCastInstalledDependencyFailed'
                $installResult.error = "NearCast is installed, but dependency installation or validation failed: $($prerequisites.reason). $($prerequisites.error)"
            }
        } catch {
            $installResult.success = $false
            $installResult.dependenciesReady = $false
            $installResult.reason = 'NearCastInstalledDependencyFailed'
            $installResult.error = "NearCast is installed, but dependency installation or validation failed: $($_.Exception.Message)"
        }
    } elseif ($msiSucceeded) {
        $installResult.dependenciesReady = $null
        $installResult.dependencyCheckSkipped = $true
        $installResult.compatibilityWarning = 'NearCast prerequisite module is unavailable; continuing the legacy install flow. NearCast will verify VC Runtime, Bonjour, and GStreamer at first startup.'
        Write-ProgressLine $installResult.compatibilityWarning
    }

    $finished = Get-Date
    $installResult.finishedAtUtc = $finished.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    $installResult.durationSeconds = [Math]::Round(($finished - $script:Started).TotalSeconds, 3)

    return $installResult
}

$script:QuietProgress = [bool]($JsonOnly -or $NoProgress)
$script:PreviousProgressPreference = $ProgressPreference
if ($script:QuietProgress) {
    $ProgressPreference = "SilentlyContinue"
}
$script:Started = Get-Date
$script:StartedAtUtc = $script:Started.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
$script:IsAdmin = Test-IsAdministrator

$result = New-BaseResult

try {
    $resolvedInstallDir = Resolve-FullPath $InstallDir
    $installResolvedPackage = ($env:NEARCAST_LATEST_INSTALL_RESOLVED -eq "1")

    if ($List) {
        $listResult = Get-MosapiUpdateVersions `
            -Endpoint $MosapiEndpoint `
            -Token $MosapiToken `
            -ProductId $MosapiProductId `
            -ProductSlug $MosapiProductSlug `
            -Limit $ListLimit `
            -ReleaseFilter $ReleaseFilter

        if ($JsonOnly) {
            Write-Output (ConvertTo-JsonText $listResult)
        } else {
            if ($listResult.versions.Count -eq 0) {
                Write-Host "No NearCast versions found."
            } else {
                $listResult.versions |
                    Select-Object version,state,type,updateId,msiName,hasSha256,publishedAt |
                    Format-Table -AutoSize
            }
        }
        exit 0
    }

    if ($installResolvedPackage) {
        $msiPath = Resolve-FullPath $env:NEARCAST_LATEST_MSI_PATH
        $sha256Path = Resolve-FullPath $env:NEARCAST_LATEST_SHA256_PATH
        $logPath = Resolve-FullPath $env:NEARCAST_LATEST_LOG_PATH
        $resultPath = Resolve-FullPath $env:NEARCAST_LATEST_RESULT_PATH
        $versionForFiles = Normalize-Version $env:NEARCAST_LATEST_VERSION

        $result.source = [string]$env:NEARCAST_LATEST_SOURCE
        $result.version = $versionForFiles
        $result.updateId = [string]$env:NEARCAST_LATEST_UPDATE_ID
        $result.msiPath = $msiPath
        $result.logPath = $logPath
        $result.resultPath = $resultPath
        $result.downloadSkipped = ([string]$env:NEARCAST_LATEST_DOWNLOAD_SKIPPED -eq "True")
        $result.download = [ordered]@{
            msiUrl = ""
            sha256Url = ""
            sha256Path = $sha256Path
            forceDownload = $false
            reusedResolvedPackage = $true
        }

        Write-ProgressLine "Using resolved NearCast MSI from non-elevated process: $msiPath"
    } else {
        $resolvedDownloadDir = Resolve-FullPath $DownloadDir
        New-Item -ItemType Directory -Force -Path $resolvedDownloadDir | Out-Null

        $package = Resolve-LatestPackage `
            -RequestedSource $Source `
            -Repository $GitHubRepo `
            -Token $MosapiToken `
            -Endpoint $MosapiEndpoint `
            -ProductId $MosapiProductId `
            -ProductSlug $MosapiProductSlug `
            -Version $Version `
            -UpdateId $UpdateId `
            -ReleaseFilter $ReleaseFilter

        Write-ProgressLine ("Latest NearCast version resolved: {0} ({1})" -f $package.version, $package.source)
        Write-ProgressLine "Download URL: $($package.msiUrl)"

        $downloadHeaders = @{}
        $download = Save-PackageFiles -Package $package -Directory $resolvedDownloadDir -Headers $downloadHeaders -Force:$ForceDownload -MatchPublishedHash:([bool]$UpdateId)
        $msiPath = Resolve-FullPath $download.msiPath
        $sha256Path = Resolve-FullPath $download.sha256Path
        $versionForFiles = Normalize-Version $package.version
        if ([string]::IsNullOrWhiteSpace($versionForFiles) -and [System.IO.Path]::GetFileName($msiPath) -match '^NearCast-(.+)-windows-x64\.msi$') {
            $versionForFiles = Normalize-Version $matches[1]
        }
        if ([string]::IsNullOrWhiteSpace($versionForFiles)) {
            $versionForFiles = Get-Date -Format "yyyyMMdd-HHmmss"
        }

        $logPath = Resolve-FullPath (Join-Path $resolvedDownloadDir "nearcast-install-$versionForFiles.log")
        if ([string]::IsNullOrWhiteSpace($ResultPath)) {
            $resultPath = Resolve-FullPath (Join-Path $resolvedDownloadDir "nearcast-install-$versionForFiles.result.json")
        } else {
            $resultPath = Resolve-FullPath $ResultPath
        }

        $result.source = [string]$package.source
        $result.version = $versionForFiles
        $result.updateId = [string]$package.updateId
        $result.msiPath = $msiPath
        $result.logPath = $logPath
        $result.resultPath = $resultPath
        $result.downloadSkipped = [bool]$download.downloadSkipped
        $result.download = [ordered]@{
            msiUrl = [string]$package.msiUrl
            sha256Url = [string]$package.sha256Url
            sha256Path = $sha256Path
            forceDownload = [bool]$ForceDownload
            reusedResolvedPackage = $false
        }
    }

    Write-ProgressLine "Validating SHA256..."
    $sha = Test-MsiSha256 -MsiPath $msiPath -Sha256Path $sha256Path
    $result.sha256Matched = [bool]$sha.matched
    $result.download.sha256Expected = $sha.expected
    $result.download.sha256Actual = $sha.actual

    if (-not $sha.matched) {
        Complete-Result -Result $result -Reason "Sha256Mismatch" -ErrorMessage "Downloaded MSI SHA256 does not match $sha256Path." -ExitCode 4
    }
    Write-ProgressLine "SHA256 validation passed."
    Write-GuiProgressEvent -Type 'download-ready' -Data @{
        path = $msiPath
        reused = [bool]$result.downloadSkipped
    }

    if ($DownloadOnly) {
        $result.success = $true
        $result.reason = "Downloaded"
        $result.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        $result.durationSeconds = [Math]::Round(((Get-Date) - $script:Started).TotalSeconds, 3)
        Write-ProgressLine "NearCast MSI download completed successfully."
        Save-Result $result
        exit 0
    }

    $install = Invoke-NearCastMsiInstall `
        -TopLevelResult $result `
        -MsiPath $msiPath `
        -Sha256Path $sha256Path `
        -LogPath $logPath `
        -ResultPath $resultPath `
        -ResolvedInstallDir $resolvedInstallDir `
        -ExpectedVersion $versionForFiles

    $result.installResult = $install
    $result.success = [bool]$install.success
    $result.reason = [string]$install.reason
    $result.error = [string]$install.error
    $result.nearCastInstalled = [bool]$install.nearCastInstalled
    $result.dependenciesReady = $install.dependenciesReady
    $result.dependencyCheckSkipped = [bool]$install.dependencyCheckSkipped
    $result.prerequisiteMode = [string]$install.prerequisiteMode
    $result.prerequisiteModuleAvailable = [bool]$install.prerequisiteModuleAvailable
    $result.compatibilityWarning = [string]$install.compatibilityWarning
    $result.vcRuntime = $install.vcRuntime
    $result.bonjour = $install.bonjour
    $result.gstreamer = $install.gstreamer
    $result.rebootRequired = [bool]$install.rebootRequired
    $result.finishedAtUtc = $install.finishedAtUtc
    $result.durationSeconds = [Math]::Round(((Get-Date) - $script:Started).TotalSeconds, 3)

    if ($result.success) {
        Write-ProgressLine "NearCast install completed successfully."
        Save-Result $result
        exit 0
    }

    Write-ProgressLine ("NearCast install failed: {0}" -f $result.reason)
    Save-Result $result
    if ($install.reason -eq "NearCastStillRunning") {
        exit 5
    }
    if ($install.reason -eq "DowngradeUninstallFailed") {
        exit 6
    }
    if ($install.msiexecExitCode -eq 0 -or $install.msiexecExitCode -eq 3010) {
        exit 2
    }
    if ($null -eq $install.msiexecExitCode) {
        exit 1
    }
    exit $install.msiexecExitCode
} catch {
    Complete-Result -Result $result -Reason "UnhandledError" -ErrorMessage $_.Exception.Message -ExitCode 1
}
