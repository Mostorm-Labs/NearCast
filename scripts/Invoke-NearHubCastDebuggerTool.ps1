[CmdletBinding()]
param([Parameter(Mandatory)][string]$RequestPath)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
. (Join-Path $PSScriptRoot 'Read-NearCastLaunchConfiguration.ps1')

function Write-ToolProgress([string]$Message) {
    [Console]::Error.WriteLine('__NEARCAST_PROGRESS__'+(@{type='status';message=$Message} | ConvertTo-Json -Compress))
}

function Invoke-ToolScript([string]$Name, [hashtable]$Parameters, [switch]$Json) {
    $path = Join-Path $PSScriptRoot $Name
    $global:LASTEXITCODE = 0
    $lines = @(& $path @Parameters 3>&1 6>&1)
    $success = $LASTEXITCODE -eq 0
    $output = ($lines | Out-String -Width 220).Trim()
    $data = $null
    if ($Json) {
        $payload = ($lines | Where-Object { $_ -is [string] }) -join "`n"
        if ($payload) {
            try { $data = $payload | ConvertFrom-Json -ErrorAction Stop }
            catch {
                if ($success) { throw "$Name returned an invalid JSON result." }
            }
        } elseif ($success) {
            throw "$Name did not return a result."
        }
    }
    [pscustomobject]@{ok=$success;output=$output;result=$data}
}

function Complete-Tool($Engine, [string]$Message, [hashtable]$Data = @{}) {
    if (!$Data.ContainsKey('message')) { $Data.message = $Message }
    if ($null -ne $Engine.result) { $Data.result = $Engine.result }
    $problem = ''
    if (!$Engine.ok) {
        $problem = [string]$Engine.result.error
        if (!$problem) { $problem = [string]$Engine.result.failureReason }
        if (!$problem) { $problem = $Message + ' failed.' }
    }
    @{ok=$Engine.ok;data=$Data;error=$problem;output=if ($null -eq $Engine.result) {$Engine.output} else {''}}
}

function Initialize-LaunchContracts {
    if ('NearCast.Tools.VersionedLaunch' -as [type]) { return }
    Add-Type -Path @((Join-Path $PSScriptRoot 'NearCast-VersionedLaunch.cs'), (Join-Path $PSScriptRoot 'NearCast-LaunchOptions.cs')) `
        -ReferencedAssemblies @('System.dll','System.Core.dll','System.Web.Extensions.dll','System.IO.Compression.dll','System.IO.Compression.FileSystem.dll')
}

function Full-ToolPath([string]$Path) {
    if (![IO.Path]::IsPathRooted($Path) -or $Path.IndexOfAny([char[]]@([char]0,[char]10,[char]13)) -ge 0) {
        throw 'Choose an absolute Windows path.'
    }
    [IO.Path]::GetFullPath($Path)
}

function Get-DefaultInstallDirectory {
    $programFiles = if ($env:ProgramW6432) { $env:ProgramW6432 } else { $env:ProgramFiles }
    Join-Path $programFiles 'NearCast'
}

function Get-ReceiverTarget([string]$Path) {
    if (!$Path) { $Path = Get-DefaultInstallDirectory }
    $full = Full-ToolPath $Path
    if ([IO.Path]::GetExtension($full) -ieq '.exe' -and ![IO.Directory]::Exists($full)) {
        if ([IO.Path]::GetFileName($full) -ine 'nearcast.exe') { throw 'Choose nearcast.exe or its installation folder.' }
        return @{root=[IO.Path]::GetDirectoryName($full);exe=$full}
    }
    @{root=$full;exe=(Join-Path $full 'nearcast.exe')}
}

function Get-RunningReceivers {
    foreach ($process in @(Get-Process -Name nearcast -ErrorAction SilentlyContinue)) {
        try {
            $path = ''
            $version = ''
            try {
                $path = $process.Path
                if ($path) {
                    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
                    $version = if ($info.ProductVersion) { $info.ProductVersion } else { $info.FileVersion }
                }
            } catch { }
            [ordered]@{pid=$process.Id;path=$path;version=$version}
        } finally { $process.Dispose() }
    }
}

function Get-LocalToolFacts($Target, [switch]$IncludeOptions) {
    Initialize-LaunchContracts
    $facts = @{version='';receiverOwnsSettings=$false;receiverOwnsControlEndpoint=$false;running=@(Get-RunningReceivers)}
    if ([IO.File]::Exists($Target.exe)) {
        $facts.version = [NearCast.Tools.VersionedLaunch]::InstalledVersionFromReceipt($Target.root,$Target.exe)
        if ($facts.version) {
            $receipt = Get-Content -LiteralPath (Join-Path $Target.root 'nearcast-launch-package.json') -Raw -Encoding UTF8 | ConvertFrom-Json
            $facts.receiverOwnsSettings = $receipt.settingsOwner -ceq 'receiver'
            $facts.receiverOwnsControlEndpoint = $facts.receiverOwnsSettings -and $receipt.controlEndpointOwner -ceq 'receiver'
        } else {
            $versionFile = Join-Path $Target.root 'VERSION.txt'
            if ([IO.File]::Exists($versionFile)) {
                $contents = [IO.File]::ReadAllText($versionFile).Trim()
                if ($contents -match '(?im)^version\s*=\s*(.+?)\s*$') { $facts.version = $Matches[1] }
                elseif ($contents -match '^v?\d+\.\d+\.\d+(?:\.\d+)?$') { $facts.version = $contents }
            }
            if (!$facts.version) {
                $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Target.exe)
                $facts.version = if ($info.ProductVersion) { $info.ProductVersion } else { $info.FileVersion }
            }
        }
    }
    if ($IncludeOptions) {
        $options = [NearCast.Tools.LaunchOptions]::Load()
        $facts.options = $options | Select-Object -Property * -ExcludeProperty SettingsFile,PreferencePath
    }
    if ($facts.receiverOwnsControlEndpoint) {
        try { $facts.launchConfiguration = Read-NearCastLaunchConfiguration $Target.exe }
        catch { $facts.launchConfigurationError = $_.Exception.Message }
    }
    $facts
}

function Choose-ToolPath([bool]$Exe, [string]$Initial) {
    Add-Type -AssemblyName System.Windows.Forms
    if ($Exe) {
        $dialog = [Windows.Forms.OpenFileDialog]::new()
        $dialog.Title = 'Select the NearHub Cast receiver'
        $dialog.Filter = 'NearHub Cast receiver (nearcast.exe)|nearcast.exe'
        $dialog.FileName = 'nearcast.exe'
        if ([IO.Directory]::Exists($Initial)) { $dialog.InitialDirectory = $Initial }
    } else {
        $dialog = [Windows.Forms.FolderBrowserDialog]::new()
        $dialog.Description = 'Select the download and report folder'
        if ([IO.Directory]::Exists($Initial)) { $dialog.SelectedPath = $Initial }
    }
    try {
        if ($dialog.ShowDialog() -eq [Windows.Forms.DialogResult]::OK) {
            if ($Exe) { return $dialog.FileName }
            return $dialog.SelectedPath
        }
    } finally { $dialog.Dispose() }
}

function Open-ToolDirectory([string]$Path) {
    if (![IO.Directory]::Exists($Path)) { throw 'The selected folder does not exist.' }
    Start-Process -FilePath (Join-Path $env:SystemRoot 'explorer.exe') -ArgumentList ('"'+$Path+'"') -WindowStyle Normal
}

function Get-OnlineToolOptions {
    $channel = [string]$script:Request.channel
    if ($channel -cnotin @('all','release','alpha','beta')) { throw 'Choose a valid release channel.' }
    $version = if ($script:Request.action -cne 'queryVersions') { [string]$script:Request.version }
    if ($version -and $version -notmatch '^v?\d{1,6}(?:\.\d{1,6}){2,3}$') { throw 'Enter a three- or four-part release version.' }
    $shared = @{ReleaseFilter=$channel;JsonOnly=$true;NoProgress=$true;NoSystemProxy=$script:Request.useSystemProxy -eq $false}
    if ($version) {
        $shared.Version = $version
        $id = [string]$script:Request.updateId
        if ($id) {
            if ($id.Length -gt 128 -or $id -match '[\x00-\x1f\x7f]') { throw 'Invalid release ID.' }
            $shared.UpdateId = $id
        }
    }
    $shared
}

function Test-LocalReleaseFile([string]$Directory, [string]$Name) {
    if (!$Name -or $Name.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0) { return $false }
    [IO.File]::Exists((Join-Path $Directory $Name))
}

function Invoke-ReceiverStart($Target) {
    $facts = Get-LocalToolFacts $Target
    if (![IO.File]::Exists($Target.exe) -or !$facts.version) { throw 'Choose an installed NearHub Cast receiver with version information.' }
    if (@($facts.running).Count) { throw 'Stop the running NearHub Cast receiver before starting another instance.' }
    $existingCache = Join-Path $env:LOCALAPPDATA 'NearCastToolsManager/version-tools'
    $cache = if ([IO.Directory]::Exists($existingCache)) { $existingCache } else { Join-Path $env:LOCALAPPDATA 'NearHubCastDebugger/version-tools' }
    Write-ToolProgress 'Checking the version-matched launch files.'
    $bundle = [NearCast.Tools.VersionedLaunch]::Resolve($Target.root, $facts.version, $Target.exe, $cache, [Func[string,string,string]]{
        param($version,$directory)
        Write-ToolProgress "Downloading verified launch tools for $version."
        $download = Invoke-ToolScript 'Download-NearCastScriptTools.ps1' @{
            Version=$version;DownloadDir=$directory;ReleaseFilter='all';JsonOnly=$true;NoProgress=$true;NoSystemProxy=$script:Request.useSystemProxy -eq $false
        } -Json
        if (!$download.ok -or [NearCast.Tools.VersionedLaunch]::NormalizeVersion($download.result.version) -cne $version) {
            throw 'Could not obtain verified launch tools for the installed version.'
        }
        $download.result.zipPath
    })
    $options = [NearCast.Tools.LaunchOptions]::FromJson(($script:Request.options | ConvertTo-Json -Compress))
    $savedEndpoint = $bundle.ReceiverOwnsControlEndpoint -and $script:Request.overrideControlEndpoint -ne $true
    $arguments = $options.Arguments([string]$script:Request.extra,$bundle.ReceiverOwnsSettings,$savedEndpoint)
    $warning = ''
    if (!$bundle.Declared) { $arguments = [NearCast.Tools.VersionedLaunch]::AdaptHistorical($arguments,[ref]$warning) }
    $env:NEARCAST_GUI_USER_ARGS_FILE = Join-Path $PSScriptRoot 'launch-arguments.txt'
    $env:NEARCAST_GUI_TARGET_PATH = $Target.exe
    $env:NEARCAST_GUI_ARGS_UTF8 = '1'
    $env:NEARCAST_LAUNCH_RESULT_PATH = Join-Path $PSScriptRoot 'launch-result.json'
    [IO.File]::WriteAllLines($env:NEARCAST_GUI_USER_ARGS_FILE,$arguments,[Text.UTF8Encoding]::new($false))
    Write-ToolProgress 'Starting NearHub Cast with its matching launcher.'
    $global:LASTEXITCODE = 0
    if ($bundle.Declared) {
        $runner = Join-Path $bundle.Root 'Run-NearCast.ps1'
        $output = @(& $runner '-r' 3>&1 6>&1)
    } else {
        $env:NEARCAST_DEBUGGER_BATCH = Join-Path $bundle.Root 'Run-NearCast.bat'
        $output = @(& (Join-Path $env:SystemRoot 'System32/cmd.exe') /d /s /c '""%NEARCAST_DEBUGGER_BATCH%" -r"')
    }
    $ok = $LASTEXITCODE -eq 0
    $report = if ([IO.File]::Exists($env:NEARCAST_LAUNCH_RESULT_PATH)) {
        Get-Content -LiteralPath $env:NEARCAST_LAUNCH_RESULT_PATH -Raw -Encoding UTF8 | ConvertFrom-Json
    }
    $state = Get-LocalToolFacts $Target
    if ($bundle.ReceiverOwnsSettings) { $ok = $ok -and $report.status -ceq 'controlReady' }
    elseif (!$bundle.Declared) { $ok = $ok -and @($state.running | Where-Object {$_.path -ieq $Target.exe}).Count -gt 0 }
    $engine = [pscustomobject]@{ok=$ok;output=(($output | Out-String).Trim());result=$report}
    Complete-Tool $engine 'Receiver startup' @{
        local=$state
        message=('Receiver started. ' + $warning).Trim()
        launcher=$bundle.Root
    }
}

function Invoke-DebuggerTool {
    $action = [string]$script:Request.action
    $targetText = [string]$script:Request.target
    $directoryText = [string]$script:Request.directory
    $directory = if ($directoryText) { Full-ToolPath $directoryText } else { Join-Path $env:USERPROFILE 'Downloads/NearHub Cast' }
    $target = Get-ReceiverTarget $targetText
    switch -CaseSensitive ($action) {
        'inspect' {
            return @{ok=$true;data=@{target=if(!$targetText){$target.root};directory=if(!$directoryText){$directory};local=(Get-LocalToolFacts $target -IncludeOptions);message='Local receiver status refreshed.'}}
        }
        'pickReceiver' {
            $chosen = Choose-ToolPath $true $target.root
            if (!$chosen) { return @{ok=$true;data=@{message='Selection canceled.'}} }
            $selected = Get-ReceiverTarget $chosen
            return @{ok=$true;data=@{target=$selected.exe;local=(Get-LocalToolFacts $selected);message='Receiver location selected.'}}
        }
        'pickDownload' {
            $chosen = Choose-ToolPath $false $directory
            return @{ok=$true;data=@{directory=$chosen;message=if($chosen){'Download folder selected.'}else{'Selection canceled.'}}}
        }
        'openReceiver' { Open-ToolDirectory $target.root; return @{ok=$true;data=@{message='Opened receiver folder.'}} }
        'openDownload' { Open-ToolDirectory $directory; return @{ok=$true;data=@{message='Opened download folder.'}} }
        'saveOptions' {
            Initialize-LaunchContracts
            $options = [NearCast.Tools.LaunchOptions]::FromJson(($script:Request.options | ConvertTo-Json -Compress))
            $options.Save()
            return @{ok=$true;data=@{message='Tool options saved.'}}
        }
        'planLaunch' {
            $facts = Get-LocalToolFacts $target
            $options = [NearCast.Tools.LaunchOptions]::FromJson(($script:Request.options | ConvertTo-Json -Compress))
            $savedEndpoint = $facts.receiverOwnsControlEndpoint -and $script:Request.overrideControlEndpoint -ne $true
            $output = $options.CommandLine([string]$script:Request.extra,$facts.receiverOwnsSettings,$savedEndpoint)
            return @{ok=$true;output=$output;data=@{message='Launch arguments verified.'}}
        }
        'run' { return Invoke-ReceiverStart $target }
        'stop' {
            $stop = Invoke-ToolScript 'Stop-NearCast.ps1' @{}
            return Complete-Tool $stop 'Stop receiver' @{local=(Get-LocalToolFacts $target)}
        }
        'queryVersions' {
            $parameters = Get-OnlineToolOptions
            $parameters.List = $true
            $parameters.ListLimit = [int]$script:Request.listLimit
            $result = Invoke-ToolScript 'Download-NearCastScriptTools.ps1' $parameters -Json
            if (!$result.ok) { return Complete-Tool $result 'Version query' }
            $versions = @($result.result.versions | Select-Object version,state,type,updateId,publishedAt,msiName,msiSha256Name,hasMsiSha256,zipName,sha256Name,hasSha256,
                @{Name='msiOnDisk';Expression={ Test-LocalReleaseFile $directory $_.msiName }},
                @{Name='zipOnDisk';Expression={ Test-LocalReleaseFile $directory $_.zipName }})
            return @{ok=$true;data=@{versions=$versions;catalogDirectory=$directory;directory=$directory;message='Version query completed.'}}
        }
        'downloadTools' {
            $parameters = Get-OnlineToolOptions
            $parameters.DownloadDir = $directory
            if (!$parameters.Version) { $parameters.Latest = $true }
            $parameters.Force = $script:Request.force -eq $true
            return Complete-Tool (Invoke-ToolScript 'Download-NearCastScriptTools.ps1' $parameters -Json) 'Script tools downloaded'
        }
        'downloadNearCastTools' {
            $version = ([string]$script:Request.version).Trim()
            if ($version -notmatch '^v?\d{1,6}(?:\.\d{1,6}){3}$') { throw 'Choose an exact four-part version for NearCast Tools.' }
            $parameters = @{
                GitHubTools=$true; Version=$version; DownloadDir=$directory; Force=$script:Request.force -eq $true
                JsonOnly=$true; NoProgress=$true; NoSystemProxy=$script:Request.useSystemProxy -eq $false
            }
            Write-ToolProgress 'Downloading and verifying NearCast Tools from GitHub'
            return Complete-Tool (Invoke-ToolScript 'Download-NearCastScriptTools.ps1' $parameters -Json) 'NearCast Tools downloaded'
        }
        { $_ -cin @('downloadMsi','install','installAndRun') } {
            $parameters = Get-OnlineToolOptions
            $parameters.Source = 'Mosapi'
            $parameters.DownloadDir = $directory
            $parameters.InstallDir = $target.root
            $parameters.ForceDownload = $script:Request.force -eq $true
            $parameters.DownloadOnly = $action -ceq 'downloadMsi'
            $parameters.Elevate = !$parameters.DownloadOnly
            $parameters.ProgressEvents = $true
            $install = Invoke-ToolScript 'Install-LatestNearCast.ps1' $parameters -Json
            if ($action -ceq 'installAndRun' -and $install.ok) {
                try {
                    $start = Invoke-ReceiverStart $target
                } catch {
                    return @{
                        ok=$false;error="MSI installed. Receiver startup failed. $($_.Exception.Message)"
                        data=@{local=(Get-LocalToolFacts $target);result=@{installation=$install.result}}
                    }
                }
                $start.data.result = @{installation=$install.result;startup=$start.data.result}
                return $start
            }
            if ($parameters.DownloadOnly) { return Complete-Tool $install 'MSI download' }
            return Complete-Tool $install 'MSI installation' @{local=(Get-LocalToolFacts $target)}
        }
        { $_ -cin @('feedbackArchive','feedbackUpload') } {
            $zipOnly = $action -ceq 'feedbackArchive'
            $parameters = @{InstallDir=$target.root;Email=[string]$script:Request.email;Message=[string]$script:Request.message;JsonOnly=$true;NoProgress=$true;DryRun=$zipOnly}
            if ($zipOnly -or $script:Request.keepArchive -eq $true) {
                $null = [IO.Directory]::CreateDirectory($directory)
                $suffix = ([guid]::NewGuid().ToString('N')).Substring(0,8)
                $parameters.OutputZip = Join-Path $directory ("nearcast-diagnostic-$(Get-Date -Format 'yyyyMMdd-HHmmss')-$suffix.zip")
            }
            $feedback = Invoke-ToolScript 'Upload-NearCastLogs.ps1' $parameters -Json
            if ($feedback.result) { $feedback.result.PSObject.Properties.Remove('feedbackResponse') }
            if ($zipOnly) { return Complete-Tool $feedback 'Diagnostic ZIP saved' }
            return Complete-Tool $feedback 'Feedback submitted'
        }
        { $_ -cin @('gstRegistry','gstCodecs') } {
            $parameters = @{InstallDir=$target.root;Json=$true;NoSmokeTest=$action -ceq 'gstRegistry'}
            return Complete-Tool (Invoke-ToolScript 'Check-NearCastGStreamer.ps1' $parameters -Json) 'GStreamer check'
        }
        { $_ -cin @('gstD3d11','gstRepair') } {
            $operation = if ($action -ceq 'gstD3d11') { 'D3D11' } else { 'Repair' }
            return Complete-Tool (Invoke-ToolScript 'Invoke-NearCastGStreamerMaintenance.ps1' @{Operation=$operation;InstallDir=$target.root} -Json) 'GStreamer maintenance'
        }
        default { throw 'Unknown local tool operation.' }
    }
}

try {
    $script:Request = Get-Content -LiteralPath $RequestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $response = Invoke-DebuggerTool
} catch {
    $response = @{ok=$false;error=$_.Exception.Message}
}
[Console]::Out.WriteLine(($response | ConvertTo-Json -Depth 18 -Compress))
