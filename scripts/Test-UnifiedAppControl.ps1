param([Parameter(Mandatory=$true)][string]$Executable,[Parameter(Mandatory=$true)][string]$EvidenceDirectory,
  [switch]$LegacyPresentationAliases,[switch]$ExplicitStartupOverrides)
$ErrorActionPreference='Stop'
$Executable=[System.IO.Path]::GetFullPath($Executable).Replace([char]'/',[char]'\')
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class NearCastOwnedWindowClose {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
  [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h,StringBuilder s,int n);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);
  // WM_CLOSE hides the new background receiver. The native Exit command
  // (PresentationExitCommand) is the explicit, coordinated shutdown path.
  public static bool Close(int ownedPid) {bool posted=false;EnumWindows((h,p)=>{uint id;GetWindowThreadProcessId(h,out id);if(id==(uint)ownedPid){var s=new StringBuilder(256);GetClassName(h,s,256);if(s.ToString()=="NearCastUnifiedPresentationHost")posted=PostMessage(h,0x111,new IntPtr(0xC002),IntPtr.Zero);}return true;},IntPtr.Zero);return posted;}
}
"@
$directory=Join-Path $EvidenceDirectory ('formal-app-'+[guid]::NewGuid().ToString())
New-Item -ItemType Directory -Path $directory | Out-Null
$listener=[System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback,0);$listener.Start();$port=$listener.LocalEndpoint.Port;$listener.Stop()
$start=[System.Diagnostics.ProcessStartInfo]::new($Executable)
$start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.WindowStyle=[System.Diagnostics.ProcessWindowStyle]::Normal
$start.WorkingDirectory=$directory
$prefix=if($LegacyPresentationAliases){'--presentation-'}else{'--'}
foreach($argument in @(($prefix+'profile'),'unified',($prefix+'protocols'),'none',($prefix+'settings-file'),(Join-Path $directory 'settings.json'),'--control-port',[string]$port)){$start.ArgumentList.Add($argument)}
if($ExplicitStartupOverrides){
  foreach($argument in @(($prefix+'capacity'),'2',($prefix+'layout'),'fixed-ratio',($prefix+'audio-control'),'automatic',($prefix+'audio-mix'),'mix')){$start.ArgumentList.Add($argument)}
}
$start.Environment['GST_REGISTRY_1_0']=Join-Path $directory 'registry.bin'
$start.Environment['GST_REGISTRY']=Join-Path $directory 'registry.bin'
$start.Environment['WEBVIEW2_USER_DATA_FOLDER']=Join-Path $directory 'webview'
$process=[System.Diagnostics.Process]::Start($start);$ownedStart=$process.StartTime.ToUniversalTime();$socket=$null
$report=[ordered]@{exe=$Executable;pid=$process.Id;birthUtc=$ownedStart.ToString('O');port=$port;dataDirectory=$directory;legacyAliases=[bool]$LegacyPresentationAliases;explicitStartupOverrides=[bool]$ExplicitStartupOverrides;tests=@()}
function Receive-Json {
  $buffer=[byte[]]::new(2097152);$memory=[System.IO.MemoryStream]::new()
  do{$token=[System.Threading.CancellationTokenSource]::new(8000);try{$chunk=$socket.ReceiveAsync([ArraySegment[byte]]::new($buffer),$token.Token).GetAwaiter().GetResult();$memory.Write($buffer,0,$chunk.Count)}finally{$token.Dispose()}}while(!$chunk.EndOfMessage)
  return [System.Text.Encoding]::UTF8.GetString($memory.ToArray()) | ConvertFrom-Json -AsHashtable
}
function Send-Json($value) {
  $bytes=[System.Text.Encoding]::UTF8.GetBytes(($value|ConvertTo-Json -Depth 50 -Compress))
  $socket.SendAsync([ArraySegment[byte]]::new($bytes),[System.Net.WebSockets.WebSocketMessageType]::Text,$true,[System.Threading.CancellationToken]::None).GetAwaiter().GetResult() | Out-Null
}
$script:request=0
function Call($method,$params) {
  $script:request++;$id=$script:request
  Send-Json @{sid=$script:sid;op=7;d=@{id=$id;method=$method;params=$params}}
  do{$reply=Receive-Json}while($reply.op -ne 8 -or $reply.d.id -ne $id)
  if(!$reply.d.status.ok){throw "$method failed: $($reply.d.status.code)"};return $reply.d.result
}
try {
  $deadline=[DateTime]::UtcNow.AddSeconds(30)
  do {
    if($process.HasExited){throw "Isolated App exited before control endpoint: $($process.ExitCode)"}
    $probe=[System.Net.Sockets.TcpClient]::new();try{$probe.Connect('127.0.0.1',$port);$ready=$true}catch{$ready=$false}finally{$probe.Dispose()}
    if(!$ready){Start-Sleep -Milliseconds 100}
  }while(!$ready -and [DateTime]::UtcNow -lt $deadline)
  if(!$ready){throw 'Isolated App control startup timeout'}
  $socket=[System.Net.WebSockets.ClientWebSocket]::new();$socket.ConnectAsync([uri]"ws://127.0.0.1:$port/",[System.Threading.CancellationToken]::None).GetAwaiter().GetResult() | Out-Null
  $hello=Receive-Json;if($hello.op -ne 0 -or $hello.d.axtpVersion -notlike '*-dev.*'){throw 'Unexpected local source version'}
  Send-Json @{sid='';op=2;d=@{randomSeed=927381;eventMasks='cast.*'}};$identified=Receive-Json;$script:sid=$identified.sid
  $caps=Call 'cast.getControlCapabilities' @{};if($caps.presentationSettings.fields.Count -ne 6){throw 'Incomplete formal App P1 capability'}
  $initial=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings')}
  $expected=if($ExplicitStartupOverrides){@{capacity=2;layoutMode='fixed-ratio';audioControlMode='automatic';audioMixMode='mix'}}else{@{capacity=1;layoutMode='auto-fit-content';audioControlMode='manual';audioMixMode='exclusive'}}
  foreach($field in $expected.Keys){if($initial.presentationSettings.configured[$field] -ne $expected[$field] -or $initial.presentationSettings.applied[$field] -ne $expected[$field]){throw "Unified startup setting mismatch: $field"}}
  if($initial.presentationSettings.activeStartup.enabledProtocols.Count -ne 0 -or $initial.sessions.Count -ne 0){throw 'Isolated startup unexpectedly enabled a receiver'}
  if(!$caps.webcastBackend.supportsSnapshot -or !$caps.webcastBackend.supportsEvents){throw 'Missing WebCast backend discovery'}
  $backend=Call 'cast.getWebCastBackendState' @{controlVersion=1}
  $joint=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings','webcastBackend')}
  if($backend.state.enabled -or $backend.state.state -ne 'disabled' -or $backend.state.selectedBackend -ne 'none'){throw 'Disabled WebCast backend was not reported explicitly'}
  if($backend.backendContext.runtimeInstanceId -ne $caps.runtimeInstanceId -or ($backend|ConvertTo-Json -Depth 20 -Compress) -ne ($joint.webcastBackend|ConvertTo-Json -Depth 20 -Compress)){throw 'Backend snapshot barriers differ'}
  $report.webcastBackend=$backend
  $report.initialSnapshot=$initial
  if($initial.window.visible){throw 'Unified startup unexpectedly showed the window'}
  $raised=Call 'cast.setWindowState' @{alwaysOnTop=$true}
  if(!$raised.visible -or $raised.alwaysOnTop){throw 'Formal App must show hidden UI with one-time front placement'}
  $report.windowRaise=$raised
  if((Call 'cast.getControlCapabilities' @{}).runtimeInstanceId -ne $caps.runtimeInstanceId){throw 'Window raise restarted the runtime'}
  $audio=@($process.Modules|Where-Object ModuleName -eq 'gstaudio-1.0-0.dll');if($audio.Count -ne 1){throw 'Audio module identity unavailable'}
  $report.audioLibrary=$audio[0].FileName;$report.audioSha256=(Get-FileHash -LiteralPath $audio[0].FileName -Algorithm SHA256).Hash
  if($report.audioSha256 -ne '2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B'){throw 'Formal App loaded original audio library'}
  $client=[guid]::NewGuid().ToString()
  $layout=if($ExplicitStartupOverrides){'auto-fit-content'}else{'fixed-ratio'}
  $audio=if($ExplicitStartupOverrides){'manual'}else{'automatic'}
  $mix=if($ExplicitStartupOverrides){'exclusive'}else{'mix'}
  foreach($change in @(@{field='layoutMode';value=$layout;persist=$true},@{field='audioControlMode';value=$audio;persist=$true},@{field='audioMixMode';value=$mix;persist=$true},@{field='capacity';value=4;persist=$true},@{field='enabledProtocols';value=@();persist=$true},@{field='profileHint';value='legacy';persist=$false})){
    $snapshot=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings')}
    if($snapshot.sessions.Count -ne 0){throw 'Isolated App unexpectedly has media sessions'}
    $command=[guid]::NewGuid().ToString();$params=@{controlVersion=1;runtimeInstanceId=$caps.runtimeInstanceId;clientInstanceId=$client;commandId=$command;expectedSettingsRevision=$snapshot.presentationSettings.settingsRevision;persist=$change.persist;patch=@{}}
    $params.patch[$change.field]=$change.value;$accepted=Call 'cast.setPresentationSettings' $params
    $operationDeadline=[DateTime]::UtcNow.AddSeconds(15)
    do{if([DateTime]::UtcNow -gt $operationDeadline){throw 'Formal App operation timeout'};$operation=Call 'cast.getControlOperation' @{controlVersion=1;runtimeInstanceId=$caps.runtimeInstanceId;clientInstanceId=$client;commandId=$command}}while($operation.state -eq 'queued')
    if($operation.state -ne 'applied'){throw "Formal App setting failed: $($change.field) / $($operation.outcomeReason)"}
    $report.tests+=@{field=$change.field;result=$operation.settingsResult}
  }
  $report.finalSnapshot=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings')};$report.result='passed'
} catch {$report.result='failed';$report.error=$_.Exception.Message;throw} finally {
  if($socket){$socket.Dispose()}
  if(!$process.HasExited){
    if($process.StartTime.ToUniversalTime() -ne $ownedStart -or $process.MainModule.FileName -ne $Executable){throw 'Refuse to close an unrecognized process'}
    $report.closePosted=[NearCastOwnedWindowClose]::Close($process.Id)
    $report.exited=$process.WaitForExit(15000)
  }else{$report.exited=$true}
  if($process.HasExited){$report.exitCode=$process.ExitCode}
  $report | ConvertTo-Json -Depth 50 | Set-Content -LiteralPath (Join-Path $directory 'result.json') -Encoding utf8
  Write-Output "Formal App evidence: $directory"
}
if(!$report.exited -or $report.exitCode -ne 0){throw 'Isolated App did not exit normally'}
$stored=Get-Content -LiteralPath (Join-Path $directory 'settings.json') -Raw|ConvertFrom-Json -AsHashtable
if($stored.overrides.ContainsKey('profileHint')){throw 'Temporary profile was implicitly saved at exit'}
Write-Output 'Formal App six-field AXTP and normal owned-process shutdown passed.'
