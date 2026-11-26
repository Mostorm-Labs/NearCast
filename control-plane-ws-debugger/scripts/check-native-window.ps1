param([Parameter(Mandatory)][string]$Executable,[Parameter(Mandatory)][string]$EvidenceDirectory)
$ErrorActionPreference='Stop'
$Executable=[IO.Path]::GetFullPath($Executable)
if([IO.Path]::GetFileName($Executable) -notin @('nearhub-cast-debugger.exe','NearHub Cast Debugger.exe')){throw 'Use a NearHub Cast Debugger executable'}
$fileVersion=(Get-Item -LiteralPath $Executable).VersionInfo
$version="$($fileVersion.FileMajorPart).$($fileVersion.FileMinorPart).$($fileVersion.FileBuildPart).$($fileVersion.FilePrivatePart)"
$evidence=[IO.Path]::GetFullPath($EvidenceDirectory)
New-Item -ItemType Directory -Path $evidence -Force|Out-Null
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class OwnedDebuggerWindow {
 delegate bool E(IntPtr w,IntPtr p);
 [DllImport("user32.dll")] static extern bool EnumWindows(E e,IntPtr p);
 [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr w,uint m,IntPtr a,IntPtr b);
 public static IntPtr Find(uint pid){IntPtr found=IntPtr.Zero;EnumWindows((w,p)=>{uint actual;GetWindowThreadProcessId(w,out actual);if(actual==pid&&(Style(w,-16).ToInt64()&0x00c00000)==0x00c00000){found=w;return false;}return true;},IntPtr.Zero);return found;}
 [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
 [StructLayout(LayoutKind.Sequential)] public struct Rect { public int left,top,right,bottom; }
 [StructLayout(LayoutKind.Sequential)] public struct Monitor { public int cb;public Rect bounds,work;public int flags; }
 [DllImport("user32.dll",EntryPoint="GetWindowLongPtrW")] public static extern IntPtr Style(IntPtr w,int i);
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr w,out Rect r);
 [DllImport("user32.dll")] public static extern IntPtr MonitorFromWindow(IntPtr w,uint f);
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern bool GetMonitorInfo(IntPtr m,ref Monitor i);
 [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr w);
 [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr w);
 [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr w);
 [DllImport("user32.dll")] public static extern bool ShowWindowAsync(IntPtr w,int c);
 [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr w,out uint pid);
}
'@
# Own isolated debugger only. It never connects automatically. No desktop capture.
$env:WEBVIEW2_USER_DATA_FOLDER=Join-Path ([IO.Path]::GetTempPath()) ('nc-debugger-wv-'+[guid]::NewGuid().ToString('N'))
$portOwner=[Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0);$portOwner.Start();$cdpPort=$portOwner.LocalEndpoint.Port;$portOwner.Stop()
$env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS="--remote-debugging-port=$cdpPort --remote-debugging-address=127.0.0.1"
$child=Start-Process -FilePath $Executable -WorkingDirectory (Split-Path -Parent $Executable) -WindowStyle Hidden -PassThru
@{pid=$child.Id;executable=$Executable;cdpPort=$cdpPort;webviewProfile=$env:WEBVIEW2_USER_DATA_FOLDER}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $evidence 'owned-launch.json') -Encoding utf8
$previousDpi=[OwnedDebuggerWindow]::SetThreadDpiAwarenessContext([IntPtr]::new(-4))
try{
 & node (Join-Path $PSScriptRoot 'check-native-webview.mjs') $cdpPort $evidence $version;if($LASTEXITCODE){throw 'Owned native WebView initialization failed'}
 $deadline=[DateTime]::UtcNow.AddSeconds(45)
 do{$child.Refresh();if($child.HasExited){throw 'Owned debugger exited'};$handle=$child.MainWindowHandle;if($handle -eq [IntPtr]::Zero){$handle=[OwnedDebuggerWindow]::Find([uint32]$child.Id);if($handle -ne [IntPtr]::Zero){[OwnedDebuggerWindow]::ShowWindowAsync($handle,9)|Out-Null}else{Start-Sleep -Milliseconds 100}}}while($handle -eq [IntPtr]::Zero -and [DateTime]::UtcNow -lt $deadline)
 if($handle -eq [IntPtr]::Zero){throw 'No owned native window'}
 [uint32]$windowPid=0;[OwnedDebuggerWindow]::GetWindowThreadProcessId($handle,[ref]$windowPid)|Out-Null
 if($windowPid -ne $child.Id -or $child.Path -ne $Executable){throw 'Wrong process/window; preserved'}
 $style=[OwnedDebuggerWindow]::Style($handle,-16).ToInt64()
 foreach($mask in @(0x00c00000,0x00020000,0x00010000,0x00040000)){if(($style -band $mask) -ne $mask){throw ('Missing native window style '+$mask)}}
 $rect=[OwnedDebuggerWindow+Rect]::new();[OwnedDebuggerWindow]::GetWindowRect($handle,[ref]$rect)|Out-Null
 $monitor=[OwnedDebuggerWindow+Monitor]::new();$monitor.cb=[Runtime.InteropServices.Marshal]::SizeOf($monitor)
 if(![OwnedDebuggerWindow]::GetMonitorInfo([OwnedDebuggerWindow]::MonitorFromWindow($handle,2),[ref]$monitor)){throw 'Work area unavailable'}
 if($rect.left -lt $monitor.work.left -or $rect.top -lt $monitor.work.top -or $rect.right -gt $monitor.work.right -or $rect.bottom -gt $monitor.work.bottom){@{window=$rect;work=$monitor.work}|ConvertTo-Json -Depth 4|Set-Content (Join-Path $evidence 'native-window-bounds-error.json');throw 'Native caption/frame outside work area'}
 [OwnedDebuggerWindow]::ShowWindowAsync($handle,6)|Out-Null
 $deadline=[DateTime]::UtcNow.AddSeconds(5);do{Start-Sleep -Milliseconds 50}while(![OwnedDebuggerWindow]::IsIconic($handle) -and [DateTime]::UtcNow -lt $deadline)
 if(![OwnedDebuggerWindow]::IsIconic($handle)){throw 'Native minimize failed'}
 [OwnedDebuggerWindow]::ShowWindowAsync($handle,3)|Out-Null
 $deadline=[DateTime]::UtcNow.AddSeconds(5);do{Start-Sleep -Milliseconds 50}while(![OwnedDebuggerWindow]::IsZoomed($handle) -and [DateTime]::UtcNow -lt $deadline)
 if(![OwnedDebuggerWindow]::IsZoomed($handle)){throw 'Native maximize failed'}
 [OwnedDebuggerWindow]::ShowWindowAsync($handle,9)|Out-Null
 $deadline=[DateTime]::UtcNow.AddSeconds(5);do{Start-Sleep -Milliseconds 50}while(([OwnedDebuggerWindow]::IsZoomed($handle) -or [OwnedDebuggerWindow]::IsIconic($handle)) -and [DateTime]::UtcNow -lt $deadline)
 if([OwnedDebuggerWindow]::IsZoomed($handle) -or [OwnedDebuggerWindow]::IsIconic($handle)){throw 'Native restore failed'}
 $record=[ordered]@{result='passed';executable=$Executable;pid=$child.Id;nativeCaption=$true;nativeMinimize=$true;nativeMaximize=$true;nativeRestore=$true;captionInsideWorkArea=$true;window=@{x=$rect.left;y=$rect.top;width=$rect.right-$rect.left;height=$rect.bottom-$rect.top};receiverTouched=$false;desktopCapture=$false}
}catch{
 @{error=$_.Exception.Message;line=$_.InvocationInfo.ScriptLineNumber;pid=$child.Id}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $evidence 'native-window-error.json') -Encoding utf8
 throw
}finally{
 if($previousDpi -ne [IntPtr]::Zero){[OwnedDebuggerWindow]::SetThreadDpiAwarenessContext($previousDpi)|Out-Null}
 if(!$child.HasExited){$child.Refresh();if($child.Path -ne $Executable){throw 'Owned process changed; preserved'};if(!$child.CloseMainWindow()){[OwnedDebuggerWindow]::PostMessage($handle,16,[IntPtr]::Zero,[IntPtr]::Zero)|Out-Null};$closeFailure=!$child.WaitForExit(10000);if($closeFailure){Stop-Process -Id $child.Id -Force}}
}
if($closeFailure){throw 'Owned debugger did not exit after native Close; only this owned fixture was cleaned up'}
$record['nativeClose']=$true
$record|ConvertTo-Json -Depth 4|Set-Content -LiteralPath (Join-Path $evidence 'native-window-final.json') -Encoding utf8
$record|ConvertTo-Json -Depth 4
