@echo off
setlocal

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-NearCast.ps1" %*
set "EXIT_CODE=%ERRORLEVEL%"
echo.
echo Exit code: %EXIT_CODE%
pause
exit /b %EXIT_CODE%
