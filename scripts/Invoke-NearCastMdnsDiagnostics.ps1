<#[
.SYNOPSIS
Collects read-only Windows evidence for NearCast Bonjour/mDNS discovery issues.

.DESCRIPTION
The script deliberately does not restart services, change the computer name,
change firewall rules, or start a packet capture. It emits one JSON object per
stage when -JsonLines is supplied so a GUI can render progress as it arrives.
#>
[CmdletBinding()]
param(
    [switch]$JsonLines,
    [string]$OutputPath = '',
    [int]$LookbackMinutes = 30,
    [ValidateSet('en', 'zh')]
    [string]$Language = 'en'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($JsonLines) {
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $OutputEncoding = $utf8
    [Console]::OutputEncoding = $utf8
}

if ($LookbackMinutes -lt 1) { $LookbackMinutes = 1 }
$scriptStarted = [DateTimeOffset]::Now
$stageResults = New-Object System.Collections.Generic.List[object]

function Get-LocalizedStageName {
    param([string]$Id, [string]$Fallback)
    if ($Language -eq 'zh') { return $Fallback }
    $names = @{
        preserve = 'Preserve live evidence'
        'bonjour-service' = 'Bonjour service and events'
        udp5353 = 'UDP 5353 endpoints and process'
        network = 'Adapters, addresses and network profile'
        'firewall-vpn' = 'Firewall, VPN and virtual adapters'
        nearcast = 'NearCast ports and log clues'
        'capture-readiness' = 'Packet-capture readiness'
    }
    if ($names.ContainsKey($Id)) { return $names[$Id] }
    return $Fallback
}

function Convert-LocalizedText {
    param([string]$Text)
    if ($Language -eq 'zh' -or [string]::IsNullOrWhiteSpace($Text)) { return $Text }
    $translations = @{
        '检测以只读方式运行，现场状态保持不变。' = 'Collection is read-only; live state was not changed.'
        '未执行 Restart-Service、Stop-Process、Set-NetFirewallRule 或计算机改名。' = 'No Restart-Service, Stop-Process, Set-NetFirewallRule or computer rename was executed.'
        '报告会记录采集时间和每阶段原始摘要。' = 'The report records collection time and each stage summary.'
        '请在问题发生后先运行本工具，不要重启 NearCast、Bonjour 或修改设备名称。' = 'Run this immediately after the issue. Do not restart NearCast/Bonjour or rename the device.'
        '未找到 Bonjour/mDNSResponder 服务。' = 'Bonjour/mDNSResponder service was not found.'
        '可能未安装 Bonjour，或服务名称被安装包改变。' = 'Bonjour may not be installed, or the installer used a different service name.'
        'Bonjour 服务未处于 Running。' = 'Bonjour service is not Running.'
        '服务停止会使 NearCast 无法正常发布 mDNS。' = 'A stopped service prevents NearCast from publishing mDNS.'
        'Bonjour 当前运行，但近期存在服务异常证据。' = 'Bonjour is running, but recent service anomalies were found.'
        'Bonjour 服务正在运行，未发现近期服务控制器异常。' = 'Bonjour is running and no recent service-controller anomaly was found.'
        '仍需结合 UDP 5353 占用和抓包判断是否真的发出 mDNS。' = 'Confirm actual mDNS transmission with UDP 5353 ownership and packet capture.'
        '最近时间窗内没有匹配 Bonjour/mDNSResponder 的服务事件。' = 'No Bonjour/mDNSResponder service event matched the lookback window.'
        '没有进程监听 UDP 5353。' = 'No process is listening on UDP 5353.'
        'UDP 5353 已被 Bonjour 相关进程占用。' = 'UDP 5353 is owned by a Bonjour-related process.'
        'UDP 5353 存在端点，但存在非 Bonjour 所有者或进程信息不完整。' = 'UDP 5353 exists, but a non-Bonjour owner or incomplete process information was found.'
        'Bonjour 可能未初始化 mDNS socket，即使服务状态显示 Running 也不能视为正常。' = 'Bonjour may not have initialized its mDNS socket; Running status alone is not proof of health.'
        '端口存在只代表 socket 建立，不代表广播已到达 Mac。' = 'A socket only proves the endpoint exists; it does not prove the broadcast reached the Mac.'
        '其他 DNS/mDNS 组件可能抢占端口，或进程信息读取受权限限制；需要结合抓包判断实际发包者。' = 'Another DNS/mDNS component may own the port, or process details may be restricted; use packet capture to identify the sender.'
        '无法读取网络适配器。' = 'Network adapters could not be read.'
        '没有处于 Up 状态的网络适配器。' = 'No network adapter is Up.'
        '存在 Public 网络配置。' = 'A Public network profile is active.'
        '检测到活动网络适配器和地址。' = 'Active network adapters and addresses were detected.'
        '网络管理 cmdlet 不可用或权限不足。' = 'The networking cmdlets are unavailable or access is denied.'
        'mDNS 按网卡工作，当前没有可用链路。' = 'mDNS works per adapter; there is no usable link right now.'
        'Public 配置常与防火墙/组播限制同时出现；还要检查实际接口和 VPN。' = 'Public profiles often coincide with firewall/multicast restrictions; check the active interface and VPN.'
        '若刚发生过 Wi-Fi/网卡切换，旧注册可能残留在旧接口。' = 'After a Wi-Fi/adapter switch, an old registration may remain on the previous interface.'
        '存在可能阻断 Bonjour/mDNS/NearCast 的防火墙规则。' = 'A firewall rule may block Bonjour/mDNS/NearCast.'
        '检测到 VPN 或虚拟网卡。' = 'A VPN or virtual adapter was detected.'
        '未发现命名为 Bonjour/mDNS/NearCast/AirPlay 的阻断规则。' = 'No named blocking rule for Bonjour/mDNS/NearCast/AirPlay was found.'
        '抓包显示本机发包但对端完全收不到时，优先核对这些规则、VPN 和 AP 组播策略。' = 'If capture shows local packets but the peer receives none, check these rules, the VPN, and AP multicast policy first.'
        'mDNS 可能绑定旧接口或被虚拟路由影响；请对照活动接口和抓包。' = 'mDNS may be bound to an old interface or affected by virtual routing; compare the active interface with capture.'
        '系统级默认策略和网络设备组播策略仍可能影响 UDP 5353。' = 'OS defaults and network-device multicast policy can still affect UDP 5353.'
        'NearCast 日志包含 DNSServiceRef/回调异常。' = 'NearCast logs contain DNSServiceRef/callback errors.'
        '日志包含名称冲突线索。' = 'Logs contain a name-conflict clue.'
        '未找到可读取的 NearCast 日志。' = 'No readable NearCast log was found.'
        '日志可读取且未命中关键 mDNS 错误模式。' = 'NearCast logs are readable and contain no key mDNS error pattern.'
        '当前代码可能只调用一次 DNSServiceProcessResult；没有错误日志不等于 ref 持续健康。' = 'The current code may call DNSServiceProcessResult only once; no error log does not prove the ref stayed healthy.'
        'Bonjour 可能自动改名或重新注册，需与 Mac 上看到的服务名对照。' = 'Bonjour may have renamed or re-registered the service; compare it with the name seen on the Mac.'
        '日志路径可能不同，或进程尚未写入日志；请手动提供安装目录。' = 'The log path may differ, or the process has not written a log yet; provide the install directory manually.'
        '日志注册成功只能证明调用返回，不能证明 UDP 5353 广播真正到达 Mac。' = 'Successful registration only proves the call returned; it does not prove UDP 5353 reached the Mac.'
        '已检查抓包工具可用性，但未自动抓包。' = 'Packet-capture tool availability was checked; capture was not started automatically.'
        '只有同时拿到 Windows 与 Mac 的 UDP 5353 报文，才能区分未发送、网络丢弃和 Mac 未解析。' = 'Windows and Mac UDP 5353 packets are needed to distinguish not sent, network dropped, and Mac parse failures.'
        '建议过滤器：udp.port == 5353；关注 _airplay._tcp.local 和 _raop._tcp.local。' = 'Suggested filter: udp.port == 5353; look for _airplay._tcp.local and _raop._tcp.local.'
        'pktmon 需要管理员权限且本工具不会自动启动抓包，以免改变问题现场。' = 'pktmon requires elevation; this tool does not start capture automatically so the live state is preserved.'
        '未找到' = 'not found'
        '不要先重启 NearCast 或修改名称；先保存本报告和 NearCast 日志。' = 'Do not restart NearCast or rename it first; save this report and the NearCast logs.'
    }
    if ($translations.ContainsKey($Text)) { return $translations[$Text] }
    return $Text
}

function Convert-ToSafeText {
    param($Value)
    if ($null -eq $Value) { return '' }
    return (($Value | Out-String -Width 240).Trim() -replace '\r?\n', ' | ')
}

function Emit-Result {
    param([object]$Value)
    $json = $Value | ConvertTo-Json -Depth 8 -Compress
    if ($JsonLines) {
        Write-Output $json
        [Console]::Out.Flush()
    }
}

function Invoke-Stage {
    param(
        [string]$Id,
        [string]$Name,
        [scriptblock]$Action
)
    $started = [DateTimeOffset]::Now
    if ($JsonLines) {
        Emit-Result ([pscustomobject]@{ type = 'stage-start'; id = $Id; name = Get-LocalizedStageName $Id $Name; startedUtc = $started.UtcDateTime.ToString('o') })
    }
    try {
        $payload = & $Action
        if ($null -eq $payload) { $payload = [pscustomobject]@{} }
        $result = [pscustomobject]@{
            type = 'stage'
            id = $Id
            name = Get-LocalizedStageName $Id $Name
            status = [string]$payload.status
            summary = Convert-LocalizedText ([string]$payload.summary)
            reason = Convert-LocalizedText ([string]$payload.reason)
            evidence = @($payload.evidence | ForEach-Object { [string]$_ })
            startedUtc = $started.UtcDateTime.ToString('o')
            completedUtc = [DateTime]::UtcNow.ToString('o')
        }
    } catch {
        $result = [pscustomobject]@{
            type = 'stage'
            id = $Id
            name = $Name
            status = 'Failed'
            summary = if ($Language -eq 'zh') { '检测阶段执行失败' } else { 'Stage execution failed.' }
            reason = ("{0}: {1}" -f $_.Exception.GetType().Name, $_.Exception.Message)
            evidence = @()
            startedUtc = $started.UtcDateTime.ToString('o')
            completedUtc = [DateTime]::UtcNow.ToString('o')
        }
    }
    $stageResults.Add($result)
    Emit-Result $result
}

Invoke-Stage 'preserve' '现场保护' {
    [pscustomobject]@{
        status = 'Passed'
        summary = '检测以只读方式运行，现场状态保持不变。'
        reason = '请在问题发生后先运行本工具，不要重启 NearCast、Bonjour 或修改设备名称。'
        evidence = @(
            '未执行 Restart-Service、Stop-Process、Set-NetFirewallRule 或计算机改名。',
            '报告会记录采集时间和每阶段原始摘要。'
        )
    }
}

Invoke-Stage 'bonjour-service' 'Bonjour 服务与服务事件' {
    $services = @(Get-Service -Name 'Bonjour Service', 'mDNSResponder' -ErrorAction SilentlyContinue)
    $evidence = New-Object System.Collections.Generic.List[string]
    if ($services.Count -eq 0) {
        return [pscustomobject]@{ status = 'Failed'; summary = '未找到 Bonjour/mDNSResponder 服务。'; reason = '可能未安装 Bonjour，或服务名称被安装包改变。'; evidence = @('查询名称：Bonjour Service, mDNSResponder') }
    }
    foreach ($service in $services) {
        $evidence.Add(("{0}: Status={1}; StartType={2}" -f $service.Name, $service.Status, $service.StartType))
    }
    $start = (Get-Date).AddMinutes(-$LookbackMinutes)
    $eventReadFailed = $false
    try {
        $events = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Service Control Manager'; StartTime = $start } -ErrorAction Stop |
            Where-Object { $_.Message -match 'Bonjour|mDNSResponder' } |
            Select-Object -First 20 TimeCreated, Id, LevelDisplayName, Message)
        foreach ($event in $events) {
            $evidence.Add(("{0:O} id={1} level={2}: {3}" -f $event.TimeCreated, $event.Id, $event.LevelDisplayName, (Convert-ToSafeText $event.Message)))
        }
    } catch {
        if ($_.Exception.Message -match 'No events were found|没有找到') {
            $evidence.Add('最近时间窗内没有匹配 Bonjour/mDNSResponder 的服务事件。')
        } else {
            $eventReadFailed = $true
            $evidence.Add(('服务事件读取失败：' + $_.Exception.Message))
        }
    }
    $stopped = @($services | Where-Object { $_.Status -ne 'Running' })
    $hasFailure = $eventReadFailed -or @($evidence | Where-Object { $_ -match 'Error|Stopped|停止' }).Count -gt 0
    if ($stopped.Count -gt 0) {
        [pscustomobject]@{ status = 'Failed'; summary = 'Bonjour 服务未处于 Running。'; reason = '服务停止会使 NearCast 无法正常发布 mDNS。'; evidence = $evidence.ToArray() }
    } elseif ($hasFailure) {
        [pscustomobject]@{ status = 'Warning'; summary = 'Bonjour 当前运行，但近期存在服务异常证据。'; reason = '服务仍在运行不能证明 DNSServiceRef 和 mDNS 发布链路健康。'; evidence = $evidence.ToArray() }
    } else {
        [pscustomobject]@{ status = 'Passed'; summary = 'Bonjour 服务正在运行，未发现近期服务控制器异常。'; reason = '仍需结合 UDP 5353 占用和抓包判断是否真的发出 mDNS。'; evidence = $evidence.ToArray() }
    }
}

Invoke-Stage 'udp5353' 'UDP 5353 端点与进程' {
    $endpoints = @(Get-NetUDPEndpoint -LocalPort 5353 -ErrorAction SilentlyContinue)
    if ($endpoints.Count -eq 0) {
        return [pscustomobject]@{ status = 'Failed'; summary = '没有进程监听 UDP 5353。'; reason = 'Bonjour 可能未初始化 mDNS socket，即使服务状态显示 Running 也不能视为正常。'; evidence = @('Get-NetUDPEndpoint -LocalPort 5353 返回 0 条记录。') }
    }
    $evidence = New-Object System.Collections.Generic.List[string]
    $unknownOwner = $false
    foreach ($endpoint in $endpoints) {
        $owner = $null
        try { $owner = Get-Process -Id ([int]$endpoint.OwningProcess) -ErrorAction Stop } catch { $unknownOwner = $true }
        $ownerName = if ($null -ne $owner) { $owner.ProcessName } else { '<进程不可读>' }
        $evidence.Add(("{0}:{1} pid={2} process={3}" -f $endpoint.LocalAddress, $endpoint.LocalPort, $endpoint.OwningProcess, $ownerName))
    }
    $bonjourOwner = @($evidence | Where-Object { $_ -match 'mDNSResponder|Bonjour' }).Count -gt 0
    $otherOwner = @($evidence | Where-Object { $_ -match 'process=' -and $_ -notmatch 'mDNSResponder|Bonjour' }).Count -gt 0
    if ($bonjourOwner -and -not $unknownOwner -and -not $otherOwner) {
        [pscustomobject]@{ status = 'Passed'; summary = 'UDP 5353 已被 Bonjour 相关进程占用。'; reason = '端口存在只代表 socket 建立，不代表广播已到达 Mac。'; evidence = $evidence.ToArray() }
    } else {
        [pscustomobject]@{ status = 'Warning'; summary = 'UDP 5353 存在端点，但存在非 Bonjour 所有者或进程信息不完整。'; reason = '其他 DNS/mDNS 组件可能抢占端口，或进程信息读取受权限限制；需要结合抓包判断实际发包者。'; evidence = $evidence.ToArray() }
    }
}

Invoke-Stage 'network' '网络适配器、地址与网络配置' {
    $evidence = New-Object System.Collections.Generic.List[string]
    $adapters = @(Get-NetAdapter -ErrorAction SilentlyContinue | Select-Object Name, Status, MacAddress, LinkSpeed, ifIndex)
    foreach ($adapter in $adapters) { $evidence.Add(("Adapter {0} status={1} mac={2} speed={3} ifIndex={4}" -f $adapter.Name, $adapter.Status, $adapter.MacAddress, $adapter.LinkSpeed, $adapter.ifIndex)) }
    $configs = @(Get-NetIPConfiguration -ErrorAction SilentlyContinue | Select-Object InterfaceAlias, IPv4Address, IPv6Address, IPv4DefaultGateway, DNSServer)
    foreach ($config in $configs) { $evidence.Add(("IP {0}: v4={1}; v6={2}; gateway={3}; dns={4}" -f $config.InterfaceAlias, (Convert-ToSafeText $config.IPv4Address), (Convert-ToSafeText $config.IPv6Address), (Convert-ToSafeText $config.IPv4DefaultGateway), (Convert-ToSafeText $config.DNSServer))) }
    $profiles = @(Get-NetConnectionProfile -ErrorAction SilentlyContinue | Select-Object Name, InterfaceAlias, NetworkCategory, IPv4Connectivity, IPv6Connectivity)
    foreach ($profile in $profiles) { $evidence.Add(("Profile {0} ({1}): category={2}; v4={3}; v6={4}" -f $profile.Name, $profile.InterfaceAlias, $profile.NetworkCategory, $profile.IPv4Connectivity, $profile.IPv6Connectivity)) }
    if ($adapters.Count -eq 0) { return [pscustomobject]@{ status = 'Failed'; summary = '无法读取网络适配器。'; reason = '网络管理 cmdlet 不可用或权限不足。'; evidence = $evidence.ToArray() } }
    $up = @($adapters | Where-Object { $_.Status -eq 'Up' })
    $public = @($profiles | Where-Object { $_.NetworkCategory -eq 'Public' })
    if ($up.Count -eq 0) { $status = 'Failed'; $summary = '没有处于 Up 状态的网络适配器。'; $reason = 'mDNS 按网卡工作，当前没有可用链路。' }
    elseif ($public.Count -gt 0) { $status = 'Warning'; $summary = '存在 Public 网络配置。'; $reason = 'Public 配置常与防火墙/组播限制同时出现；还要检查实际接口和 VPN。' }
    else { $status = 'Passed'; $summary = '检测到活动网络适配器和地址。'; $reason = '若刚发生过 Wi-Fi/网卡切换，旧注册可能残留在旧接口。' }
    [pscustomobject]@{ status = $status; summary = $summary; reason = $reason; evidence = $evidence.ToArray() }
}

Invoke-Stage 'firewall-vpn' '防火墙、VPN 与虚拟网卡' {
    $evidence = New-Object System.Collections.Generic.List[string]
    $profiles = @(Get-NetFirewallProfile -ErrorAction SilentlyContinue | Select-Object Name, Enabled, DefaultInboundAction, DefaultOutboundAction)
    foreach ($profile in $profiles) { $evidence.Add(("Firewall {0}: enabled={1}; inbound={2}; outbound={3}" -f $profile.Name, $profile.Enabled, $profile.DefaultInboundAction, $profile.DefaultOutboundAction)) }
    $rules = @(Get-NetFirewallRule -Enabled True -ErrorAction SilentlyContinue | Where-Object { $_.DisplayName -match 'Bonjour|mDNS|NearCast|AirPlay' } | Select-Object -First 50 DisplayName, Direction, Action, Profile)
    foreach ($rule in $rules) { $evidence.Add(("Rule {0}: {1} {2} profile={3}" -f $rule.DisplayName, $rule.Direction, $rule.Action, $rule.Profile)) }
    $vpn = @(Get-NetAdapter -ErrorAction SilentlyContinue | Where-Object { $_.Name -match 'VPN|Virtual|TAP|TUN|WireGuard|Hyper-V|VMware|VirtualBox' } | Select-Object Name, Status, MacAddress)
    foreach ($adapter in $vpn) { $evidence.Add(("Virtual/VPN adapter {0}: status={1} mac={2}" -f $adapter.Name, $adapter.Status, $adapter.MacAddress)) }
    $blocked = @($rules | Where-Object { $_.Action -eq 'Block' })
    if ($blocked.Count -gt 0) { $status = 'Warning'; $summary = '存在可能阻断 Bonjour/mDNS/NearCast 的防火墙规则。'; $reason = '抓包显示本机发包但对端完全收不到时，优先核对这些规则、VPN 和 AP 组播策略。' }
    elseif ($vpn.Count -gt 0) { $status = 'Warning'; $summary = '检测到 VPN 或虚拟网卡。'; $reason = 'mDNS 可能绑定旧接口或被虚拟路由影响；请对照活动接口和抓包。' }
    else { $status = 'Passed'; $summary = '未发现命名为 Bonjour/mDNS/NearCast/AirPlay 的阻断规则。'; $reason = '系统级默认策略和网络设备组播策略仍可能影响 UDP 5353。' }
    [pscustomobject]@{ status = $status; summary = $summary; reason = $reason; evidence = $evidence.ToArray() }
}

Invoke-Stage 'nearcast' 'NearCast 端口与日志线索' {
    $evidence = New-Object System.Collections.Generic.List[string]
    $tcp = @(Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue | Where-Object { $_.OwningProcess -gt 0 } | Select-Object -First 100 LocalAddress, LocalPort, OwningProcess)
    foreach ($item in $tcp) { $evidence.Add(("TCP listen {0}:{1} pid={2}" -f $item.LocalAddress, $item.LocalPort, $item.OwningProcess)) }
    $logDirs = @((Join-Path $env:ProgramFiles 'NearCast'), (Join-Path $env:LOCALAPPDATA 'nearcast\logs'), (Join-Path $env:ProgramData 'NearCast')) | Select-Object -Unique
    $logs = New-Object System.Collections.Generic.List[object]
    foreach ($directory in $logDirs) {
        if (Test-Path -LiteralPath $directory -PathType Container) {
            foreach ($log in @(Get-ChildItem -LiteralPath $directory -Filter 'nearcast-*.log' -File -ErrorAction SilentlyContinue)) { $logs.Add($log) }
        }
    }
    $patterns = 'callback processing error|callback socket unavailable|callback select failed|registration error|name conflict|mDNSResponder|DNSSD|Stopping UxPlay|UxPlay runtime stopped'
    foreach ($log in @($logs | Sort-Object LastWriteTime -Descending | Select-Object -First 5)) {
        $evidence.Add(("Log {0} lastWrite={1:O} bytes={2}" -f $log.FullName, $log.LastWriteTime, $log.Length))
        foreach ($line in @(Select-String -LiteralPath $log.FullName -Pattern $patterns -CaseSensitive:$false -ErrorAction SilentlyContinue | Select-Object -Last 20)) { $evidence.Add(("  {0}" -f $line.Line.Trim())) }
    }
    $errors = @($evidence | Where-Object { $_ -match 'callback processing error|callback socket unavailable|callback select failed|registration error' })
    $conflict = @($evidence | Where-Object { $_ -match 'name conflict' })
    if ($errors.Count -gt 0) { $status = 'Warning'; $summary = 'NearCast 日志包含 DNSServiceRef/回调异常。'; $reason = '当前代码可能只调用一次 DNSServiceProcessResult；没有错误日志不等于 ref 持续健康。' }
    elseif ($conflict.Count -gt 0) { $status = 'Warning'; $summary = '日志包含名称冲突线索。'; $reason = 'Bonjour 可能自动改名或重新注册，需与 Mac 上看到的服务名对照。' }
    elseif ($logs.Count -eq 0) { $status = 'Warning'; $summary = '未找到可读取的 NearCast 日志。'; $reason = '日志路径可能不同，或进程尚未写入日志；请手动提供安装目录。' }
    else { $status = 'Passed'; $summary = '日志可读取且未命中关键 mDNS 错误模式。'; $reason = '日志注册成功只能证明调用返回，不能证明 UDP 5353 广播真正到达 Mac。' }
    [pscustomobject]@{ status = $status; summary = $summary; reason = $reason; evidence = $evidence.ToArray() }
}

Invoke-Stage 'capture-readiness' '抓包与后续验证准备' {
    $evidence = New-Object System.Collections.Generic.List[string]
    foreach ($candidate in @('pktmon.exe', 'tshark.exe', 'Wireshark.exe')) {
        $command = Get-Command $candidate -ErrorAction SilentlyContinue
        $evidence.Add(("{0}: {1}" -f $candidate, $(if ($null -ne $command) { $command.Source } else { '未找到' })))
    }
    $evidence.Add('建议过滤器：udp.port == 5353；关注 _airplay._tcp.local 和 _raop._tcp.local。')
    $evidence.Add('pktmon 需要管理员权限且本工具不会自动启动抓包，以免改变问题现场。')
    [pscustomobject]@{ status = 'Warning'; summary = '已检查抓包工具可用性，但未自动抓包。'; reason = '只有同时拿到 Windows 与 Mac 的 UDP 5353 报文，才能区分未发送、网络丢弃和 Mac 未解析。'; evidence = $evidence.ToArray() }
}

$failed = @($stageResults | Where-Object { $_.status -eq 'Failed' }).Count
$warnings = @($stageResults | Where-Object { $_.status -eq 'Warning' }).Count
$overall = if ($failed -gt 0) { 'Failed' } elseif ($warnings -gt 0) { 'Warning' } else { 'Passed' }
$preserveGuidance = if ($Language -eq 'zh') { '不要先重启 NearCast 或修改名称；先保存本报告和 NearCast 日志。' } else { 'Do not restart NearCast or rename it first; save this report and the NearCast logs.' }
$chainGuidance = if ($Language -eq 'zh') { '判定链路：NearCast 注册 -> Bonjour/UDP 5353 socket -> Windows 发包 -> AP/交换机组播 -> Mac 接收解析 -> AirPlay TCP/RTSP。' } else { 'Decision chain: NearCast registration -> Bonjour/UDP 5353 socket -> Windows transmit -> AP/switch multicast -> Mac receive/parse -> AirPlay TCP/RTSP.' }
$summary = [pscustomobject]@{
    type = 'summary'
    status = $overall
    stageCount = $stageResults.Count
    failedCount = $failed
    warningCount = $warnings
    completedUtc = [DateTime]::UtcNow.ToString('o')
    guidance = @(
        $preserveGuidance,
        $chainGuidance
    )
}
Emit-Result $summary

if (-not [string]::IsNullOrWhiteSpace($OutputPath)) {
    $fullOutput = [IO.Path]::GetFullPath([Environment]::ExpandEnvironmentVariables($OutputPath))
    $parent = Split-Path -Parent $fullOutput
    if (-not [string]::IsNullOrWhiteSpace($parent)) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    [pscustomobject]@{ tool = 'NearCast mDNS Diagnostics'; version = 1; startedUtc = $scriptStarted.UtcDateTime.ToString('o'); completedUtc = [DateTime]::UtcNow.ToString('o'); stages = $stageResults.ToArray(); summary = $summary } |
        ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $fullOutput -Encoding UTF8
}
