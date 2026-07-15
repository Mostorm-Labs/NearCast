@echo off
setlocal EnableExtensions

set "SCRIPT_DIR=%~dp0"
set "HELPER=%SCRIPT_DIR%Restart-NearCast.ps1"
if not exist "%HELPER%" (
    echo Restart-NearCast.ps1 was not found next to this bat.
    exit /b 2
)

set "NEARCAST_RESTART_ARGUMENTS=%*"
powershell -NoProfile -ExecutionPolicy Bypass -File "%HELPER%"
set "EXIT_CODE=%ERRORLEVEL%"
set "NEARCAST_RESTART_ARGUMENTS="
exit /b %EXIT_CODE%
