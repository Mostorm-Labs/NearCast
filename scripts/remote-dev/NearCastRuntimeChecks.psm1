Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-NearCastRuntimeProcess([int]$ProcessId, [string]$RuntimePath, [int]$SessionId) {
    $receivers = @(Get-CimInstance Win32_Process -Filter "Name='nearcast.exe'" -ErrorAction Stop)
    if ($ProcessId -eq 0 -and $receivers.Count -eq 0) { return }

    $expectedExe = Join-Path $RuntimePath 'nearcast.exe'
    if ($ProcessId -le 0 -or $receivers.Count -ne 1 -or $receivers[0].ProcessId -ne $ProcessId -or
        $receivers[0].SessionId -ne $SessionId -or $receivers[0].ExecutablePath -ine $expectedExe -or
        !$receivers[0].CreationDate) {
        throw 'An unmanaged or ambiguous NearCast receiver is running. Verify its owner and session separately before switching.'
    }
    $receivers[0]
}

function Assert-NearCastControlListener([int]$ProcessId, [int]$Port) {
    $listeners = @(Get-NetTCPConnection -State Listen -ErrorAction Stop | Where-Object {
        $_.LocalPort -eq $Port -and $_.LocalAddress -eq '127.0.0.1'
    })
    if ($listeners.Count -ne 1 -or $listeners[0].OwningProcess -ne $ProcessId) {
        throw 'The expected NearCast process does not own its loopback control endpoint.'
    }
}

function Get-NearCastRuntimeStatus([int]$ProcessId, [string]$RuntimePath, [int]$SessionId) {
    $receiver = Get-NearCastRuntimeProcess $ProcessId $RuntimePath $SessionId
    $manifest = Get-Content -LiteralPath (Join-Path $RuntimePath 'runtime-manifest.json') -Raw -Encoding UTF8 |
        ConvertFrom-Json
    $portIndex = [array]::IndexOf($manifest.arguments, '--control-port')
    $port = 0
    if ($portIndex -lt 0 -or $portIndex + 1 -ge $manifest.arguments.Count -or
        ![int]::TryParse($manifest.arguments[$portIndex + 1], [ref]$port) -or $port -lt 1 -or $port -gt 65535) {
        throw 'The NearCast runtime manifest must declare its loopback control port.'
    }
    Assert-NearCastControlListener $ProcessId $port

    # Use the packaged Axent CLI for the protocol handshake and the read-only request.
    # Keep stdout and stderr private because they can contain receiver or sender data.
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = Join-Path $RuntimePath 'axtpctl.exe'
    $start.WorkingDirectory = $RuntimePath
    $start.Arguments = "--transport websocket --endpoint ws://127.0.0.1:$port/ --timeout 2500 call cast.getStatus --json-file nearcast-status-query.json"
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $client = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $client.StandardOutput.ReadToEndAsync()
        $stderr = $client.StandardError.ReadToEndAsync()
        if (!$client.WaitForExit(6000)) {
            try { $client.Kill() } catch [InvalidOperationException] { }
            throw 'The read-only NearCast status request timed out.'
        }
        $null = $stderr.GetAwaiter().GetResult()
        if ($client.ExitCode -ne 0) { throw 'The read-only NearCast status request failed.' }
        try { $frame = $stdout.GetAwaiter().GetResult() | ConvertFrom-Json -ErrorAction Stop }
        catch { throw 'The NearCast status response could not be decoded.' }
    } finally { $client.Dispose() }

    Assert-NearCastControlListener $ProcessId $port
    $after = Get-NearCastRuntimeProcess $ProcessId $RuntimePath $SessionId
    if ($after.CreationDate -ne $receiver.CreationDate) { throw 'The NearCast receiver changed during the status check.' }

    $status = $frame.d.result
    $runtimeId = [Guid]::Empty
    if ($frame.op -ne 8 -or $frame.d.status.ok -isnot [bool] -or !$frame.d.status.ok -or
        $frame.d.status.code -ne 0 -or $status.controlSync.controlVersion -ne 1 -or
        ![Guid]::TryParse($status.controlSync.runtimeInstanceId, [ref]$runtimeId) -or $runtimeId -eq [Guid]::Empty -or
        $status.sessions -isnot [array] -or $status.receivers -isnot [array] -or
        $status.presentation.slots -isnot [array]) {
        throw 'The NearCast receiver did not return a supported Unified status snapshot.'
    }
    $status
}

function Assert-NearCastRuntimeIdle([int]$ProcessId, [string]$RuntimePath, [int]$SessionId) {
    if ($ProcessId -eq 0) {
        Get-NearCastRuntimeProcess 0 $RuntimePath $SessionId | Out-Null
        return
    }
    $status = Get-NearCastRuntimeStatus $ProcessId $RuntimePath $SessionId
    if ($status.sessions.Count -ne 0 -or @($status.presentation.slots | Where-Object { $null -ne $_.controlTarget }).Count) {
        throw 'NearCast has an active or pending casting session. Wait for it to finish before switching.'
    }
}

function Assert-NearCastRuntimeHealthy([int]$ProcessId, [string]$RuntimePath, [int]$SessionId) {
    if ($ProcessId -le 0 -or $SessionId -le 0) { throw 'The NearCast health check requires an interactive receiver process.' }
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    do {
        try {
            $status = Get-NearCastRuntimeStatus $ProcessId $RuntimePath $SessionId
            if ($status.window.hasWindow -eq $true -and $status.window.visible -eq $true -and
                'ready' -cin $status.receivers.state -and 'failed' -cnotin $status.receivers.state) {
                return
            }
        } catch {
            # Startup can publish its control listener and snapshot at different times.
        }
        Start-Sleep -Milliseconds 400
    } while ([DateTime]::UtcNow -lt $deadline)
    throw 'The NearCast window and receiver did not become healthy in the selected desktop session.'
}

Export-ModuleMember -Function Assert-NearCastRuntimeIdle, Assert-NearCastRuntimeHealthy
