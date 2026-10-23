@echo off
setlocal EnableExtensions DisableDelayedExpansion
rem Stable public entry. Defaults and adaptation belong to EXE / PowerShell.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Run-NearCast.ps1" %*
exit /b %ERRORLEVEL%
