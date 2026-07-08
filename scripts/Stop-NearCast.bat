@echo off
setlocal EnableExtensions

set "SCRIPT_DIR=%~dp0"
set "LAUNCHER=%SCRIPT_DIR%Stop-NearCast.ps1"
if not exist "%LAUNCHER%" (
    echo Stop-NearCast.ps1 was not found next to this bat.
    exit /b 2
)

powershell -NoProfile -ExecutionPolicy Bypass -File "%LAUNCHER%" %*
exit /b %ERRORLEVEL%
