cmake_minimum_required(VERSION 3.21)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(nearcast LANGUAGES C CXX)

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

execute_process(
    COMMAND git describe --tags --always --dirty
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE NEARCAST_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)

if(NOT NEARCAST_VERSION)
    set(NEARCAST_VERSION "unknown")
endif()

string(TIMESTAMP NEARCAST_BUILD_TIME_UTC "%Y-%m-%dT%H:%M:%SZ" UTC)

set(AXTP_CPP_RUNTIME_BUILD_SDK ON CACHE BOOL "" FORCE)
set(AXTP_CPP_RUNTIME_BUILD_TOOLS ON CACHE BOOL "" FORCE)
set(AXTP_CPP_RUNTIME_BUILD_MEDIAHOST OFF CACHE BOOL "" FORCE)
set(AXTP_CPP_RUNTIME_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(AXTP_CPP_RUNTIME_BUILD_CONFORMANCE OFF CACHE BOOL "" FORCE)
set(AXTP_CPP_RUNTIME_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(AXTP_BUILD_JSON_RPC ON CACHE BOOL "" FORCE)
set(AXTP_BUILD_OPTIONAL_TRANSPORTS ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/axtp-cpp-runtime)

option(NEARCAST_ENABLE_AIRPLAY_UXPLAY "Build the in-process UxPlay AirPlay receiver integration." OFF)
if(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    set(_airplay_missing_deps "")

    set(_gstreamer_root "$ENV{GSTREAMER_1_0_ROOT_MSVC_X86_64}")
    if(_gstreamer_root AND EXISTS "${_gstreamer_root}/lib/pkgconfig/gstreamer-1.0.pc")
        set(ENV{PKG_CONFIG_PATH} "${_gstreamer_root}/lib/pkgconfig;$ENV{PKG_CONFIG_PATH}")
        if(NOT PKG_CONFIG_EXECUTABLE)
            find_program(PKG_CONFIG_EXECUTABLE
                NAMES pkg-config pkgconf
                HINTS "${_gstreamer_root}/bin"
                NO_DEFAULT_PATH
            )
        endif()
    endif()

    find_package(PkgConfig QUIET)

    set(_gstreamer_found FALSE)
    if(PkgConfig_FOUND)
        pkg_check_modules(GSTREAMER_RENDERER QUIET IMPORTED_TARGET
            gstreamer-1.0>=1.4
            gstreamer-sdp-1.0>=1.4
            gstreamer-video-1.0>=1.4
            gstreamer-app-1.0>=1.4
        )
        if(GSTREAMER_RENDERER_FOUND)
            set(_gstreamer_found TRUE)
        endif()
        pkg_check_modules(GSTREAMER_D3D11 QUIET IMPORTED_TARGET gstreamer-d3d11-1.0>=1.22)
    endif()
    if(NOT _gstreamer_found)
        list(APPEND _airplay_missing_deps "GStreamer MSVC SDK: set GSTREAMER_1_0_ROOT_MSVC_X86_64 to the SDK root or expose gstreamer-1.0/gstreamer-sdp-1.0/gstreamer-video-1.0/gstreamer-app-1.0 through PKG_CONFIG_PATH")
    endif()

    find_package(OpenSSL 1.1.1 QUIET)
    if(NOT OpenSSL_FOUND)
        list(APPEND _airplay_missing_deps "OpenSSL: install with vcpkg or provide a CMake package")
    endif()

    find_package(libplist CONFIG QUIET)
    find_package(unofficial-libplist CONFIG QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBPLIST QUIET IMPORTED_TARGET libplist-2.0)
        if(NOT LIBPLIST_FOUND)
            pkg_check_modules(LIBPLIST QUIET IMPORTED_TARGET plist-2.0)
        endif()
    endif()
    if(NOT libplist_FOUND AND NOT unofficial-libplist_FOUND AND NOT LIBPLIST_FOUND)
        list(APPEND _airplay_missing_deps "libplist: install with vcpkg/CMake package or provide pkg-config metadata")
    endif()

    set(DNSSD_ROOT_DIR "" CACHE PATH "Path to Apple Bonjour SDK")
    set(_dnssd_found FALSE)
    foreach(_dnssd_root IN ITEMS "${DNSSD_ROOT_DIR}" "C:/Program Files/Bonjour SDK")
        if(_dnssd_root AND EXISTS "${_dnssd_root}/Include/dns_sd.h" AND EXISTS "${_dnssd_root}/Lib/x64/dnssd.lib")
            set(NEARCAST_DNSSD_INCLUDE_DIR "${_dnssd_root}/Include")
            set(NEARCAST_DNSSD_LIBRARY "${_dnssd_root}/Lib/x64/dnssd.lib")
            set(_dnssd_found TRUE)
        endif()
    endforeach()
    if(NOT _dnssd_found)
        list(APPEND _airplay_missing_deps "Bonjour SDK: set DNSSD_ROOT_DIR or install to C:/Program Files/Bonjour SDK")
    endif()

    if(_airplay_missing_deps)
        string(REPLACE ";" "\n  - " _airplay_missing_text "${_airplay_missing_deps}")
        message(FATAL_ERROR "AirPlay/UxPlay dependencies are missing:\n  - ${_airplay_missing_text}")
    endif()

    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NearcastUxPlay.cmake)
endif()

add_executable(nearcast WIN32
    src/main.cpp
    src/EarlyDiagnostics.cpp
    src/Log.cpp
    src/App.cpp
    src/airplay/AirPlayReceiverHost.cpp
    src/MainWindow.cpp
    src/hid/HidAxtpRuntimeHost.cpp
    src/media/MediaCore.cpp
    src/media/render/win32/MediaRenderHost.cpp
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
    NEARCAST_VERSION=L"${NEARCAST_VERSION}"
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
    axtp_stream
    axtp_media_profile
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

if(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    target_compile_definitions(nearcast PRIVATE NEARCAST_ENABLE_AIRPLAY_UXPLAY=1)
    target_link_libraries(nearcast PRIVATE nearcast_uxplay_runtime)
endif()

enable_testing()

add_executable(HidAxtpProtocolTest
    tests/hid_axtp_protocol_test.cpp
)

target_compile_features(HidAxtpProtocolTest PRIVATE cxx_std_17)
target_link_libraries(HidAxtpProtocolTest PRIVATE
    axtp_sdk
    axtp_media_profile
)

add_test(NAME HidAxtpProtocolTest COMMAND HidAxtpProtocolTest)

add_executable(HidAxtpWebSocketControlTest
    tests/hid_axtp_websocket_control_test.cpp
)

target_compile_features(HidAxtpWebSocketControlTest PRIVATE cxx_std_17)
target_include_directories(HidAxtpWebSocketControlTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(HidAxtpWebSocketControlTest PRIVATE
    axtp_sdk
    axtp_media_profile
)

add_test(NAME HidAxtpWebSocketControlTest COMMAND HidAxtpWebSocketControlTest)
