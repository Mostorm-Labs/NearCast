# Public distribution policy shared by dependency creation, restore and packaging.
$script:UnifiedAudioSha256 = '2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B'
$script:UnifiedWebCastFactories = @('d3d11compositor','audiomixer','appsink','webrtcbin','nicesrc','nicesink','dtlsdec','dtlsenc','dtlssrtpdec','dtlssrtpenc','srtpdec','srtpenc','sctpdec','sctpenc','rtph264depay','rtpopusdepay','opusdec','rtpbin','rtpsession')
function Assert-UnifiedAudioDependency {
    param([Parameter(Mandatory)][string]$GStreamerRoot)
    $dll = Join-Path $GStreamerRoot 'bin/gstaudio-1.0-0.dll'
    if (!(Test-Path $dll -PathType Leaf) -or (Get-FileHash $dll -Algorithm SHA256).Hash -ne $script:UnifiedAudioSha256) {
        throw 'Unified distribution requires the verified GStreamer 1.28.4 forward-audio patch; refusing an original or unknown DLL.'
    }
    $pc = Join-Path $GStreamerRoot 'lib/pkgconfig/gstreamer-1.0.pc'
    if ((Test-Path $pc) -and (Get-Content $pc -Raw) -notmatch '(?m)^Version:\s*1\.28\.4\s*$') { throw 'Unified dependency SDK must be GStreamer 1.28.4' }
}
function Assert-UnifiedDependencyFactories {
    param([Parameter(Mandatory)][string]$GStreamerRoot)
    $saved = @{}
    foreach ($key in @('PATH','GST_PLUGIN_PATH_1_0','GST_PLUGIN_SYSTEM_PATH_1_0','GST_PLUGIN_SCANNER','GST_REGISTRY','GST_REGISTRY_1_0')) {
        $saved[$key] = [Environment]::GetEnvironmentVariable($key,'Process')
    }
    $registry = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-deps-' + [guid]::NewGuid().ToString('N') + '.bin')
    try {
        $env:PATH = (Join-Path $GStreamerRoot 'bin') + ';' + $env:PATH
        $env:GST_PLUGIN_PATH_1_0 = Join-Path $GStreamerRoot 'lib/gstreamer-1.0'
        $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $env:GST_PLUGIN_PATH_1_0
        $env:GST_PLUGIN_SCANNER = Join-Path $GStreamerRoot 'libexec/gstreamer-1.0/gst-plugin-scanner.exe'
        $env:GST_REGISTRY = $registry
        $env:GST_REGISTRY_1_0 = $registry
        foreach ($factory in $script:UnifiedWebCastFactories) {
            & (Join-Path $GStreamerRoot 'bin/gst-inspect-1.0.exe') --exists $factory *> $null
            if ($LASTEXITCODE -ne 0) { throw "Unified dependency payload is missing factory: $factory" }
        }
    } finally {
        foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key,$saved[$key],'Process') }
        if (Test-Path $registry) { Remove-Item -LiteralPath $registry -Force }
    }
}
