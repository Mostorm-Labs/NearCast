@echo off
setlocal EnableExtensions

set "SCRIPT_DIR=%~dp0"
set "HELPER=%SCRIPT_DIR%InstallRun-NearCast.ps1"
if not exist "%HELPER%" (
    echo InstallRun-NearCast.ps1 was not found next to this bat.
    exit /b 2
)

set "NEARCAST_INSTALLRUN_ARGUMENTS=%*"
powershell -NoProfile -ExecutionPolicy Bypass -File "%HELPER%"
set "EXIT_CODE=%ERRORLEVEL%"
set "NEARCAST_INSTALLRUN_ARGUMENTS="
exit /b %EXIT_CODE%
