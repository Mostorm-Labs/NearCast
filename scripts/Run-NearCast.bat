@echo off
setlocal EnableExtensions

rem ---------------------------------------------------------------------------
rem NearCast field launcher
rem
rem Edit the defaults below when you need a repeatable local launch profile.
rem Extra arguments passed after -r/-d are appended last, so they can override
rem these defaults without editing this file.
rem ---------------------------------------------------------------------------

set "DEFAULT_INSTALL_DIR=C:\Program Files\NearCast"

rem General/source defaults.
set "NC_SOURCE=all"
rem Unified startup selection; -protocols also selects this profile.
set "NC_PRESENTATION_PROFILE=unified"
rem Leave optional overrides empty to honor persisted settings/build defaults.
set "NC_PRESENTATION_PROTOCOLS="
set "NC_PRESENTATION_CAPACITY="
set "NC_PRESENTATION_LAYOUT="
set "NC_PRESENTATION_AUDIO_CONTROL="
set "NC_PRESENTATION_AUDIO_MIX="
set "NC_UVC_MATCH="
set "NC_UAC_MATCH="
set "NC_VIDEO_BACKEND=source-reader"
set "NC_VIDEO_FORMAT=h264"
set "NC_VIDEO_FPS=0"
set "NC_CONTROL_BIND=127.0.0.1"
set "NC_CONTROL_PORT=7020"
set "NC_PREVIEW_SINK=default"
set "NC_ENABLE_LOG=1"
set "NC_ENABLE_OVERLAY=1"

rem HID defaults.
set "NC_HID_PATH="
set "NC_HID_SERIAL="
set "NC_HID_VID=0x0581"
set "NC_HID_PID=0x2582"
set "NC_HID_USAGE_PAGE=0x0081"
set "NC_HID_USAGE=0"
set "NC_HID_REPORT_ID=0x05"
set "NC_HID_INPUT_REPORT_SIZE=0"
set "NC_HID_OUTPUT_REPORT_SIZE=0"
set "NC_HID_READ_BUFFER_SIZE=4096"
set "NC_HID_MAX_REPORTS_PER_POLL=32"
set "NC_HID_MAX_VIDEO_FRAMES=0"
set "NC_HID_FLOW_MODE=conservative"
set "NC_HID_MEDIA_DELIVERY=push"
set "NC_HID_MAX_QUEUE_LATENCY_MS=500"
set "NC_HID_CATCH_UP_RECOVERY_BUFFER_MS=20"
set "NC_HID_FPS_CAP=0"
set "NC_HID_AV_SYNC_MODE=independent"
set "NC_HID_AUDIO_SAMPLE_RATE=48000"
set "NC_HID_AUDIO_CHANNELS=1"
set "NC_HID_AUDIO_DELAY_MS=0"
set "NC_HID_H264_FEED_MODE=stream-chunk"
set "NC_HID_ENABLE_VIDEO=1"
set "NC_HID_ENABLE_AUDIO=1"
set "NC_HID_MUTED=0"
set "NC_HID_AUTO_KEYFRAME_ON_DROP=1"

rem AirPlay defaults.
set "NC_AIRPLAY_NAME="
set "NC_AIRPLAY_PIN="
set "NC_AIRPLAY_PASSWORD="
set "NC_AIRPLAY_VIDEO_SINK=d3d11videosink"
set "NC_AIRPLAY_WS_PORT=0"
set "NC_AIRPLAY_DEBUG=1"
set "NC_AIRPLAY_TRACE_PACKETS=0"

set "MODE=release"
set "TARGET_PATH="
set "ARGS_FILE="
set "USER_ARGS_FILE=%TEMP%\nearcast-run-user-args-%RANDOM%-%RANDOM%-%RANDOM%-%RANDOM%.txt"
if exist "%USER_ARGS_FILE%" del /q "%USER_ARGS_FILE%" >nul 2>nul
if defined NEARCAST_GUI_TARGET_PATH set "TARGET_PATH=%NEARCAST_GUI_TARGET_PATH%"
if defined NEARCAST_GUI_USER_ARGS_FILE if exist "%NEARCAST_GUI_USER_ARGS_FILE%" type "%NEARCAST_GUI_USER_ARGS_FILE%" > "%USER_ARGS_FILE%"

if "%~1"=="" goto :run

:parse_args
if "%~1"=="" goto :run
if /I "%~1"=="-h" goto :help
if /I "%~1"=="--help" goto :help
if /I "%~1"=="/?" goto :help
if /I "%~1"=="-r" (
    set "MODE=release"
    shift
    goto :parse_args
)
if /I "%~1"=="-d" (
    set "MODE=debug"
    shift
    goto :parse_args
)
if /I "%~1"=="-unified" (
    set "NC_PRESENTATION_PROFILE=unified"
    shift
    goto :parse_args
)
if /I "%~1"=="-legacy" (
    set "NC_PRESENTATION_PROFILE=legacy"
    shift
    goto :parse_args
)
if /I "%~1"=="-lan" (
    set "NC_CONTROL_BIND=0.0.0.0"
    shift
    goto :parse_args
)
if /I "%~1"=="-protocols" goto :parse_protocols
if /I "%~1"=="--protocols" goto :parse_protocols
if /I "%~1"=="--presentation-protocols" goto :parse_protocols
if /I "%~1"=="--profile" goto :parse_profile
if /I "%~1"=="--presentation-profile" goto :parse_profile
if /I "%~1"=="-path" (
    if "%~2"=="" (
        echo Missing value for -path.
        exit /b 1
    )
    set "TARGET_PATH=%~2"
    shift
    shift
    goto :parse_args
)
if /I "%~1"=="--path" (
    if "%~2"=="" (
        echo Missing value for --path.
        exit /b 1
    )
    set "TARGET_PATH=%~2"
    shift
    shift
    goto :parse_args
)

call :append_user_arg "%~1"
shift
goto :parse_args

:parse_profile
if "%~2"=="" (
    echo Missing profile value. Use legacy or unified.
    exit /b 1
)
set "NC_PRESENTATION_PROFILE=%~2"
shift
shift
goto :parse_args

:parse_protocols
if "%~2"=="" (
    echo Missing protocol list. Use hid,airplay,webcast or none.
    exit /b 1
)
set "NC_PRESENTATION_PROFILE=unified"
set "NC_PRESENTATION_PROTOCOLS=%~2"
shift
shift
rem cmd treats unquoted commas as batch argument separators. Collect the known
rem protocol words before returning to option parsing; quoted lists also work.
:collect_protocols
if /I "%~1"=="hid" goto :append_protocol
if /I "%~1"=="airplay" goto :append_protocol
if /I "%~1"=="webcast" goto :append_protocol
if /I "%~1"=="none" goto :append_protocol
goto :parse_args

:append_protocol
set "NC_PRESENTATION_PROTOCOLS=%NC_PRESENTATION_PROTOCOLS%,%~1"
shift
goto :collect_protocols

:run
if /I not "%NC_PRESENTATION_PROFILE%"=="legacy" if /I not "%NC_PRESENTATION_PROFILE%"=="unified" (
    echo Presentation profile must be legacy or unified.
    exit /b 1
)
if /I "%NC_PRESENTATION_PROFILE%"=="unified" if /I "%MODE%"=="debug" (
    echo Unified profile uses -r. The -d legacy HID diagnostics options are unsupported.
    exit /b 1
)
call :resolve_target
if errorlevel 1 exit /b %ERRORLEVEL%
call :resolve_launcher
if errorlevel 1 exit /b %ERRORLEVEL%
call :prepare_args_file
if errorlevel 1 exit /b %ERRORLEVEL%
call :build_default_args
if errorlevel 1 exit /b %ERRORLEVEL%
if exist "%USER_ARGS_FILE%" type "%USER_ARGS_FILE%" >> "%ARGS_FILE%"

set "PS_LAUNCHER_ARGS="
if /I "%MODE%"=="debug" (
    set "PS_LAUNCHER_ARGS=-DebugUi -HidMediaDiagnostics"
)

powershell -NoProfile -ExecutionPolicy Bypass -File "%LAUNCHER%" %PS_LAUNCHER_ARGS% -ExePath "%EXE_PATH%" -AppArgsFile "%ARGS_FILE%"
set "LAUNCH_EXIT=%ERRORLEVEL%"
if exist "%ARGS_FILE%" del /q "%ARGS_FILE%" >nul 2>nul
if exist "%USER_ARGS_FILE%" del /q "%USER_ARGS_FILE%" >nul 2>nul
exit /b %LAUNCH_EXIT%

:resolve_target
set "SCRIPT_DIR=%~dp0"
if "%TARGET_PATH%"=="" (
    set "TARGET_PATH=%DEFAULT_INSTALL_DIR%"
)

if exist "%TARGET_PATH%\" (
    set "TARGET_DIR=%TARGET_PATH%"
    set "EXE_PATH=%TARGET_PATH%\nearcast.exe"
    goto :target_resolved
)

for %%I in ("%TARGET_PATH%") do set "TARGET_EXT=%%~xI"
if /I "%TARGET_EXT%"==".exe" (
    set "EXE_PATH=%TARGET_PATH%"
    for %%I in ("%TARGET_PATH%") do set "TARGET_DIR=%%~dpI"
    goto :target_resolved
)

if exist "%TARGET_PATH%" (
    set "EXE_PATH=%TARGET_PATH%"
    for %%I in ("%TARGET_PATH%") do set "TARGET_DIR=%%~dpI"
    goto :target_resolved
)

set "TARGET_DIR=%TARGET_PATH%"
set "EXE_PATH=%TARGET_PATH%\nearcast.exe"

:target_resolved
if not exist "%EXE_PATH%" (
    echo nearcast.exe was not found: %EXE_PATH%
    echo Use -path ^<directory^> or -path ^<nearcast.exe^> to select a build/package.
    exit /b 2
)
exit /b 0

:resolve_launcher
set "LAUNCHER=%TARGET_DIR%\Run-nearcast-Diagnostics.ps1"
if exist "%LAUNCHER%" exit /b 0

set "LAUNCHER=%SCRIPT_DIR%Run-nearcast-Diagnostics.ps1"
if exist "%LAUNCHER%" exit /b 0

set "LAUNCHER=%SCRIPT_DIR%scripts\Run-nearcast-Diagnostics.ps1"
if exist "%LAUNCHER%" exit /b 0

echo Run-nearcast-Diagnostics.ps1 was not found next to the target, next to this bat, or under scripts\.
exit /b 2

:build_default_args
if "%NC_ENABLE_LOG%"=="1" call :append_default_flag "--log"
call :append_default_value "--control-bind" "%NC_CONTROL_BIND%"
call :append_default_value "--control-port" "%NC_CONTROL_PORT%"
if /I "%NC_PRESENTATION_PROFILE%"=="unified" goto :build_unified_args
call :append_default_value "--profile" "legacy"
call :append_default_value "--source" "%NC_SOURCE%"
if not "%NC_UVC_MATCH%"=="" call :append_default_value "--uvc-match" "%NC_UVC_MATCH%"
if not "%NC_UAC_MATCH%"=="" call :append_default_value "--uac-match" "%NC_UAC_MATCH%"
call :append_default_value "--video-backend" "%NC_VIDEO_BACKEND%"
call :append_default_value "--video-format" "%NC_VIDEO_FORMAT%"
call :append_default_value "--video-fps" "%NC_VIDEO_FPS%"
call :append_default_value "--preview-sink" "%NC_PREVIEW_SINK%"
if "%NC_ENABLE_OVERLAY%"=="0" call :append_default_flag "--no-overlay"

if not "%NC_HID_PATH%"=="" call :append_default_value "--hid-path" "%NC_HID_PATH%"
if not "%NC_HID_SERIAL%"=="" call :append_default_value "--hid-serial" "%NC_HID_SERIAL%"
call :append_default_value "--hid-vid" "%NC_HID_VID%"
call :append_default_value "--hid-pid" "%NC_HID_PID%"
call :append_default_value "--hid-usage-page" "%NC_HID_USAGE_PAGE%"
call :append_default_value "--hid-usage" "%NC_HID_USAGE%"
call :append_default_value "--hid-report-id" "%NC_HID_REPORT_ID%"
call :append_default_value "--hid-input-report-size" "%NC_HID_INPUT_REPORT_SIZE%"
call :append_default_value "--hid-output-report-size" "%NC_HID_OUTPUT_REPORT_SIZE%"
call :append_default_value "--hid-read-buffer-size" "%NC_HID_READ_BUFFER_SIZE%"
call :append_default_value "--hid-max-reports-per-poll" "%NC_HID_MAX_REPORTS_PER_POLL%"
call :append_default_value "--hid-max-video-frames" "%NC_HID_MAX_VIDEO_FRAMES%"
call :append_default_value "--hid-flow-mode" "%NC_HID_FLOW_MODE%"
call :append_default_value "--hid-media-delivery" "%NC_HID_MEDIA_DELIVERY%"
call :append_default_value "--hid-max-queue-latency-ms" "%NC_HID_MAX_QUEUE_LATENCY_MS%"
call :append_default_value "--hid-catch-up-recovery-buffer-ms" "%NC_HID_CATCH_UP_RECOVERY_BUFFER_MS%"
call :append_default_value "--hid-fps-cap" "%NC_HID_FPS_CAP%"
call :append_default_value "--hid-av-sync-mode" "%NC_HID_AV_SYNC_MODE%"
call :append_default_value "--hid-audio-sample-rate" "%NC_HID_AUDIO_SAMPLE_RATE%"
call :append_default_value "--hid-audio-channels" "%NC_HID_AUDIO_CHANNELS%"
call :append_default_value "--hid-audio-delay-ms" "%NC_HID_AUDIO_DELAY_MS%"
call :append_default_value "--hid-h264-feed-mode" "%NC_HID_H264_FEED_MODE%"
if "%NC_HID_ENABLE_VIDEO%"=="0" call :append_default_flag "--hid-no-video"
if "%NC_HID_ENABLE_AUDIO%"=="0" call :append_default_flag "--hid-no-audio"
if "%NC_HID_MUTED%"=="1" call :append_default_flag "--hid-muted"
if "%NC_HID_AUTO_KEYFRAME_ON_DROP%"=="1" call :append_default_flag "--hid-auto-keyframe-on-drop"

if not "%NC_AIRPLAY_NAME%"=="" call :append_default_value "--airplay-name" "%NC_AIRPLAY_NAME%"
if not "%NC_AIRPLAY_PIN%"=="" call :append_default_value "--airplay-pin" "%NC_AIRPLAY_PIN%"
if not "%NC_AIRPLAY_PASSWORD%"=="" call :append_default_value "--airplay-password" "%NC_AIRPLAY_PASSWORD%"
call :append_default_value "--airplay-video-sink" "%NC_AIRPLAY_VIDEO_SINK%"
call :append_default_value "--airplay-ws-port" "%NC_AIRPLAY_WS_PORT%"
if "%NC_AIRPLAY_DEBUG%"=="1" call :append_default_flag "--airplay-debug"
if "%NC_AIRPLAY_TRACE_PACKETS%"=="1" call :append_default_flag "--airplay-trace-packets"
exit /b 0

:build_unified_args
call :append_default_value "--profile" "unified"
if not "%NC_PRESENTATION_PROTOCOLS%"=="" call :append_default_value "--protocols" "%NC_PRESENTATION_PROTOCOLS%"
if not "%NC_PRESENTATION_CAPACITY%"=="" call :append_default_value "--capacity" "%NC_PRESENTATION_CAPACITY%"
if not "%NC_PRESENTATION_LAYOUT%"=="" call :append_default_value "--layout" "%NC_PRESENTATION_LAYOUT%"
if not "%NC_PRESENTATION_AUDIO_CONTROL%"=="" call :append_default_value "--audio-control" "%NC_PRESENTATION_AUDIO_CONTROL%"
if not "%NC_PRESENTATION_AUDIO_MIX%"=="" call :append_default_value "--audio-mix" "%NC_PRESENTATION_AUDIO_MIX%"
if not "%NC_AIRPLAY_NAME%"=="" call :append_default_value "--airplay-name" "%NC_AIRPLAY_NAME%"
rem Legacy capture, --source and native debug defaults are deliberately omitted.
rem Explicit extra args are still appended last; --airplay-password requests a
rem per-connection random password when no fixed password value follows it.
exit /b 0

:prepare_args_file
set "ARGS_FILE=%TEMP%\nearcast-run-args-%RANDOM%-%RANDOM%-%RANDOM%-%RANDOM%.txt"
if exist "%ARGS_FILE%" del /q "%ARGS_FILE%" >nul 2>nul
exit /b 0

:append_default_flag
call :write_arg_to_file "%ARGS_FILE%" "%~1"
exit /b 0

:append_default_value
call :write_arg_to_file "%ARGS_FILE%" "%~1"
call :write_arg_to_file "%ARGS_FILE%" "%~2"
exit /b 0

:append_user_arg
call :write_arg_to_file "%USER_ARGS_FILE%" "%~1"
exit /b 0

:write_arg_to_file
setlocal EnableDelayedExpansion
set "OUT_FILE=%~1"
set "OUT_ARG=%~2"
>>"!OUT_FILE!" echo(!OUT_ARG!
endlocal
exit /b 0

:help
call :print_usage
exit /b 0

:print_usage
echo Usage:
echo   Run-NearCast.bat -r [-path ^<dir^|nearcast.exe^>] [nearcast args...]
echo   Run-NearCast.bat -legacy -d [-path ^<dir^|nearcast.exe^>] [nearcast args...]
echo   Run-NearCast.bat -r [-protocols hid,airplay,webcast^|none] [-path ^<dir^|exe^>]
echo.
echo Modes:
echo   Default: Unified shared multi-source host; no legacy capture defaults.
echo   -r    Regular field run.
echo   -d    Legacy deep diagnostics; requires -legacy.
echo   -unified  Explicitly select the default Unified profile.
echo   -legacy   Select the original host and its capture/diagnostic defaults.
echo   -protocols ^<list^|none^>  Select enabled receivers and Unified profile.
echo   -lan  Allow control from other computers; default stays local-only.
echo.
echo Target:
echo   -path ^<dir^|exe^>  Launch nearcast.exe from a package/build directory or exe path.
echo                       Default: C:\Program Files\NearCast\nearcast.exe
echo.
echo Notes:
echo   Extra NearCast args are appended last and can override defaults above.
echo   Edit the NC_* variables at the top of this file for a persistent profile.
echo.
echo Key defaults:
echo   --profile unified --control-bind 127.0.0.1 --control-port 7020
echo   Unsaved Unified defaults: capacity 1, layout auto-fit-content, audio manual/exclusive.
echo   Saved settings are honored unless explicitly overridden.
echo   AirPlay name auto-generated as nearcast-XXXX using [0-9a-z] unless NC_AIRPLAY_NAME is set.
echo.
echo Examples:
echo   Run-NearCast.bat -r
echo   Run-NearCast.bat -legacy -r -path build\Release --source hid
echo   Run-NearCast.bat -legacy -d -path build\Debug --hid-av-sync-mode audio-master
echo   Run-NearCast.bat -r -protocols airplay,webcast --airplay-password
echo   Run-NearCast.bat -r -protocols hid
echo   Run-NearCast.bat -r -protocols none
echo   Run-NearCast.bat -r -lan -protocols "hid,airplay,webcast" --airplay-password
exit /b 0
