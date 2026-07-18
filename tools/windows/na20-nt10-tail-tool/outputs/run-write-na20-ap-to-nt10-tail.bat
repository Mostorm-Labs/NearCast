@echo off
setlocal

set "SCRIPT_DIR=%~dp0"
set "PS_SCRIPT=%SCRIPT_DIR%write-na20-ap-to-nt10-tail.ps1"

if not exist "%PS_SCRIPT%" (
    echo ERROR: PowerShell script not found:
    echo        "%PS_SCRIPT%"
    exit /b 1
)

echo Running NA20 to NT10 tail configuration...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%PS_SCRIPT%" %*
set "EXIT_CODE=%ERRORLEVEL%"

if not "%EXIT_CODE%"=="0" (
    echo.
    echo FAILED. Exit code: %EXIT_CODE%
) else (
    echo.
    echo SUCCESS.
)

exit /b %EXIT_CODE%
