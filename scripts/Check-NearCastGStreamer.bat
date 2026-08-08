@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Check-NearCastGStreamer.ps1" %*
exit /b %ERRORLEVEL%
