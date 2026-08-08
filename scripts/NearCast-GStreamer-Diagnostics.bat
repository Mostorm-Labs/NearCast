@echo off
setlocal
if exist "%~dp0..\tools\windows\NearCast-GStreamer-Diagnostics.exe" (
    "%~dp0..\tools\windows\NearCast-GStreamer-Diagnostics.exe" %*
) else if exist "%~dp0NearCast-GStreamer-Diagnostics.exe" (
    "%~dp0NearCast-GStreamer-Diagnostics.exe" %*
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0NearCast-GStreamer-Diagnostics.ps1" %*
)
exit /b %ERRORLEVEL%
