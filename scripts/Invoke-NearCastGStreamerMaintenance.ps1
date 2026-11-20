[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('D3D11','Repair')][string]$Operation,
    [Parameter(Mandatory)][string]$InstallDir
)

$ErrorActionPreference = 'Stop'

function Get-D3D11Facts {
    $check = & (Join-Path $PSScriptRoot 'Check-NearCastGStreamer.ps1') -InstallDir $InstallDir -NoSmokeTest -Json | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0) { throw $check.error }
    $root = $check.gstreamerRoot
    $plugin = Join-Path $root 'lib/gstreamer-1.0/gstd3d11.dll'
    $registry = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-debugger-d3d11-' + [guid]::NewGuid().ToString('N') + '.bin')
    $inspect = [Diagnostics.ProcessStartInfo]::new($check.gstInspect,'d3d11')
    $inspect.UseShellExecute = $false
    $inspect.CreateNoWindow = $true
    $inspect.RedirectStandardOutput = $true
    $inspect.RedirectStandardError = $true
    $inspect.EnvironmentVariables['PATH'] = (Join-Path $root 'bin') + ';' + $env:PATH
    $inspect.EnvironmentVariables['GST_PLUGIN_SYSTEM_PATH_1_0'] = Join-Path $root 'lib/gstreamer-1.0'
    $inspect.EnvironmentVariables['GST_PLUGIN_PATH_1_0'] = ''
    $inspect.EnvironmentVariables['GST_REGISTRY_1_0'] = $registry
    try {
        $process = [Diagnostics.Process]::Start($inspect)
        try {
            $stdout = $process.StandardOutput.ReadToEndAsync()
            $stderr = $process.StandardError.ReadToEndAsync()
            if (!$process.WaitForExit(30000)) {
                $process.Kill()
                throw 'D3D11 plugin inspection exceeded 30 seconds.'
            }
            $output = ($stdout.GetAwaiter().GetResult() + $stderr.GetAwaiter().GetResult()).Trim()
            $code = $process.ExitCode
        } finally { $process.Dispose() }
    } finally {
        if ([IO.File]::Exists($registry)) { [IO.File]::Delete($registry) }
    }
    $display = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | Select-Object Name,Status,DriverVersion,DriverDate)
    $pnp = @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue | Select-Object Status,FriendlyName,InstanceId)
    @{
        gstreamerRoot=$root; version=$check.version; scannerPresent=$check.scannerPresent
        plugin=$plugin; pluginPresent=[IO.File]::Exists($plugin); inspectorExitCode=$code; features=$output
        displayAdapters=$display; pnpDevices=$pnp
    }
}

function Get-RegistryFiles([IO.DirectoryInfo]$Root) {
    if (!$Root.Exists -or ($Root.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return }
    $pending = [Collections.Generic.Stack[IO.DirectoryInfo]]::new()
    $pending.Push($Root)
    while ($pending.Count) {
        foreach ($item in $pending.Pop().EnumerateFileSystemInfos()) {
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
            if ($item -is [IO.DirectoryInfo]) { $pending.Push($item) }
            elseif ($item.Name -like 'registry*.bin') { $item.FullName }
        }
    }
}

function Repair-GStreamerRegistry {
    if (Get-Process -Name nearcast -ErrorAction SilentlyContinue) {
        throw 'Stop NearHub Cast before repairing the GStreamer plugin cache.'
    }
    $roots = @(
        (Join-Path $env:LOCALAPPDATA 'gstreamer-1.0')
        (Join-Path $env:USERPROFILE '.cache/gstreamer-1.0')
        (Join-Path $env:LOCALAPPDATA 'nearcast/gstreamer-registry')
    )
    $temp = [IO.Path]::GetTempPath()
    $files = @(
        foreach ($root in $roots) { Get-RegistryFiles ([IO.DirectoryInfo]::new($root)) }
        foreach ($name in 'nearcast-gst-check.bin','nearcast-run-d3d11-registry.bin') {
            $path = Join-Path $temp $name
            if ([IO.File]::Exists($path) -and !([IO.File]::GetAttributes($path) -band [IO.FileAttributes]::ReparsePoint)) { $path }
        }
    ) | Sort-Object -Unique
    if (!$files) { return @{count=0;message='No GStreamer registry files were found.'} }
    $backup = Join-Path $temp ('gstreamer-registry-backup-' + [guid]::NewGuid().ToString('N'))
    $null = [IO.Directory]::CreateDirectory($backup)
    $index = 0
    $manifest = @(foreach ($file in $files) {
        @{original=$file;backup=(Join-Path $backup ('registry-{0:D4}.bin' -f $index))}
        $index++
    })
    [IO.File]::WriteAllText((Join-Path $backup 'manifest.json'), (ConvertTo-Json -InputObject $manifest), [Text.UTF8Encoding]::new($false))
    try {
        foreach ($entry in $manifest) { [IO.File]::Move($entry.original,$entry.backup) }
    } catch {
        throw "Cache repair did not finish. Backups and manifest are at $backup. $($_.Exception.Message)"
    }
    @{count=$manifest.Count;backupDirectory=$backup;message='GStreamer will rebuild its plugin registry on next start.'}
}

try {
    $result = if ($Operation -ceq 'D3D11') { Get-D3D11Facts } else { Repair-GStreamerRegistry }
    $result | ConvertTo-Json -Depth 8
    exit 0
} catch {
    @{error=$_.Exception.Message} | ConvertTo-Json -Compress
    exit 1
}
