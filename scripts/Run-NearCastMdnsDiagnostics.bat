@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Build-NearCastMdnsDiagnostics.ps1" -OutputPath "%~dp0..\tools\windows\NearCastMdnsDiagnostics.exe"
if errorlevel 1 exit /b %errorlevel%
start "NearCast mDNS Diagnostics" "%~dp0..\tools\windows\NearCastMdnsDiagnostics.exe"
