@echo off
setlocal EnableExtensions

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Download-NearCastScriptTools.ps1" %*
exit /b %ERRORLEVEL%
