# Embedded in the desktop console. Requests arrive as typed JSON from its native backend.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
. (Join-Path $PSScriptRoot 'Read-NearCastLaunchConfiguration.ps1')

function Get-ControlPortListeners([int]$Port) {
    Get-NetTCPConnection -State Listen -ErrorAction Stop | Where-Object LocalPort -eq $Port
}

function Get-ReceiverRestartTarget($Address, [int]$Port, [bool]$LocalOnly = $false) {
    $localBindings = switch ($Address) {
        '127.0.0.1' { @('127.0.0.1', '0.0.0.0') }
        '::1'       { @('::1', '::') }
        'localhost' { @('127.0.0.1', '::1', '0.0.0.0', '::') }
        default     { throw 'Restart requires a loopback control endpoint.' }
    }
    if ($Port -lt 1 -or $Port -gt 65535) { throw 'Invalid receiver control port.' }

    $listeners = @(Get-ControlPortListeners $Port | Where-Object { $_.LocalAddress -in $localBindings })
    $owners = @($listeners | Select-Object -ExpandProperty OwningProcess -Unique)
    if (!$owners.Count) { throw "Nothing is listening on $Address at TCP port $Port. Start the local receiver in Tools." }
    if ($owners.Count -ne 1) { throw "Several processes are listening on TCP port $Port. Use the receiver's exact loopback address." }
    $listener = $listeners | Sort-Object { [array]::IndexOf($localBindings, $_.LocalAddress) } | Select-Object -First 1
    $process = [Diagnostics.Process]::GetProcessById($owners[0])
    # Hold a handle to this instance across the exit request and wait.
    $null = $process.Handle
    if ($process.SessionId -ne [Diagnostics.Process]::GetCurrentProcess().SessionId) {
        throw 'The receiver is running in a different Windows session.'
    }
    $executable = $process.MainModule.FileName
    if ([IO.Path]::GetFileName($executable) -ine 'nearcast.exe') {
        throw "TCP port $Port at $Address belongs to $([IO.Path]::GetFileName($executable)) (PID $($process.Id))."
    }

    $root = Split-Path -Parent $executable
    $receiptPath = Join-Path $root 'nearcast-launch-package.json'
    if (!(Test-Path -LiteralPath $receiptPath -PathType Leaf)) {
        throw 'The running receiver has no matching launch package.'
    }
    $receipt = Get-Content -LiteralPath $receiptPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $required = @('Run-NearCast.bat', 'Run-NearCast.ps1', 'Run-nearcast-Diagnostics.ps1')
    $optional = @('nearcast-launch-contract.json', 'STARTUP_CONTRACT.md')
    if ($receipt.schemaVersion -ne 1 -or $receipt.settingsOwner -ne 'receiver' -or
        $receipt.packageVersion -ne $process.MainModule.FileVersionInfo.FileVersion -or
        (Get-FileHash -LiteralPath $executable).Hash -ine $receipt.executableSha256 -or
        @($receipt.files.PSObject.Properties).Count -ne $required.Count + $optional.Count) {
        throw 'The running receiver and its launcher do not form a matching package.'
    }
    foreach ($name in ($required + $optional)) {
        $entry = $receipt.files.PSObject.Properties[$name]
        if (!$entry) { throw 'The receiver launch receipt is incomplete.' }
        $file = Join-Path $root $name
        if ($name -in $optional -and !(Test-Path -LiteralPath $file -PathType Leaf)) { continue }
        if (!(Test-Path -LiteralPath $file -PathType Leaf) -or (Get-FileHash -LiteralPath $file).Hash -ine $entry.Value) {
            throw 'A file in the receiver launcher does not match its receipt.'
        }
    }
    $powershell = Join-Path $PSHOME 'powershell.exe'
    $runner = Join-Path $root 'Run-NearCast.ps1'
    $binding = [string]$listener.LocalAddress
    $usesSavedEndpoint = $receipt.controlEndpointOwner -ceq 'receiver'
    if ($LocalOnly -and !$usesSavedEndpoint) {
        throw 'This receiver version does not support editing a saved control endpoint.'
    }
    # Windows paths cannot contain a double quote. Older launchers still need the
    # running endpoint passed explicitly. Current receivers read the saved endpoint.
    $arguments = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + $runner +
        '" -r -path "' + $executable + '"'
    if (!$usesSavedEndpoint) {
        $arguments += ' --control-bind ' + $binding + ' --control-port ' + $Port
    } elseif ($LocalOnly) {
        $arguments += ' --control-bind 127.0.0.1'
    }
    return [pscustomobject]@{
        process = $process
        powershell = $powershell
        arguments = $arguments
        usesSavedEndpoint = $usesSavedEndpoint
        plan = [ordered]@{
            processId = $process.Id
            startTicks = $process.StartTime.ToUniversalTime().Ticks.ToString()
            executable = $executable
            port = $Port
            binding = $binding
            localOnly = $LocalOnly
            receiptHash = (Get-FileHash -LiteralPath $receiptPath).Hash
            commandLine = '"' + $powershell + '" ' + $arguments
        }
    }
}

function Get-ReceiverRestartPlan($Target) {
    $plan = $Target.plan
    $plan.nextPort = $plan.port
    $plan.nextBinding = $plan.binding
    if ($Target.usesSavedEndpoint) {
        $configuration = Read-NearCastLaunchConfiguration $plan.executable -LocalOnly:$plan.localOnly
        $plan.nextPort = $configuration.controlPort
        $plan.nextBinding = $configuration.controlBindAddress
    }

    $bind = [Net.IPAddress]::Parse($plan.nextBinding)
    $any = if ($bind.AddressFamily -eq [Net.Sockets.AddressFamily]::InterNetwork) { [Net.IPAddress]::Any }
        else { [Net.IPAddress]::IPv6Any }
    foreach ($listener in @(Get-ControlPortListeners $plan.nextPort)) {
        if ($listener.OwningProcess -eq $plan.processId) { continue }
        $listenerAddress = [Net.IPAddress]::Parse($listener.LocalAddress)
        if ($bind.AddressFamily -eq $listenerAddress.AddressFamily -and
            ($bind.Equals($any) -or $listenerAddress.Equals($any) -or $bind.Equals($listenerAddress))) {
            $owner = Get-Process -Id $listener.OwningProcess -ErrorAction SilentlyContinue
            $who = if ($owner) { "$($owner.ProcessName) (PID $($listener.OwningProcess))" } else { "PID $($listener.OwningProcess)" }
            throw "Next startup TCP port $($plan.nextPort) is in use by $who. The receiver is still running."
        }
    }
    return $plan
}

function Stop-ReceiverForRestart($Process) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class NearCastConsoleExit {
    private delegate bool Callback(IntPtr hwnd, IntPtr state);
    [DllImport("user32.dll")] private static extern bool EnumWindows(Callback callback, IntPtr state);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] private static extern IntPtr GetWindow(IntPtr hwnd, uint command);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetClassName(IntPtr hwnd, StringBuilder name, int size);
    [DllImport("user32.dll", SetLastError = true)] private static extern bool PostMessage(IntPtr hwnd, uint message, UIntPtr wParam, IntPtr lParam);
    public static bool Request(uint pid) {
        bool sent = false;
        EnumWindows((hwnd, unused) => {
            uint owner;
            GetWindowThreadProcessId(hwnd, out owner);
            if (owner != pid) return true;
            // The chrome popup shares the root window's class but has an owner (GW_OWNER).
            if (GetWindow(hwnd, 4) != IntPtr.Zero) return true;
            var name = new StringBuilder(64);
            if (GetClassName(hwnd, name, name.Capacity) == 0 || name.ToString() != "NearCastUnifiedPresentationHost") return true;
            // PresentationExitCommand. WM_CLOSE only hides this window.
            sent = PostMessage(hwnd, 0x0111, new UIntPtr(0xC002), IntPtr.Zero);
            return false;
        }, IntPtr.Zero);
        return sent;
    }
}
'@
    if ($Process.HasExited -or ![NearCastConsoleExit]::Request([uint32]$Process.Id)) {
        throw 'Could not request a graceful exit from the selected receiver.'
    }
    if (!$Process.WaitForExit(15000)) { throw 'The receiver did not exit in time. No new instance was started.' }
}

function Invoke-ReceiverRestart($Request) {
    if ($Request.action -eq 'plan') {
        $target = Get-ReceiverRestartTarget $Request.address $Request.port ($Request.localOnly -eq $true)
        return Get-ReceiverRestartPlan $target
    }
    if ($Request.action -ne 'restart' -or !$Request.expected.processId) { throw 'A verified restart plan is required.' }
    $mutex = [Threading.Mutex]::new($false, 'Local\NearCast.ConsoleRestart.' + [int]$Request.expected.processId)
    $locked = $false
    try {
        try { $locked = $mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $locked = $true }
        if (!$locked) { throw 'This receiver already has a restart in progress.' }
        $target = Get-ReceiverRestartTarget $Request.address $Request.port ($Request.expected.localOnly -eq $true)
        $plan = Get-ReceiverRestartPlan $target
        foreach ($key in $plan.Keys) {
            if ([string]$plan[$key] -cne [string]$Request.expected.$key) {
                throw 'The receiver, its launcher, or its next control endpoint changed. Review a new restart plan.'
            }
        }
        Stop-ReceiverForRestart $target.process
        $reportPath = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-console-restart-' + [guid]::NewGuid().ToString('N') + '.json')
        $start = [Diagnostics.ProcessStartInfo]::new($target.powershell, $target.arguments)
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        foreach ($name in @('NEARCAST_GUI_USER_ARGS_FILE', 'NEARCAST_GUI_TARGET_PATH',
                'NEARCAST_STARTUP_RESULT_PATH', 'NEARCAST_CONSOLE_RESTART_INPUT')) {
            $start.EnvironmentVariables.Remove($name)
        }
        $start.EnvironmentVariables['NEARCAST_LAUNCH_RESULT_PATH'] = $reportPath
        $start.WorkingDirectory = Split-Path -Parent $target.plan.executable
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        $child = [Diagnostics.Process]::Start($start)
        $stdout = $child.StandardOutput.ReadToEndAsync()
        $stderr = $child.StandardError.ReadToEndAsync()
        if (!$child.WaitForExit(45000)) {
            throw 'The launch helper did not report a result in time. Check the receiver before retrying.'
        }
        $null = $stdout.GetAwaiter().GetResult()
        $detail = $stderr.GetAwaiter().GetResult().Trim()
        if ($child.ExitCode -ne 0 -or !(Test-Path -LiteralPath $reportPath)) {
            throw ("The receiver launch helper failed. " + $detail)
        }
        $report = Get-Content -LiteralPath $reportPath -Raw -Encoding UTF8 | ConvertFrom-Json
        Remove-Item -LiteralPath $reportPath -ErrorAction SilentlyContinue
        $nextPort = [int]$report.controlPort
        if ($report.status -ne 'controlReady' -or $nextPort -lt 1 -or $nextPort -gt 65535 -or
            (!$target.usesSavedEndpoint -and $nextPort -ne $Request.port) -or $report.pid -eq $target.plan.processId) {
            throw 'The restarted receiver did not confirm a control listener. Check the port or start with a temporary WS override in Tools.'
        }
        if ($target.plan.localOnly -and $report.controlBindAddress -cne '127.0.0.1') {
            throw 'The restarted receiver did not confirm the local-only binding.'
        }
        $nextAddress = if ($report.controlBindAddress -in @('::1','::')) {'::1'} else {'127.0.0.1'}
        $replacement = Get-ReceiverRestartTarget $nextAddress $nextPort
        if ($replacement.plan.processId -ne $report.pid -or $replacement.plan.executable -ine $target.plan.executable) {
            throw 'The control port is not owned by the restarted receiver.'
        }
        return [ordered]@{ processId = $report.pid; commandLine = $target.plan.commandLine; address = $nextAddress; port = $nextPort }
    } finally {
        if ($locked) { $mutex.ReleaseMutex() }
        $mutex.Dispose()
    }
}

try {
    $request = $env:NEARCAST_CONSOLE_RESTART_INPUT | ConvertFrom-Json
    [Console]::Out.WriteLine((Invoke-ReceiverRestart $request | ConvertTo-Json -Depth 5 -Compress))
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
