cmake_minimum_required(VERSION 3.21)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(nearcast LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "nearcast is a Windows-only PoC. Configure it on Windows 10/11 with Visual Studio 2022.")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE NEARCAST_GIT_SHA
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)

if(NOT NEARCAST_GIT_SHA)
    set(NEARCAST_GIT_SHA "unknown")
endif()

string(TIMESTAMP NEARCAST_BUILD_TIME_UTC "%Y-%m-%dT%H:%M:%SZ" UTC)

set(AXTP_CORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(AXTP_SDK_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(AXTP_BUILD_JSON_RPC ON CACHE BOOL "" FORCE)
set(AXTP_BUILD_OPTIONAL_TRANSPORTS ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/axtp-cpp-runtime/sdk)
add_subdirectory(third_party/axtp-cpp-runtime/tools/axtp-mediahost)

add_executable(nearcast WIN32
    src/main.cpp
    src/EarlyDiagnostics.cpp
    src/Log.cpp
    src/App.cpp
    src/MainWindow.cpp
    src/hid/HidAxtpControlBridge.cpp
    src/hid/HidAxtpRuntimeHost.cpp
    src/media/MediaCore.cpp
    src/device/UvcDeviceEnumerator.cpp
    src/device/UacDeviceEnumerator.cpp
    src/video/MfCapturePreviewPlayer.cpp
    src/video/SourceReaderD3D11Player.cpp
    src/video/SelfTestVideoPlayer.cpp
    src/audio/WasapiPcmRelay.cpp
    src/ui/OverlayControls.cpp
)

target_compile_features(nearcast PRIVATE cxx_std_17)

set_property(TARGET nearcast PROPERTY
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

target_compile_options(nearcast PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/bigobj>
    $<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/Zi>
)

target_link_options(nearcast PRIVATE
    $<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/DEBUG:FULL>
)

target_compile_definitions(nearcast PRIVATE
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    NEARCAST_GIT_SHA=L"${NEARCAST_GIT_SHA}"
    NEARCAST_BUILD_TIME_UTC=L"${NEARCAST_BUILD_TIME_UTC}"
)

target_include_directories(nearcast PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(nearcast PRIVATE
    axtp_sdk
    axtp_json_rpc
    axtp_transport_hidapi
    axtp_transport_websocket_ix
    axtp_mediahost_protocol
    axtp_mediahost_render_win32
    mfplat
    mf
    mfreadwrite
    mfuuid
    wmcodecdspuuid
    d3d11
    dxgi
    user32
    gdi32
    gdiplus
    ole32
    oleaut32
    uuid
    avrt
    mmdevapi
    propsys
    shell32
)

enable_testing()

add_executable(HidAxtpProtocolTest
    tests/hid_axtp_protocol_test.cpp
)

target_compile_features(HidAxtpProtocolTest PRIVATE cxx_std_17)
target_link_libraries(HidAxtpProtocolTest PRIVATE
    axtp_sdk
    axtp_mediahost_protocol
)

add_test(NAME HidAxtpProtocolTest COMMAND HidAxtpProtocolTest)

add_executable(HidAxtpWebSocketControlTest
    tests/hid_axtp_websocket_control_test.cpp
    src/hid/HidAxtpControlBridge.cpp
)

target_compile_features(HidAxtpWebSocketControlTest PRIVATE cxx_std_17)
target_include_directories(HidAxtpWebSocketControlTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(HidAxtpWebSocketControlTest PRIVATE
    axtp_sdk
    axtp_mediahost_protocol
)

add_test(NAME HidAxtpWebSocketControlTest COMMAND HidAxtpWebSocketControlTest)
