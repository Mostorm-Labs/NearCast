cmake_minimum_required(VERSION 3.21)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(nearcast LANGUAGES C CXX RC)

if(NOT WIN32)
    message(FATAL_ERROR "nearcast is a Windows-only PoC. Configure it on Windows 10/11 with Visual Studio 2022.")
endif()

# Some recent GStreamer MSVC SDK pkg-config files retain a legacy generated
# include directory (lib/gstreamer-1.0/include) even though the generated
# headers are shipped under include/gstreamer-1.0.  CMake rejects an imported
# target when any INTERFACE_INCLUDE_DIRECTORIES entry does not exist, so
# sanitize pkg-config targets after probing while retaining generator
# expressions for package layouts that resolve their paths at generate time.
function(nearcast_filter_existing_include_dirs target_name)
    if(NOT TARGET "${target_name}")
        return()
    endif()

    get_target_property(_nearcast_include_dirs
        "${target_name}" INTERFACE_INCLUDE_DIRECTORIES)
    if(NOT _nearcast_include_dirs OR
            _nearcast_include_dirs STREQUAL "_nearcast_include_dirs-NOTFOUND")
        return()
    endif()

    set(_nearcast_existing_include_dirs "")
    foreach(_nearcast_include_dir IN LISTS _nearcast_include_dirs)
        if(_nearcast_include_dir MATCHES "^\\$<" OR
                EXISTS "${_nearcast_include_dir}")
            list(APPEND _nearcast_existing_include_dirs
                "${_nearcast_include_dir}")
        else()
            message(STATUS
                "Ignoring missing include directory from ${target_name}: "
                "${_nearcast_include_dir}")
        endif()
    endforeach()
    set_property(TARGET "${target_name}" PROPERTY
        INTERFACE_INCLUDE_DIRECTORIES "${_nearcast_existing_include_dirs}")
endfunction()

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

set(NEARCAST_BUILD_VERSION "" CACHE STRING "Already allocated X.Y.Z.Build; must match build-version.json")
find_program(NEARCAST_NODE_EXECUTABLE NAMES node REQUIRED)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/build-version.json" _nearcast_build_counter)
string(JSON _nearcast_logical GET "${_nearcast_build_counter}" logicalVersion)
string(JSON _nearcast_build GET "${_nearcast_build_counter}" build)
set(NEARCAST_VERSION "${_nearcast_logical}.${_nearcast_build}")

# Keep the dependency provenance visible in the product diagnostics.  These
# are build-time gitlink revisions, not runtime dependencies on git or on the
# lower-layer headers.  A source archive or an uninitialized submodule falls
# back to "unknown" and remains buildable.
execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/uxplay
    OUTPUT_VARIABLE NEARCAST_UXPLAY_GIT_SHA
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT NEARCAST_UXPLAY_GIT_SHA)
    set(NEARCAST_UXPLAY_GIT_SHA "unknown")
endif()

execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/axent
    OUTPUT_VARIABLE NEARCAST_AXENT_GIT_SHA
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT NEARCAST_AXENT_GIT_SHA)
    set(NEARCAST_AXENT_GIT_SHA "unknown")
endif()

execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/axent/third_party/axtp-cpp-runtime
    OUTPUT_VARIABLE NEARCAST_AXTP_RUNTIME_GIT_SHA
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT NEARCAST_AXTP_RUNTIME_GIT_SHA)
    set(NEARCAST_AXTP_RUNTIME_GIT_SHA "unknown")
endif()

message(STATUS "NearCast dependency commits: uxplay=${NEARCAST_UXPLAY_GIT_SHA}, axent=${NEARCAST_AXENT_GIT_SHA}, runtime=${NEARCAST_AXTP_RUNTIME_GIT_SHA}")

set(NEARCAST_VERSION_MAJOR 0)
set(NEARCAST_VERSION_MINOR 1)
set(NEARCAST_VERSION_PATCH 0)
set(NEARCAST_VERSION_BUILD 0)
if(NEARCAST_VERSION MATCHES "^[vV]?([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    set(NEARCAST_VERSION_MAJOR "${CMAKE_MATCH_1}")
    set(NEARCAST_VERSION_MINOR "${CMAKE_MATCH_2}")
    set(NEARCAST_VERSION_PATCH "${CMAKE_MATCH_3}")
    if(NEARCAST_VERSION MATCHES "^[vV]?[0-9]+\\.[0-9]+\\.[0-9]+\\.([0-9]+)$")
        set(NEARCAST_VERSION_BUILD "${CMAKE_MATCH_1}")
    endif()
elseif(NEARCAST_VERSION MATCHES "([0-9]+)")
    set(NEARCAST_VERSION_MAJOR "${CMAKE_MATCH_1}")
endif()
set(NEARCAST_RC_FILE_VERSION "${NEARCAST_VERSION_MAJOR},${NEARCAST_VERSION_MINOR},${NEARCAST_VERSION_PATCH},${NEARCAST_VERSION_BUILD}")
set(NEARCAST_RC_PRODUCT_VERSION "${NEARCAST_RC_FILE_VERSION}")
set(NEARCAST_RC_FILE_VERSION_STRING "${NEARCAST_VERSION_MAJOR}.${NEARCAST_VERSION_MINOR}.${NEARCAST_VERSION_PATCH}.${NEARCAST_VERSION_BUILD}")
set(NEARCAST_RC_STRING_VERSION "${NEARCAST_VERSION}")
set(NEARCAST_ICON_APP "${CMAKE_CURRENT_SOURCE_DIR}/resources/nearcast-app.ico")
set(NEARCAST_ICON_TASKBAR_LIGHT "${CMAKE_CURRENT_SOURCE_DIR}/resources/nearcast-taskbar-light.ico")
set(NEARCAST_ICON_TASKBAR_DARK "${CMAKE_CURRENT_SOURCE_DIR}/resources/nearcast-taskbar-dark.ico")
foreach(_nearcast_icon_file IN ITEMS
        "${NEARCAST_ICON_APP}"
        "${NEARCAST_ICON_TASKBAR_LIGHT}"
        "${NEARCAST_ICON_TASKBAR_DARK}")
    if(NOT EXISTS "${_nearcast_icon_file}")
        message(FATAL_ERROR "NearCast icon resource is missing: ${_nearcast_icon_file}")
    endif()
endforeach()

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/src/nearcast.rc.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/nearcast.rc
    @ONLY
)
set(SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(BINARY_ROOT "${CMAKE_CURRENT_BINARY_DIR}")
set(NODE_EXECUTABLE "${NEARCAST_NODE_EXECUTABLE}")
set(ASSIGNED_VERSION "${NEARCAST_BUILD_VERSION}")
include(cmake/UpdateBuildVersion.cmake)
add_custom_target(nearcast_build_version
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DBINARY_ROOT=${CMAKE_CURRENT_BINARY_DIR}" "-DNODE_EXECUTABLE=${NEARCAST_NODE_EXECUTABLE}"
        "-DASSIGNED_VERSION=${NEARCAST_BUILD_VERSION}" -DALLOCATE=ON
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/UpdateBuildVersion.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/nearcast-build-version.h"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/nearcast.rc" "${CMAKE_CURRENT_BINARY_DIR}/generated/build-version.json"
    COMMENT "Allocating NearCast file build counter" VERBATIM)

string(TIMESTAMP NEARCAST_BUILD_TIME_UTC "%Y-%m-%dT%H:%M:%SZ" UTC)

set(NEARCAST_ENABLE_AXENT_EMBEDDED ON CACHE BOOL "Build the experimental embedded Axent source provider.")

if(NOT NEARCAST_ENABLE_AXENT_EMBEDDED)
    message(FATAL_ERROR "NearCast production HID requires NEARCAST_ENABLE_AXENT_EMBEDDED=ON.")
endif()

set(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS ON CACHE BOOL "" FORCE)
set(AXENT_USE_EXTERNAL_AXTP_RUNTIME OFF CACHE BOOL "" FORCE)
set(AXENT_BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/axent EXCLUDE_FROM_ALL)
if(NOT TARGET axent::libaxent)
    message(FATAL_ERROR "NearCast expected axent::libaxent after adding third_party/axent.")
endif()
if(NOT TARGET axent::axtp_control_endpoint)
    message(FATAL_ERROR "NearCast expected Axent to provide its AXTP control endpoint.")
endif()
if(NOT TARGET axent::control_contract)
    message(FATAL_ERROR "NearCast expected Axent to provide its public control status contract.")
endif()

option(NEARCAST_ENABLE_HID_GSTREAMER
    "Build the GStreamer D3D11 HID render backend."
    OFF)
set(NEARCAST_HID_GSTREAMER_ENABLED FALSE)
set(NEARCAST_HID_GSTREAMER_BIN_DIR "")
set(NEARCAST_HID_GSTREAMER_PLUGIN_DIR "")
set(NEARCAST_HID_GSTREAMER_SCANNER "")

# HID's GStreamer SDK is intentionally independent from AirPlay/UxPlay.  An
# explicit HID opt-in requires the 1.22+ development SDK at configure time;
# the normal OFF build retains the MF backend and does not need pkg-config or
# any GStreamer headers/libraries.
if(NEARCAST_ENABLE_HID_GSTREAMER)
    set(GSTREAMER_1_0_ROOT_MSVC_X86_64 "" CACHE PATH
        "Path to the GStreamer MSVC x86_64 SDK root")
    get_filename_component(_nearcast_source_parent
        "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    set(_nearcast_hid_gstreamer_candidates "")
    if(GSTREAMER_1_0_ROOT_MSVC_X86_64)
        list(APPEND _nearcast_hid_gstreamer_candidates
            "${GSTREAMER_1_0_ROOT_MSVC_X86_64}")
    endif()
    if(DEFINED ENV{GSTREAMER_1_0_ROOT_MSVC_X86_64})
        list(APPEND _nearcast_hid_gstreamer_candidates
            "$ENV{GSTREAMER_1_0_ROOT_MSVC_X86_64}")
    endif()

    # When an explicit SDK root does not resolve, honor the caller's pkg-config
    # search paths before the repository/developer fallbacks below.  Otherwise
    # a machine-local D:/GitDeps (or C:/gstreamer) installation can silently
    # win over the SDK the caller selected with PKG_CONFIG_PATH.  Both
    # variables are accepted because PKG_CONFIG_LIBDIR may be used to make the
    # search hermetic on Windows; a valid explicit cache/environment root still
    # remains first in the candidate list.
    set(_nearcast_hid_pkg_config_hint_paths "")
    set(_nearcast_hid_pkg_config_roots "")
    if(DEFINED ENV{PKG_CONFIG_PATH} AND
            NOT "$ENV{PKG_CONFIG_PATH}" STREQUAL "")
        list(APPEND _nearcast_hid_pkg_config_hint_paths
            "$ENV{PKG_CONFIG_PATH}")
    endif()
    if(DEFINED ENV{PKG_CONFIG_LIBDIR} AND
            NOT "$ENV{PKG_CONFIG_LIBDIR}" STREQUAL "")
        list(APPEND _nearcast_hid_pkg_config_hint_paths
            "$ENV{PKG_CONFIG_LIBDIR}")
    endif()
    foreach(_nearcast_hid_pkg_config_dir
            IN LISTS _nearcast_hid_pkg_config_hint_paths)
        if(EXISTS "${_nearcast_hid_pkg_config_dir}/gstreamer-1.0.pc")
            get_filename_component(_nearcast_hid_pkg_config_dir_absolute
                "${_nearcast_hid_pkg_config_dir}" ABSOLUTE)
            get_filename_component(_nearcast_hid_pkg_lib_dir
                "${_nearcast_hid_pkg_config_dir_absolute}" DIRECTORY)
            get_filename_component(_nearcast_hid_pkg_root
                "${_nearcast_hid_pkg_lib_dir}" DIRECTORY)
            list(APPEND _nearcast_hid_gstreamer_candidates
                "${_nearcast_hid_pkg_root}")
            list(APPEND _nearcast_hid_pkg_config_roots
                "${_nearcast_hid_pkg_root}")
        endif()
    endforeach()

    list(APPEND _nearcast_hid_gstreamer_candidates
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prebuilt/airplay/gstreamer/1.0/msvc_x86_64"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prebuilt/airplay/gstreamer/msvc_x86_64"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prebuilt/airplay/gstreamer"
        "C:/gstreamer/1.0/msvc_x86_64"
        "D:/GitDeps/gstreamer/1.0/msvc_x86_64"
        "${_nearcast_source_parent}/gstreamer/1.0/msvc_x86_64"
        "${_nearcast_source_parent}/deps/gstreamer/1.0/msvc_x86_64"
    )

    set(_nearcast_hid_gstreamer_root "")
    set(_nearcast_hid_gstreamer_root_source "configured-candidate")
    foreach(_nearcast_hid_gstreamer_candidate
            IN LISTS _nearcast_hid_gstreamer_candidates)
        if(NOT _nearcast_hid_gstreamer_root AND
                EXISTS "${_nearcast_hid_gstreamer_candidate}/lib/pkgconfig/gstreamer-1.0.pc")
            get_filename_component(_nearcast_hid_gstreamer_root
                "${_nearcast_hid_gstreamer_candidate}" ABSOLUTE)
        endif()
    endforeach()
    if(_nearcast_hid_gstreamer_root AND _nearcast_hid_pkg_config_roots)
        list(FIND _nearcast_hid_pkg_config_roots
            "${_nearcast_hid_gstreamer_root}" _nearcast_hid_pkg_root_index)
        if(NOT _nearcast_hid_pkg_root_index EQUAL -1)
            set(_nearcast_hid_gstreamer_root_source "PKG_CONFIG_PATH")
        endif()
    endif()

    if(_nearcast_hid_gstreamer_root)
        set(GSTREAMER_1_0_ROOT_MSVC_X86_64
            "${_nearcast_hid_gstreamer_root}" CACHE PATH
            "Path to the GStreamer MSVC x86_64 SDK root" FORCE)
        set(_nearcast_hid_pkg_config_path
            "${_nearcast_hid_gstreamer_root}/lib/pkgconfig")
        if(DEFINED ENV{PKG_CONFIG_PATH} AND NOT "$ENV{PKG_CONFIG_PATH}" STREQUAL "")
            set(_nearcast_hid_pkg_config_path
                "${_nearcast_hid_pkg_config_path};$ENV{PKG_CONFIG_PATH}")
        endif()
        set(ENV{PKG_CONFIG_PATH} "${_nearcast_hid_pkg_config_path}")
        if(NOT PKG_CONFIG_EXECUTABLE)
            find_program(PKG_CONFIG_EXECUTABLE
                NAMES pkg-config pkgconf
                HINTS "${_nearcast_hid_gstreamer_root}/bin"
                NO_DEFAULT_PATH
            )
        endif()
    endif()

    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(GSTREAMER_HID QUIET IMPORTED_TARGET
            gstreamer-1.0>=1.22
            gstreamer-video-1.0>=1.22
            gstreamer-app-1.0>=1.22
            gstreamer-audio-1.0>=1.22
            gstreamer-d3d11-1.0>=1.22
        )
        nearcast_filter_existing_include_dirs(PkgConfig::GSTREAMER_HID)
    endif()

    # pkg-config is allowed to be the only SDK hint.  In that case the module
    # probe succeeds, but the candidate-root scan above has no opportunity to
    # populate the runtime paths compiled into NearCast.  Recover the Windows
    # SDK root from the module's expanded prefix (or, for older pkg-config
    # files, from its libdir) before publishing the backend as enabled.
    if(GSTREAMER_HID_FOUND AND NOT _nearcast_hid_gstreamer_root)
        set(_nearcast_hid_pkg_prefix_candidates "")
        if(DEFINED GSTREAMER_HID_gstreamer-1.0_PREFIX AND
                NOT "${GSTREAMER_HID_gstreamer-1.0_PREFIX}" STREQUAL "")
            list(APPEND _nearcast_hid_pkg_prefix_candidates
                "${GSTREAMER_HID_gstreamer-1.0_PREFIX}")
        endif()
        if(DEFINED GSTREAMER_HID_gstreamer-1.0_LIBDIR AND
                NOT "${GSTREAMER_HID_gstreamer-1.0_LIBDIR}" STREQUAL "")
            get_filename_component(_nearcast_hid_lib_prefix
                "${GSTREAMER_HID_gstreamer-1.0_LIBDIR}" DIRECTORY)
            list(APPEND _nearcast_hid_pkg_prefix_candidates
                "${_nearcast_hid_lib_prefix}")
        endif()

        foreach(_nearcast_hid_pkg_candidate
                IN LISTS _nearcast_hid_pkg_prefix_candidates)
            get_filename_component(_nearcast_hid_pkg_candidate_absolute
                "${_nearcast_hid_pkg_candidate}" ABSOLUTE)
            if(EXISTS "${_nearcast_hid_pkg_candidate_absolute}/bin" AND
                    EXISTS "${_nearcast_hid_pkg_candidate_absolute}/lib/gstreamer-1.0")
                set(_nearcast_hid_gstreamer_root
                    "${_nearcast_hid_pkg_candidate_absolute}")
                set(_nearcast_hid_gstreamer_root_source "PKG_CONFIG")
                break()
            endif()
        endforeach()
    endif()

    if(NOT GSTREAMER_HID_FOUND)
        message(FATAL_ERROR
            "NEARCAST_ENABLE_HID_GSTREAMER=ON requires the GStreamer 1.22+ "
            "MSVC x86_64 development SDK (core, video, app, audio and d3d11). "
            "Set GSTREAMER_1_0_ROOT_MSVC_X86_64 or expose all required modules "
            "through PKG_CONFIG_PATH.")
    endif()

    if(NOT _nearcast_hid_gstreamer_root)
        message(FATAL_ERROR
            "GStreamer modules were found through pkg-config, but the SDK "
            "runtime root could not be derived. The HID backend requires a "
            "root containing bin and lib/gstreamer-1.0; set "
            "GSTREAMER_1_0_ROOT_MSVC_X86_64 to the MSVC x86_64 SDK root.")
    endif()

    # The runtime bootstrap and clean-package probe require the scanner as well
    # as the two directories above.  Do this check at configure time so an
    # apparently successful PKG_CONFIG_PATH-only build cannot emit empty or
    # unusable runtime-path definitions.
    set(_nearcast_hid_gstreamer_scanner_candidate
        "${_nearcast_hid_gstreamer_root}/libexec/gstreamer-1.0/gst-plugin-scanner.exe")
    if(NOT EXISTS "${_nearcast_hid_gstreamer_root}/bin" OR
            NOT EXISTS "${_nearcast_hid_gstreamer_root}/lib/gstreamer-1.0" OR
            NOT EXISTS "${_nearcast_hid_gstreamer_scanner_candidate}")
        message(FATAL_ERROR
            "GStreamer HID SDK runtime layout is incomplete under "
            "${_nearcast_hid_gstreamer_root}; expected bin, "
            "lib/gstreamer-1.0 and libexec/gstreamer-1.0/"
            "gst-plugin-scanner.exe.")
    endif()

    set(GSTREAMER_1_0_ROOT_MSVC_X86_64
        "${_nearcast_hid_gstreamer_root}" CACHE PATH
        "Path to the GStreamer MSVC x86_64 SDK root" FORCE)

    set(NEARCAST_HID_GSTREAMER_ENABLED TRUE)
    # pkg-config exposes the version under a module-qualified variable because
    # the module name contains a dash; retain a simple diagnostic variable for
    # summaries and generated package manifests.
    set(NEARCAST_HID_GSTREAMER_VERSION "")
    if(DEFINED GSTREAMER_HID_gstreamer-1.0_VERSION)
        set(NEARCAST_HID_GSTREAMER_VERSION
            "${GSTREAMER_HID_gstreamer-1.0_VERSION}")
    endif()
    set(NEARCAST_HID_GSTREAMER_BIN_DIR
        "${_nearcast_hid_gstreamer_root}/bin")
    set(NEARCAST_HID_GSTREAMER_PLUGIN_DIR
        "${_nearcast_hid_gstreamer_root}/lib/gstreamer-1.0")
    set(NEARCAST_HID_GSTREAMER_SCANNER
        "${_nearcast_hid_gstreamer_scanner_candidate}")
    message(STATUS
        "HID GStreamer backend enabled: version=${NEARCAST_HID_GSTREAMER_VERSION}, "
        "root=${_nearcast_hid_gstreamer_root} "
        "(source=${_nearcast_hid_gstreamer_root_source})")
else()
    message(STATUS
        "HID GStreamer backend disabled by NEARCAST_ENABLE_HID_GSTREAMER=OFF; MF remains available.")
endif()

set(NEARCAST_ENABLE_AIRPLAY_UXPLAY "AUTO" CACHE STRING "Build the in-process UxPlay AirPlay receiver integration: AUTO, ON, or OFF.")
set_property(CACHE NEARCAST_ENABLE_AIRPLAY_UXPLAY PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${NEARCAST_ENABLE_AIRPLAY_UXPLAY}" _nearcast_airplay_mode)
if(_nearcast_airplay_mode STREQUAL "TRUE" OR _nearcast_airplay_mode STREQUAL "YES" OR _nearcast_airplay_mode STREQUAL "1")
    set(_nearcast_airplay_mode "ON")
elseif(_nearcast_airplay_mode STREQUAL "FALSE" OR _nearcast_airplay_mode STREQUAL "NO" OR _nearcast_airplay_mode STREQUAL "0")
    set(_nearcast_airplay_mode "OFF")
endif()

set(_nearcast_probe_airplay_deps FALSE)
set(_nearcast_require_airplay_deps FALSE)
set(NEARCAST_AIRPLAY_UXPLAY_ENABLED FALSE)
if(_nearcast_airplay_mode STREQUAL "ON")
    set(_nearcast_probe_airplay_deps TRUE)
    set(_nearcast_require_airplay_deps TRUE)
elseif(_nearcast_airplay_mode STREQUAL "AUTO")
    set(_nearcast_probe_airplay_deps TRUE)
elseif(_nearcast_airplay_mode STREQUAL "OFF")
    message(STATUS "AirPlay/UxPlay integration disabled by NEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF.")
else()
    message(FATAL_ERROR "NEARCAST_ENABLE_AIRPLAY_UXPLAY must be AUTO, ON, or OFF; got '${NEARCAST_ENABLE_AIRPLAY_UXPLAY}'.")
endif()

if(_nearcast_probe_airplay_deps)
    set(_airplay_missing_deps "")
    set(NEARCAST_AIRPLAY_PREBUILT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prebuilt/airplay" CACHE PATH "Repository-local AirPlay dependency root.")
    get_filename_component(_nearcast_airplay_prebuilt_root "${NEARCAST_AIRPLAY_PREBUILT_ROOT}" ABSOLUTE)

    set(NEARCAST_VCPKG_ROOT "" CACHE PATH "Optional vcpkg root used by the AirPlay/UxPlay opt-in build.")
    set(NEARCAST_VCPKG_TRIPLET "x64-windows" CACHE STRING "vcpkg triplet used by the AirPlay/UxPlay opt-in build.")
    set(_nearcast_vcpkg_candidates "")
    if(NEARCAST_VCPKG_ROOT)
        list(APPEND _nearcast_vcpkg_candidates "${NEARCAST_VCPKG_ROOT}")
    endif()
    list(APPEND _nearcast_vcpkg_candidates
        "${_nearcast_airplay_prebuilt_root}/vcpkg"
        "${_nearcast_airplay_prebuilt_root}/vcpkg-root"
    )
    if(DEFINED ENV{VCPKG_ROOT})
        list(APPEND _nearcast_vcpkg_candidates "$ENV{VCPKG_ROOT}")
    endif()
    get_filename_component(_nearcast_source_parent "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    list(APPEND _nearcast_vcpkg_candidates
        "${_nearcast_source_parent}/vcpkg"
        "C:/vcpkg"
        "D:/vcpkg"
    )
    set(_nearcast_vcpkg_installed "")
    foreach(_nearcast_vcpkg_candidate IN LISTS _nearcast_vcpkg_candidates)
        if(NOT _nearcast_vcpkg_installed AND
                EXISTS "${_nearcast_vcpkg_candidate}/installed/${NEARCAST_VCPKG_TRIPLET}")
            get_filename_component(_nearcast_vcpkg_root "${_nearcast_vcpkg_candidate}" ABSOLUTE)
            set(NEARCAST_VCPKG_ROOT "${_nearcast_vcpkg_root}" CACHE PATH "Optional vcpkg root used by the AirPlay/UxPlay opt-in build." FORCE)
            set(_nearcast_vcpkg_installed "${_nearcast_vcpkg_root}/installed/${NEARCAST_VCPKG_TRIPLET}")
        endif()
    endforeach()
    set(_nearcast_pkg_config_paths "")
    if(_nearcast_vcpkg_installed)
        list(PREPEND CMAKE_PREFIX_PATH "${_nearcast_vcpkg_installed}")
        list(APPEND _nearcast_pkg_config_paths
            "${_nearcast_vcpkg_installed}/lib/pkgconfig"
            "${_nearcast_vcpkg_installed}/debug/lib/pkgconfig"
        )
        if(NOT PKG_CONFIG_EXECUTABLE AND EXISTS "${_nearcast_vcpkg_installed}/tools/pkgconf/pkgconf.exe")
            set(PKG_CONFIG_EXECUTABLE "${_nearcast_vcpkg_installed}/tools/pkgconf/pkgconf.exe" CACHE FILEPATH "pkg-config compatible executable")
        endif()
        message(STATUS "AirPlay/UxPlay dependency probe using vcpkg root: ${NEARCAST_VCPKG_ROOT} (${NEARCAST_VCPKG_TRIPLET})")
    endif()
    set(NEARCAST_AIRPLAY_VCPKG_BIN_DIR "")
    if(_nearcast_vcpkg_installed AND EXISTS "${_nearcast_vcpkg_installed}/bin")
        set(NEARCAST_AIRPLAY_VCPKG_BIN_DIR "${_nearcast_vcpkg_installed}/bin")
    endif()

    set(GSTREAMER_1_0_ROOT_MSVC_X86_64 "" CACHE PATH "Path to the GStreamer MSVC x86_64 SDK root")
    set(_gstreamer_root "")
    set(_gstreamer_candidates "")
    if(GSTREAMER_1_0_ROOT_MSVC_X86_64)
        list(APPEND _gstreamer_candidates "${GSTREAMER_1_0_ROOT_MSVC_X86_64}")
    endif()
    if(DEFINED ENV{GSTREAMER_1_0_ROOT_MSVC_X86_64})
        list(APPEND _gstreamer_candidates "$ENV{GSTREAMER_1_0_ROOT_MSVC_X86_64}")
    endif()
    list(APPEND _gstreamer_candidates
        "${_nearcast_airplay_prebuilt_root}/gstreamer/1.0/msvc_x86_64"
        "${_nearcast_airplay_prebuilt_root}/gstreamer/msvc_x86_64"
        "${_nearcast_airplay_prebuilt_root}/gstreamer"
        "C:/gstreamer/1.0/msvc_x86_64"
        "D:/GitDeps/gstreamer/1.0/msvc_x86_64"
        "${_nearcast_source_parent}/gstreamer/1.0/msvc_x86_64"
        "${_nearcast_source_parent}/deps/gstreamer/1.0/msvc_x86_64"
    )
    foreach(_gstreamer_candidate IN LISTS _gstreamer_candidates)
        if(NOT _gstreamer_root AND EXISTS "${_gstreamer_candidate}/lib/pkgconfig/gstreamer-1.0.pc")
            get_filename_component(_gstreamer_root "${_gstreamer_candidate}" ABSOLUTE)
        endif()
    endforeach()
    if(_gstreamer_root)
        set(GSTREAMER_1_0_ROOT_MSVC_X86_64 "${_gstreamer_root}" CACHE PATH "Path to the GStreamer MSVC x86_64 SDK root" FORCE)
        list(PREPEND _nearcast_pkg_config_paths "${_gstreamer_root}/lib/pkgconfig")
        if(NOT PKG_CONFIG_EXECUTABLE)
            find_program(PKG_CONFIG_EXECUTABLE
                NAMES pkg-config pkgconf
                HINTS "${_gstreamer_root}/bin"
                NO_DEFAULT_PATH
            )
        endif()
        message(STATUS "AirPlay/UxPlay dependency probe using GStreamer SDK: ${_gstreamer_root}")
    endif()
    set(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR "")
    if(_gstreamer_root AND EXISTS "${_gstreamer_root}/bin")
        set(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR "${_gstreamer_root}/bin")
    endif()
    if(_nearcast_pkg_config_paths)
        list(REMOVE_DUPLICATES _nearcast_pkg_config_paths)
        set(ENV{PKG_CONFIG_PATH} "${_nearcast_pkg_config_paths};$ENV{PKG_CONFIG_PATH}")
    endif()

    find_package(PkgConfig QUIET)

    set(_gstreamer_found FALSE)
    if(PkgConfig_FOUND)
        pkg_check_modules(GSTREAMER_RENDERER QUIET IMPORTED_TARGET
            gstreamer-1.0>=1.22
            gstreamer-sdp-1.0>=1.22
            gstreamer-video-1.0>=1.22
            gstreamer-app-1.0>=1.22
            gstreamer-audio-1.0>=1.22
        )
        nearcast_filter_existing_include_dirs(PkgConfig::GSTREAMER_RENDERER)
        if(GSTREAMER_RENDERER_FOUND)
            set(_gstreamer_found TRUE)
        endif()
    endif()
    if(NOT _gstreamer_found)
        list(APPEND _airplay_missing_deps "GStreamer MSVC SDK: set GSTREAMER_1_0_ROOT_MSVC_X86_64 to the SDK root or expose gstreamer-1.0/gstreamer-sdp-1.0/gstreamer-video-1.0/gstreamer-app-1.0 through PKG_CONFIG_PATH")
    endif()

    set(WEBVIEW2_ROOT "" CACHE PATH "Path to the Microsoft.Web.WebView2 native NuGet package root or include directory")
    set(NEARCAST_WEBVIEW2_INCLUDE_DIR "")
    set(_webview2_candidates "")
    if(WEBVIEW2_ROOT)
        list(APPEND _webview2_candidates
            "${WEBVIEW2_ROOT}"
            "${WEBVIEW2_ROOT}/include"
            "${WEBVIEW2_ROOT}/build/native/include"
        )
    endif()
    list(APPEND _webview2_candidates
        "${_nearcast_airplay_prebuilt_root}/webview2"
        "${_nearcast_airplay_prebuilt_root}/webview2/include"
        "${_nearcast_airplay_prebuilt_root}/webview2/build/native/include"
    )
    if(DEFINED ENV{USERPROFILE})
        file(GLOB _webview2_nuget_headers
            "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*/build/native/include/WebView2.h"
        )
        if(_webview2_nuget_headers)
            list(SORT _webview2_nuget_headers)
            foreach(_webview2_header IN LISTS _webview2_nuget_headers)
                get_filename_component(_webview2_include "${_webview2_header}" DIRECTORY)
                list(APPEND _webview2_candidates "${_webview2_include}")
            endforeach()
        endif()
    endif()
    foreach(_webview2_candidate IN LISTS _webview2_candidates)
        if(NOT NEARCAST_WEBVIEW2_INCLUDE_DIR AND EXISTS "${_webview2_candidate}/WebView2.h")
            set(NEARCAST_WEBVIEW2_INCLUDE_DIR "${_webview2_candidate}")
        endif()
    endforeach()
    if(NOT NEARCAST_WEBVIEW2_INCLUDE_DIR)
        list(APPEND _airplay_missing_deps "WebView2 SDK header: set WEBVIEW2_ROOT to the Microsoft.Web.WebView2 native package root or install the NuGet package under %USERPROFILE%/.nuget/packages")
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
        list(APPEND _airplay_missing_deps "libplist: install with vcpkg/CMake package, set NEARCAST_VCPKG_ROOT, or provide pkg-config metadata")
    endif()

    set(DNSSD_ROOT_DIR "" CACHE PATH "Path to Apple Bonjour SDK")
    set(NEARCAST_DNSSD_INCLUDE_DIR "" CACHE PATH "Directory containing dns_sd.h for AirPlay/UxPlay")
    set(NEARCAST_DNSSD_LIBRARY "" CACHE FILEPATH "Path to dnssd.lib or dns_sd.lib for AirPlay/UxPlay")
    set(_dnssd_found FALSE)
    set(_dnssd_root_hints "")
    if(DNSSD_ROOT_DIR)
        list(APPEND _dnssd_root_hints "${DNSSD_ROOT_DIR}")
    endif()
    if(_nearcast_vcpkg_installed)
        list(APPEND _dnssd_root_hints "${_nearcast_vcpkg_installed}")
    endif()
    list(APPEND _dnssd_root_hints
        "${_nearcast_airplay_prebuilt_root}/dnssd"
        "${_nearcast_airplay_prebuilt_root}/bonjour"
        "C:/Program Files/Bonjour SDK"
        "D:/GitDeps/dnssd"
        "${_nearcast_source_parent}/dnssd"
        "${_nearcast_source_parent}/deps/dnssd"
    )
    if(NOT (NEARCAST_DNSSD_INCLUDE_DIR AND EXISTS "${NEARCAST_DNSSD_INCLUDE_DIR}/dns_sd.h"))
        find_path(_nearcast_dnssd_include_dir
            NAMES dns_sd.h
            HINTS ${_dnssd_root_hints}
            PATH_SUFFIXES Include include mDNSShared
            NO_DEFAULT_PATH
        )
        if(_nearcast_dnssd_include_dir)
            set(NEARCAST_DNSSD_INCLUDE_DIR "${_nearcast_dnssd_include_dir}" CACHE PATH "Directory containing dns_sd.h for AirPlay/UxPlay" FORCE)
        endif()
    endif()
    if(NOT (NEARCAST_DNSSD_LIBRARY AND EXISTS "${NEARCAST_DNSSD_LIBRARY}"))
        find_library(_nearcast_dnssd_library
            NAMES dnssd dns_sd
            HINTS ${_dnssd_root_hints}
            PATH_SUFFIXES Lib/x64 lib mDNSWindows/DLL/x64/Release
            NO_DEFAULT_PATH
        )
        if(_nearcast_dnssd_library)
            set(NEARCAST_DNSSD_LIBRARY "${_nearcast_dnssd_library}" CACHE FILEPATH "Path to dnssd.lib or dns_sd.lib for AirPlay/UxPlay" FORCE)
        endif()
    endif()
    if(NEARCAST_DNSSD_INCLUDE_DIR AND NEARCAST_DNSSD_LIBRARY)
        set(_dnssd_found TRUE)
        message(STATUS "AirPlay/UxPlay dependency probe using DNSSD include: ${NEARCAST_DNSSD_INCLUDE_DIR}")
        message(STATUS "AirPlay/UxPlay dependency probe using DNSSD library: ${NEARCAST_DNSSD_LIBRARY}")
    endif()
    if(NOT _dnssd_found)
        list(APPEND _airplay_missing_deps "Bonjour/DNSSD SDK: set DNSSD_ROOT_DIR, NEARCAST_DNSSD_INCLUDE_DIR + NEARCAST_DNSSD_LIBRARY, install Apple Bonjour SDK, or install vcpkg mdnsresponder")
    endif()

    set(NEARCAST_DNSSD_RUNTIME_DLL "" CACHE FILEPATH "Path to dnssd.dll for AirPlay runtime service registration")
    if(NOT (NEARCAST_DNSSD_RUNTIME_DLL AND EXISTS "${NEARCAST_DNSSD_RUNTIME_DLL}"))
        find_file(_nearcast_dnssd_runtime_dll
            NAMES dnssd.dll dns_sd.dll
            HINTS ${_dnssd_root_hints}
            PATH_SUFFIXES Bin bin mDNSWindows/DLL/x64/Release
            NO_DEFAULT_PATH
        )
        if(_nearcast_dnssd_runtime_dll)
            set(NEARCAST_DNSSD_RUNTIME_DLL "${_nearcast_dnssd_runtime_dll}" CACHE FILEPATH "Path to dnssd.dll for AirPlay runtime service registration" FORCE)
        endif()
    endif()
    set(NEARCAST_AIRPLAY_DNSSD_BIN_DIR "")
    if(NEARCAST_DNSSD_RUNTIME_DLL AND EXISTS "${NEARCAST_DNSSD_RUNTIME_DLL}")
        get_filename_component(NEARCAST_AIRPLAY_DNSSD_BIN_DIR "${NEARCAST_DNSSD_RUNTIME_DLL}" DIRECTORY)
        message(STATUS "AirPlay/UxPlay dependency probe using DNSSD runtime: ${NEARCAST_DNSSD_RUNTIME_DLL}")
    else()
        message(STATUS "AirPlay/UxPlay DNSSD runtime dll was not found during configure; UxPlay will fall back to the process DLL search path.")
    endif()

    if(_airplay_missing_deps)
        string(REPLACE ";" "\n  - " _airplay_missing_text "${_airplay_missing_deps}")
        if(_nearcast_require_airplay_deps)
            message(FATAL_ERROR "AirPlay/UxPlay dependencies are missing:\n  - ${_airplay_missing_text}")
        else()
            message(STATUS "AirPlay/UxPlay AUTO disabled because dependencies are missing:\n  - ${_airplay_missing_text}")
        endif()
    else()
        set(NEARCAST_AIRPLAY_UXPLAY_ENABLED TRUE)
        message(STATUS "AirPlay/UxPlay integration enabled (${_nearcast_airplay_mode}).")
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NearcastUxPlay.cmake)
    endif()
endif()

# Publish the effective results for packaging.  The requested AirPlay value may
# remain AUTO even when dependency probing enabled the integration, so package
# scripts must not infer the linked runtime from the user-facing cache option.
set(NEARCAST_HID_GSTREAMER_EFFECTIVE
    "${NEARCAST_HID_GSTREAMER_ENABLED}" CACHE INTERNAL
    "Whether the configured NearCast binary contains the HID GStreamer backend." FORCE)
set(NEARCAST_AIRPLAY_UXPLAY_EFFECTIVE
    "${NEARCAST_AIRPLAY_UXPLAY_ENABLED}" CACHE INTERNAL
    "Whether the configured NearCast binary contains AirPlay/UxPlay." FORCE)

add_library(nearcast_unified_control STATIC
    src/control/UnifiedControlMirror.cpp
    src/control/UnifiedControlService.cpp
    src/control/TouchbackControl.cpp
    src/control/WebCastBackendState.cpp
    src/control/PresentationSettingsStore.cpp)
target_include_directories(nearcast_unified_control PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(nearcast_unified_control PUBLIC cxx_std_17)
target_compile_definitions(nearcast_unified_control PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(nearcast_unified_control PUBLIC axent::control_contract PRIVATE ole32 bcrypt shell32)
add_executable(UnifiedControlServiceTest tests/unified_control_service_test.cpp)
target_link_libraries(UnifiedControlServiceTest PRIVATE nearcast_unified_control)
add_executable(TouchbackControlTest tests/touchback_control_test.cpp)
target_link_libraries(TouchbackControlTest PRIVATE nearcast_unified_control)
add_test(NAME TouchbackControlTest COMMAND TouchbackControlTest)
add_test(NAME UnifiedControlServiceTest COMMAND UnifiedControlServiceTest)
set_tests_properties(UnifiedControlServiceTest PROPERTIES TIMEOUT 30)

add_executable(nearcast WIN32
    src/main.cpp
    src/EarlyDiagnostics.cpp
    src/identity/InstallationIdentity.cpp
    src/App.cpp
    src/CastSourceCoordinator.cpp
    src/airplay/AirPlayOverlayStatus.cpp
    src/airplay/AirPlayReceiverHost.cpp
    src/airplay/AirPlayStartupSupervisor.cpp
    src/MainWindow.cpp
    src/media/MediaCore.cpp
    src/media/gstreamer/GStreamerAudioCaps.cpp
    src/media/gstreamer/GStreamerSplitBackend.cpp
    src/media/gstreamer/GStreamerRuntime.cpp
    src/runtime/BonjourInstallRetry.cpp
    src/runtime/WindowsRuntimePrerequisites.cpp
    src/verification/PresentationEvidenceRecorder.cpp
    src/media/render/win32/MediaRenderHost.cpp
    src/device/UvcDeviceEnumerator.cpp
    src/device/UacDeviceEnumerator.cpp
    src/video/MfCapturePreviewPlayer.cpp
    src/video/SourceReaderD3D11Player.cpp
    src/video/SelfTestVideoPlayer.cpp
    src/audio/WasapiPcmRelay.cpp
    src/ui/OverlayControls.cpp
    src/resource.h
    src/WindowIconTheme.h
    ${CMAKE_CURRENT_BINARY_DIR}/generated/nearcast.rc
)

add_library(nearcast_control_plane STATIC src/control/ControlPlane.cpp src/Log.cpp)
add_dependencies(nearcast nearcast_build_version)
target_include_directories(nearcast PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(nearcast_control_plane PUBLIC cxx_std_17)
target_include_directories(nearcast_control_plane PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(nearcast_control_plane PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    NEARCAST_GIT_SHA=L"${NEARCAST_GIT_SHA}" NEARCAST_BUILD_TIME_UTC=L"${NEARCAST_BUILD_TIME_UTC}")
target_link_libraries(nearcast_control_plane PUBLIC axent::axtp_control_endpoint PRIVATE user32 iphlpapi)
target_link_libraries(nearcast PRIVATE nearcast_control_plane nearcast_unified_control)
target_sources(nearcast PRIVATE resources/presentation-dpi.manifest)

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
    NEARCAST_UXPLAY_GIT_SHA=L"${NEARCAST_UXPLAY_GIT_SHA}"
    NEARCAST_AXENT_GIT_SHA=L"${NEARCAST_AXENT_GIT_SHA}"
    NEARCAST_AXTP_RUNTIME_GIT_SHA=L"${NEARCAST_AXTP_RUNTIME_GIT_SHA}"
)

target_include_directories(nearcast PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(nearcast PRIVATE
    axent::control_contract
    axent::axtp_control_endpoint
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
    advapi32
    version
    mmdevapi
    propsys
    shell32
    rpcrt4
    iphlpapi
)

if(NEARCAST_ENABLE_AXENT_EMBEDDED)
    target_sources(nearcast PRIVATE
        src/sources/AxentDeviceInventory.cpp
        src/sources/AxentMediaBridge.cpp
        src/sources/EmbeddedAxentSource.cpp
        src/sources/HidReceiverProvider.cpp
    )
    target_compile_definitions(nearcast PRIVATE NEARCAST_ENABLE_AXENT_EMBEDDED=1)
    target_link_libraries(nearcast PRIVATE axent::libaxent)
endif()

if(NEARCAST_HID_GSTREAMER_ENABLED)
    target_compile_definitions(nearcast PRIVATE
        NEARCAST_ENABLE_HID_GSTREAMER=1
        NEARCAST_ENABLE_GSTREAMER_RUNTIME=1
        "NEARCAST_HID_GSTREAMER_BIN_DIR=L\"${NEARCAST_HID_GSTREAMER_BIN_DIR}\""
        "NEARCAST_HID_GSTREAMER_PLUGIN_DIR=L\"${NEARCAST_HID_GSTREAMER_PLUGIN_DIR}\""
        "NEARCAST_HID_GSTREAMER_SCANNER=L\"${NEARCAST_HID_GSTREAMER_SCANNER}\""
        "NEARCAST_HID_GSTREAMER_BIN_DIR_UTF8=\"${NEARCAST_HID_GSTREAMER_BIN_DIR}\""
        "NEARCAST_HID_GSTREAMER_PLUGIN_DIR_UTF8=\"${NEARCAST_HID_GSTREAMER_PLUGIN_DIR}\""
        "NEARCAST_HID_GSTREAMER_SCANNER_UTF8=\"${NEARCAST_HID_GSTREAMER_SCANNER}\""
    )
    target_link_libraries(nearcast PRIVATE PkgConfig::GSTREAMER_HID)
    if(MSVC)
        target_link_libraries(nearcast PRIVATE delayimp)
        target_link_options(nearcast PRIVATE
            /DELAYLOAD:gstd3d11-1.0-0.dll
        )
        if(NOT NEARCAST_AIRPLAY_UXPLAY_ENABLED)
            target_link_options(nearcast PRIVATE
                /DELAYLOAD:gstvideo-1.0-0.dll
                /DELAYLOAD:gstapp-1.0-0.dll
                /DELAYLOAD:gstreamer-1.0-0.dll
                /DELAYLOAD:gobject-2.0-0.dll
                /DELAYLOAD:glib-2.0-0.dll
            )
        endif()
    endif()
elseif(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    # AirPlay's existing UxPlay target provides the shared runtime libraries;
    # compile the process-level bootstrap so AirPlay and future HID consumers
    # use one gst_init/call_once lifetime.
    target_compile_definitions(nearcast PRIVATE NEARCAST_ENABLE_GSTREAMER_RUNTIME=1)
else()
    target_compile_definitions(nearcast PRIVATE NEARCAST_ENABLE_GSTREAMER_RUNTIME=0)
endif()

if(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    target_compile_definitions(nearcast PRIVATE NEARCAST_ENABLE_AIRPLAY_UXPLAY=1)
    target_compile_definitions(nearcast PRIVATE
        "NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR=L\"${NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR}\""
        "NEARCAST_AIRPLAY_VCPKG_BIN_DIR=L\"${NEARCAST_AIRPLAY_VCPKG_BIN_DIR}\""
        "NEARCAST_AIRPLAY_DNSSD_BIN_DIR=L\"${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}\""
        "NEARCAST_AIRPLAY_DNSSD_DLL=L\"${NEARCAST_DNSSD_RUNTIME_DLL}\""
    )
    target_link_libraries(nearcast PRIVATE nearcast_uxplay_runtime)
    # OpenSSL's DLL CRT bridge must live in the final executable. Keeping it
    # only in probes/tests hides failures when the App loads a persisted key.
    if(TARGET OpenSSL::applink)
        target_link_libraries(nearcast PRIVATE OpenSSL::applink)
        add_executable(NearCastOpenSslApplinkTest tests/nearcast_openssl_applink_test.cpp)
        add_test(NAME NearCastOpenSslApplinkTest
            COMMAND NearCastOpenSslApplinkTest $<TARGET_FILE:nearcast>)
    endif()
    if(MSVC)
        target_link_libraries(nearcast PRIVATE delayimp)
        target_link_options(nearcast PRIVATE
            /DELAYLOAD:libcrypto-3-x64.dll
            /DELAYLOAD:plist-2.0.dll
            /DELAYLOAD:gstvideo-1.0-0.dll
            /DELAYLOAD:gstapp-1.0-0.dll
            /DELAYLOAD:gstreamer-1.0-0.dll
            /DELAYLOAD:gobject-2.0-0.dll
            /DELAYLOAD:glib-2.0-0.dll
        )
    endif()
endif()

# GStreamer audio helpers are linked by both the HID split backend and the
# embedded UxPlay runtime. Delay-load them with the other Gst libraries so the
# process can first add the configured/package runtime directories. Without
# this, Windows fails before wWinMain with a gstaudio-1.0-0.dll popup and the
# product probe/MF fallback never gets a chance to run.
if(MSVC AND (NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED))
    target_link_options(nearcast PRIVATE
        /DELAYLOAD:gstaudio-1.0-0.dll
    )
endif()

# axtpctl is an Axent-owned CLI. Keep it out of the NearCast product target and
# expose only an explicit copy target for the separately packaged script tools.
if(TARGET axtpctl)
    add_custom_target(nearcast_script_tools_axtpctl
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "${CMAKE_BINARY_DIR}/script-tools/$<CONFIG>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:axtpctl>"
            "${CMAKE_BINARY_DIR}/script-tools/$<CONFIG>/axtpctl.exe"
        DEPENDS axtpctl
        VERBATIM
    )
else()
    message(FATAL_ERROR "NearCast requires Axent-owned axtpctl for the script-tools package.")
endif()

enable_testing()

add_library(nearcast_webcast_signaling STATIC src/webcast/WebCastSignaling.cpp src/webcast/LocalWebCastSignaling.cpp src/webcast/LocalWebCastDiscovery.cpp src/webcast/TouchbackCodec.cpp src/webcast/WebCastTouchbackRouter.cpp src/webcast/TouchbackCapabilities.cpp src/webcast/WebCastInputPeer.cpp)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/protocol/development-input.json")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/resources/protocol/development-input.json" _nearcast_protocol_input)
string(JSON _nearcast_input_fingerprint GET "${_nearcast_protocol_input}" snapshotSha256)
target_compile_definitions(nearcast_webcast_signaling PRIVATE NEARCAST_INPUT_CONTRACT_FINGERPRINT="${_nearcast_input_fingerprint}")
target_compile_features(nearcast_webcast_signaling PUBLIC cxx_std_17)
target_include_directories(nearcast_webcast_signaling PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(nearcast_webcast_signaling PUBLIC nlohmann_json::nlohmann_json axent::input_contract axent::control_contract axent::framed_control_client)
add_executable(WebCastSignalingTest tests/webcast_signaling_test.cpp)
target_link_libraries(WebCastSignalingTest PRIVATE nearcast_webcast_signaling)
add_executable(WebCastTouchbackCodecTest tests/webcast_touchback_codec_test.cpp)
target_link_libraries(WebCastTouchbackCodecTest PRIVATE nearcast_webcast_signaling)
add_test(NAME WebCastTouchbackCodecTest COMMAND WebCastTouchbackCodecTest)
add_executable(WebCastTouchbackRouterTest tests/webcast_touchback_router_test.cpp)
target_link_libraries(WebCastTouchbackRouterTest PRIVATE nearcast_webcast_signaling)
add_test(NAME WebCastTouchbackRouterTest COMMAND WebCastTouchbackRouterTest)
add_executable(WebCastInputPeerTest tests/webcast_input_peer_test.cpp)
target_link_libraries(WebCastInputPeerTest PRIVATE nearcast_webcast_signaling)
add_test(NAME WebCastInputPeerTest COMMAND WebCastInputPeerTest)
add_executable(WebCastTouchbackCapabilityTest tests/webcast_touchback_capability_test.cpp)
target_link_libraries(WebCastTouchbackCapabilityTest PRIVATE nearcast_webcast_signaling)
add_test(NAME WebCastTouchbackCapabilityTest COMMAND WebCastTouchbackCapabilityTest
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/protocol/development-input.json")
add_executable(LocalWebCastSignalingTest tests/local_webcast_signaling_test.cpp)
target_link_libraries(LocalWebCastSignalingTest PRIVATE nearcast_webcast_signaling)
add_test(NAME LocalWebCastSignalingTest COMMAND LocalWebCastSignalingTest)
add_executable(LocalWebCastDiscoveryTest tests/local_webcast_discovery_test.cpp)
target_link_libraries(LocalWebCastDiscoveryTest PRIVATE nearcast_webcast_signaling)
add_test(NAME LocalWebCastDiscoveryTest COMMAND LocalWebCastDiscoveryTest)
find_program(NEARCAST_NODE_EXECUTABLE NAMES node)
if(NEARCAST_NODE_EXECUTABLE)
    set(_nearcast_webcast_sender_fixture "${CMAKE_CURRENT_BINARY_DIR}/generated/test-fixtures/LocalWebCastSenderPage.h")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/webcast/LocalWebCastSenderPage.h"
        "${_nearcast_webcast_sender_fixture}" COPYONLY)
    add_test(NAME LocalWebCastSenderPageTest COMMAND "${NEARCAST_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/local_webcast_sender_page_test.mjs" "${_nearcast_webcast_sender_fixture}")
endif()
add_test(NAME WebCastSignalingTest COMMAND WebCastSignalingTest)
set_tests_properties(WebCastSignalingTest PROPERTIES TIMEOUT 15)
add_library(nearcast_webcast_transport STATIC src/webcast/WinHttpWebSocket.cpp)
target_compile_features(nearcast_webcast_transport PUBLIC cxx_std_17)
target_include_directories(nearcast_webcast_transport PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(nearcast_webcast_transport PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(nearcast_webcast_transport PRIVATE winhttp)
add_executable(WebCastTransportTest tests/webcast_transport_test.cpp)
target_link_libraries(WebCastTransportTest PRIVATE nearcast_webcast_transport ws2_32 bcrypt crypt32)
add_test(NAME WebCastTransportTest COMMAND WebCastTransportTest)
set_tests_properties(WebCastTransportTest PROPERTIES TIMEOUT 30)
add_executable(WebCastSignalingProbe tools/webcast_signaling_probe.cpp)
target_link_libraries(WebCastSignalingProbe PRIVATE nearcast_webcast_signaling nearcast_webcast_transport)
add_test(NAME WebCastSignalingProbeHelp COMMAND WebCastSignalingProbe --help)
add_test(NAME WebCastSignalingProbeRejectImplicitLaunch COMMAND WebCastSignalingProbe)
add_test(NAME WebCastSignalingProbeRejectInsecureRemote COMMAND WebCastSignalingProbe --run --url ws://cast.nearhub.us/)
set_tests_properties(WebCastSignalingProbeRejectImplicitLaunch WebCastSignalingProbeRejectInsecureRemote PROPERTIES WILL_FAIL TRUE)
set_tests_properties(WebCastSignalingProbeHelp WebCastSignalingProbeRejectImplicitLaunch WebCastSignalingProbeRejectInsecureRemote PROPERTIES TIMEOUT 10)

add_library(nearcast_presentation_semantics STATIC
    src/presentation/AudioMixPolicy.cpp
    src/presentation/AudioPolicyEngine.cpp
    src/presentation/GridLayoutEngine.cpp
    src/presentation/PresentationLayoutEngine.cpp
    src/presentation/MeetingPresentationPolicy.cpp
    src/presentation/HidCapacityOneSessionCoordinator.cpp
    src/presentation/PipelineTimeAdapter.cpp
    src/presentation/PresentationAdmissionPolicy.cpp
    src/presentation/PresentationCapability.cpp
    src/presentation/PresentationCutoverCoordinator.cpp
    src/presentation/PresentationSlotManager.cpp
    src/presentation/SessionTimeMapper.cpp
)
target_compile_features(nearcast_presentation_semantics PUBLIC cxx_std_17)
target_include_directories(nearcast_presentation_semantics PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

add_library(nearcast_presentation_win_gst_foundation STATIC
    src/media/gstreamer/GStreamerAudioCaps.cpp
    src/media/gstreamer/presentation/AudioPresentationPipeline.cpp
    src/media/gstreamer/presentation/AudioDiagnosticCapture.cpp
    src/media/gstreamer/presentation/HidConcurrentPresentationRuntime.cpp
    src/media/gstreamer/presentation/HidUnifiedPresentationSession.cpp
    src/media/gstreamer/presentation/PresentationClockDomainWinGst.cpp
    src/media/gstreamer/presentation/PresentationRecoverySupervisor.cpp
    src/media/gstreamer/presentation/PresentationWinGstCapabilities.cpp
    src/media/gstreamer/presentation/ProductPresentationPipeline.cpp
    src/media/gstreamer/presentation/VideoPresentationPipeline.cpp
)

if(NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    target_sources(nearcast_presentation_win_gst_foundation PRIVATE
        src/media/gstreamer/presentation/AudioDiagnosticGst.cpp)
    target_include_directories(nearcast_presentation_win_gst_foundation PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/gstreamer)
    add_executable(AudioDiagnosticNativeTest tests/audio_diagnostic_native_test.cpp)
    target_compile_features(AudioDiagnosticNativeTest PRIVATE cxx_std_17)
    target_include_directories(AudioDiagnosticNativeTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/gstreamer)
    if(NEARCAST_HID_GSTREAMER_ENABLED)
        target_link_libraries(AudioDiagnosticNativeTest PRIVATE PkgConfig::GSTREAMER_HID)
    else()
        target_link_libraries(AudioDiagnosticNativeTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
    endif()
endif()
target_link_libraries(nearcast_presentation_win_gst_foundation PRIVATE advapi32)

add_executable(AudioDiagnosticCaptureTest tests/audio_diagnostic_capture_test.cpp
    src/media/gstreamer/presentation/AudioDiagnosticCapture.cpp)
target_include_directories(AudioDiagnosticCaptureTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(AudioDiagnosticCaptureTest PRIVATE cxx_std_17)
target_compile_definitions(AudioDiagnosticCaptureTest PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(AudioDiagnosticCaptureTest PRIVATE advapi32)
add_test(NAME AudioDiagnosticCaptureTest COMMAND AudioDiagnosticCaptureTest)
set_tests_properties(AudioDiagnosticCaptureTest PROPERTIES TIMEOUT 15)
target_compile_features(nearcast_presentation_win_gst_foundation PUBLIC cxx_std_17)
target_include_directories(nearcast_presentation_win_gst_foundation PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(nearcast_presentation_win_gst_foundation PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_link_libraries(nearcast_presentation_win_gst_foundation PUBLIC
    nearcast_presentation_semantics
)
add_executable(WebCastRecoveredTimelineTest tests/webcast_recovered_timeline_test.cpp)
target_link_libraries(WebCastRecoveredTimelineTest PRIVATE nearcast_presentation_win_gst_foundation)
add_test(NAME WebCastRecoveredTimelineTest COMMAND WebCastRecoveredTimelineTest)
set_tests_properties(WebCastRecoveredTimelineTest PROPERTIES TIMEOUT 15)
if(NEARCAST_HID_GSTREAMER_ENABLED)
    target_compile_definitions(nearcast_presentation_win_gst_foundation PUBLIC
        NEARCAST_ENABLE_GSTREAMER_RUNTIME=1
    )
    target_link_libraries(nearcast_presentation_win_gst_foundation PRIVATE
        PkgConfig::GSTREAMER_HID
        dxgi
    )
elseif(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    target_compile_definitions(nearcast_presentation_win_gst_foundation PUBLIC
        NEARCAST_ENABLE_GSTREAMER_RUNTIME=1
    )
    target_link_libraries(nearcast_presentation_win_gst_foundation PRIVATE
        PkgConfig::GSTREAMER_RENDERER
        dxgi
    )
else()
    target_compile_definitions(nearcast_presentation_win_gst_foundation PUBLIC
        NEARCAST_ENABLE_GSTREAMER_RUNTIME=0
    )
endif()
target_link_libraries(nearcast PRIVATE nearcast_presentation_win_gst_foundation)
if(MSVC AND (NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED))
    # Diagnostics and borrowed video-window overlay calls live in the same
    # foundation object. Even audio-only consumers must remain loadable before
    # the process-level bootstrap installs the GST DLL path.
    target_link_libraries(nearcast_presentation_win_gst_foundation INTERFACE delayimp)
    target_link_options(nearcast_presentation_win_gst_foundation INTERFACE
        /DELAYLOAD:gstbase-1.0-0.dll /DELAYLOAD:gstaudio-1.0-0.dll /DELAYLOAD:gstvideo-1.0-0.dll)
endif()

add_executable(PresentationSemanticKernelTest
    tests/presentation_semantic_kernel_test.cpp
)
target_compile_features(PresentationSemanticKernelTest PRIVATE cxx_std_17)
target_link_libraries(PresentationSemanticKernelTest PRIVATE
    nearcast_presentation_semantics
)
add_test(NAME PresentationSemanticKernelTest COMMAND PresentationSemanticKernelTest)

add_executable(PresentationAudioPolicyTest tests/presentation_audio_policy_test.cpp)
target_link_libraries(PresentationAudioPolicyTest PRIVATE nearcast_presentation_semantics)
add_test(NAME PresentationAudioPolicyTest COMMAND PresentationAudioPolicyTest)

add_library(nearcast_presentation_controls STATIC src/ui/PresentationControls.cpp src/ui/ReceiverLocalization.cpp)

# Split embedded UI text below the MSVC per-literal size limit.
function(nearcast_ui_literals output content literal_prefix)
    string(LENGTH "${content}" byte_count)
    set(offset 0)
    set(literals "${literal_prefix}\"\"")
    while(offset LESS byte_count)
        math(EXPR end "${offset} + 4096")
        # Extend the chunk through any UTF-8 continuation bytes at its boundary.
        while(end LESS byte_count)
            string(SUBSTRING "${content}" ${end} 1 next_byte)
            string(HEX "${next_byte}" next_hex)
            if(NOT next_hex MATCHES "^[89ab]")
                break()
            endif()
            math(EXPR end "${end} + 1")
        endwhile()
        math(EXPR length "${end} - ${offset}")
        string(SUBSTRING "${content}" ${offset} ${length} chunk)
        string(APPEND literals "\n        ${literal_prefix}R\"NC_UI_TEXT(${chunk})NC_UI_TEXT\"")
        set(offset ${end})
    endwhile()
    set("${output}" "${literals}" PARENT_SCOPE)
endfunction()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/receiver-text.json")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/receiver-text.json" NEARCAST_RECEIVER_UI_CATALOG)
nearcast_ui_literals(NEARCAST_RECEIVER_UI_CATALOG_LITERALS "${NEARCAST_RECEIVER_UI_CATALOG}" "")
configure_file(src/ui/ReceiverUiCatalog.h.in generated/ReceiverUiCatalog.h @ONLY)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/control-plane-ws-debugger/src/touchback-view.mjs"
    "${CMAKE_CURRENT_SOURCE_DIR}/control-plane-ws-debugger/src/touchback-view.css")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/control-plane-ws-debugger/src/touchback-view.mjs" NEARCAST_TOUCHBACK_SCRIPT)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/control-plane-ws-debugger/src/touchback-view.css" NEARCAST_TOUCHBACK_STYLE)
nearcast_ui_literals(NEARCAST_TOUCHBACK_SCRIPT_LITERALS "${NEARCAST_TOUCHBACK_SCRIPT}" L)
nearcast_ui_literals(NEARCAST_TOUCHBACK_STYLE_LITERALS "${NEARCAST_TOUCHBACK_STYLE}" L)
configure_file(src/ui/TouchbackUiScript.h.in generated/TouchbackUiScript.h @ONLY)

# Embed original Figma SVG bytes as data URLs; no runtime asset paths/network.
foreach(_source_icon IN ITEMS touchback touchback-on audio-on audio-off fullscreen fullscreen-exit)
    set(_source_icon_path "${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/source-controls/${_source_icon}.svg")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source_icon_path}")
    file(READ "${_source_icon_path}" _source_icon_hex HEX)
    string(REGEX REPLACE "(..)" "%\\1" _source_icon_url "${_source_icon_hex}")
    string(REPLACE "-" "_" _source_icon_name "${_source_icon}")
    nearcast_ui_literals(NEARCAST_SOURCE_ICON_${_source_icon_name} "data:image/svg+xml,${_source_icon_url}" L)
endforeach()
configure_file(src/ui/SourceControlAssets.h.in generated/SourceControlAssets.h @ONLY)
set(_layout_icon_path "${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/layout-controls/mode-switch-complete.svg")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_layout_icon_path}")
file(READ "${_layout_icon_path}" _layout_icon_hex HEX)
string(REGEX REPLACE "(..)" "%\\1" _layout_icon_url "${_layout_icon_hex}")
nearcast_ui_literals(NEARCAST_LAYOUT_SWITCH_ICON "data:image/svg+xml,${_layout_icon_url}" L)
configure_file(src/ui/LayoutControlAssets.h.in generated/LayoutControlAssets.h @ONLY)
target_include_directories(nearcast_presentation_controls PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(nearcast_presentation_controls PUBLIC cxx_std_17)
target_link_libraries(nearcast_presentation_controls PUBLIC nearcast_presentation_semantics nlohmann_json::nlohmann_json axent::input_contract)
add_library(nearcast_unified_input_owner STATIC src/sources/UnifiedInputStreamOwner.cpp)
target_include_directories(nearcast_unified_input_owner PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(nearcast_unified_input_owner PUBLIC cxx_std_17)
target_link_libraries(nearcast_unified_input_owner PUBLIC axent::input_contract nearcast_presentation_controls)
add_executable(UnifiedInputStreamOwnerTest tests/unified_input_stream_owner_test.cpp)
target_link_libraries(UnifiedInputStreamOwnerTest PRIVATE nearcast_unified_input_owner)
add_test(NAME UnifiedInputStreamOwnerTest COMMAND UnifiedInputStreamOwnerTest)
add_executable(PresentationControlsTest tests/presentation_controls_test.cpp)
target_link_libraries(PresentationControlsTest PRIVATE nearcast_presentation_controls)
add_executable(PresentationTouchSamplingTest tests/presentation_touch_sampling_test.cpp)
target_link_libraries(PresentationTouchSamplingTest PRIVATE nearcast_presentation_controls)
add_test(NAME PresentationTouchSamplingTest COMMAND PresentationTouchSamplingTest)
add_executable(PresentationMouseSamplingTest tests/presentation_mouse_sampling_test.cpp)
target_link_libraries(PresentationMouseSamplingTest PRIVATE nearcast_presentation_controls)
add_test(NAME PresentationMouseSamplingTest COMMAND PresentationMouseSamplingTest)
add_executable(PresentationTouchMouseGestureTest tests/presentation_touch_mouse_gesture_test.cpp)
target_link_libraries(PresentationTouchMouseGestureTest PRIVATE nearcast_presentation_controls)
add_test(NAME PresentationTouchMouseGestureTest COMMAND PresentationTouchMouseGestureTest)
if(MSVC)
    # UI copy is UTF-8; the model is a separate target from the Win32 host.
    target_compile_options(nearcast_presentation_controls PRIVATE /utf-8)
    target_compile_options(PresentationControlsTest PRIVATE /utf-8)
endif()
add_test(NAME PresentationControlsTest COMMAND PresentationControlsTest)
add_executable(ReceiverLocalizationTest tests/receiver_localization_test.cpp)
target_link_libraries(ReceiverLocalizationTest PRIVATE nearcast_presentation_controls)
target_compile_options(ReceiverLocalizationTest PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
add_test(NAME ReceiverLocalizationTest COMMAND ReceiverLocalizationTest
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/receiver-text.json")
add_executable(ProbeRunPolicyTest tests/probe_run_policy_test.cpp)
target_compile_features(ProbeRunPolicyTest PRIVATE cxx_std_17)
add_test(NAME ProbeRunPolicyTest COMMAND ProbeRunPolicyTest)

add_executable(PresentationLayoutEngineTest tests/presentation_layout_engine_test.cpp)
target_compile_features(PresentationLayoutEngineTest PRIVATE cxx_std_17)
target_link_libraries(PresentationLayoutEngineTest PRIVATE nearcast_presentation_semantics)
add_test(NAME PresentationLayoutEngineTest COMMAND PresentationLayoutEngineTest)

add_executable(MeetingPresentationPolicyTest tests/meeting_presentation_policy_test.cpp)
target_link_libraries(MeetingPresentationPolicyTest PRIVATE nearcast_presentation_semantics)
add_test(NAME MeetingPresentationPolicyTest COMMAND MeetingPresentationPolicyTest)

add_executable(HidConcurrentCapacityOneTest
    tests/hid_concurrent_capacity_one_test.cpp
)
target_compile_features(HidConcurrentCapacityOneTest PRIVATE cxx_std_17)
target_link_libraries(HidConcurrentCapacityOneTest PRIVATE
    nearcast_presentation_semantics
)
add_test(NAME HidConcurrentCapacityOneTest COMMAND HidConcurrentCapacityOneTest)

add_executable(HidUnifiedPresentationSessionTest
    tests/hid_unified_presentation_session_test.cpp
)
target_compile_features(HidUnifiedPresentationSessionTest PRIVATE cxx_std_17)
target_link_libraries(HidUnifiedPresentationSessionTest PRIVATE
    nearcast_presentation_win_gst_foundation
    nearcast_presentation_semantics
)
add_test(NAME HidUnifiedPresentationSessionTest COMMAND HidUnifiedPresentationSessionTest)

add_executable(PresentationRecoverySupervisorTest
    tests/presentation_recovery_supervisor_test.cpp
)
target_compile_features(PresentationRecoverySupervisorTest PRIVATE cxx_std_17)
target_link_libraries(PresentationRecoverySupervisorTest PRIVATE
    nearcast_presentation_win_gst_foundation
    nearcast_presentation_semantics
)
add_test(NAME PresentationRecoverySupervisorTest COMMAND PresentationRecoverySupervisorTest)

add_executable(PresentationWinGstExecutionFoundationTest
    tests/presentation_win_gst_execution_foundation_test.cpp
    src/media/gstreamer/GStreamerRuntime.cpp
    resources/presentation-dpi.manifest
)
target_compile_features(PresentationWinGstExecutionFoundationTest PRIVATE cxx_std_17)
target_include_directories(PresentationWinGstExecutionFoundationTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(PresentationWinGstExecutionFoundationTest PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_link_libraries(PresentationWinGstExecutionFoundationTest PRIVATE
    nearcast_presentation_win_gst_foundation
    nearcast_presentation_semantics
)
if(NEARCAST_HID_GSTREAMER_ENABLED)
    target_link_libraries(PresentationWinGstExecutionFoundationTest PRIVATE
        PkgConfig::GSTREAMER_HID
    )
    set(_nearcast_presentation_foundation_runtime_root "${_nearcast_hid_gstreamer_root}")
elseif(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    target_link_libraries(PresentationWinGstExecutionFoundationTest PRIVATE
        PkgConfig::GSTREAMER_RENDERER
    )
    set(_nearcast_presentation_foundation_runtime_root "${_gstreamer_root}")
endif()
if(MSVC AND (NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED))
    target_link_libraries(PresentationWinGstExecutionFoundationTest PRIVATE delayimp)
    target_link_options(PresentationWinGstExecutionFoundationTest PRIVATE
        /DELAYLOAD:gstapp-1.0-0.dll
        /DELAYLOAD:gstvideo-1.0-0.dll
        /DELAYLOAD:gstreamer-1.0-0.dll
        /DELAYLOAD:gobject-2.0-0.dll
        /DELAYLOAD:glib-2.0-0.dll
    )
endif()
if(NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    add_test(NAME PresentationWinGstExecutionFoundationTest
        COMMAND PresentationWinGstExecutionFoundationTest
            "${_nearcast_presentation_foundation_runtime_root}")
else()
    add_test(NAME PresentationWinGstExecutionFoundationTest
        COMMAND PresentationWinGstExecutionFoundationTest)
endif()
set_tests_properties(PresentationWinGstExecutionFoundationTest PROPERTIES TIMEOUT 45)
if(NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    add_test(NAME PresentationAudioPolicyWinGstTest COMMAND PresentationWinGstExecutionFoundationTest
        "${_nearcast_presentation_foundation_runtime_root}" --audio-policy-only)
    set_tests_properties(PresentationAudioPolicyWinGstTest PROPERTIES TIMEOUT 30)
    add_test(NAME PresentationNativeViewportTest COMMAND PresentationWinGstExecutionFoundationTest
        "${_nearcast_presentation_foundation_runtime_root}" --native-window-only)
    set_tests_properties(PresentationNativeViewportTest PROPERTIES TIMEOUT 45)
    add_test(NAME MeetingPreviewCanvasTest COMMAND PresentationWinGstExecutionFoundationTest
        "${_nearcast_presentation_foundation_runtime_root}" --compact-preview-only)
    set_tests_properties(MeetingPreviewCanvasTest PROPERTIES TIMEOUT 30)
    add_test(NAME PresentationAdaptiveCanvasAspectTest COMMAND PresentationWinGstExecutionFoundationTest
        "${_nearcast_presentation_foundation_runtime_root}" --adaptive-runtime-canvas-only)
    set_tests_properties(PresentationAdaptiveCanvasAspectTest PROPERTIES TIMEOUT 45
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications}")
    add_executable(PresentationAudioFidelityTest
        tests/presentation_audio_fidelity_test.cpp
        src/media/gstreamer/GStreamerRuntime.cpp)
    target_compile_features(PresentationAudioFidelityTest PRIVATE cxx_std_17)
    target_compile_definitions(PresentationAudioFidelityTest PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(PresentationAudioFidelityTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(PresentationAudioFidelityTest PRIVATE nearcast_presentation_win_gst_foundation
        nearcast_presentation_semantics)
    if(NEARCAST_HID_GSTREAMER_ENABLED)
        target_link_libraries(PresentationAudioFidelityTest PRIVATE PkgConfig::GSTREAMER_HID)
    else()
        target_link_libraries(PresentationAudioFidelityTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
    endif()
    add_test(NAME PresentationAudioFidelityTest COMMAND PresentationAudioFidelityTest
        "${_nearcast_presentation_foundation_runtime_root}")
    set_tests_properties(PresentationAudioFidelityTest PROPERTIES TIMEOUT 60
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_nearcast_presentation_foundation_runtime_root}/bin")
    # The session model links the same foundation object as the native graph.
    # It needs the configured DLL directory even when its test opens no graph.
    set_tests_properties(HidUnifiedPresentationSessionTest PROPERTIES TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_nearcast_presentation_foundation_runtime_root}/bin")
endif()

add_executable(PresentationAudioSegmentRecoveryTest
    tests/presentation_audio_segment_recovery_test.cpp
    src/media/gstreamer/GStreamerRuntime.cpp
)
target_compile_features(PresentationAudioSegmentRecoveryTest PRIVATE cxx_std_17)
target_include_directories(PresentationAudioSegmentRecoveryTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(PresentationAudioSegmentRecoveryTest PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(PresentationAudioSegmentRecoveryTest PRIVATE
    nearcast_presentation_win_gst_foundation nearcast_presentation_semantics)
if(NEARCAST_HID_GSTREAMER_ENABLED)
    target_link_libraries(PresentationAudioSegmentRecoveryTest PRIVATE PkgConfig::GSTREAMER_HID)
elseif(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    target_link_libraries(PresentationAudioSegmentRecoveryTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
endif()
if(MSVC AND (NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED))
    target_link_libraries(PresentationAudioSegmentRecoveryTest PRIVATE delayimp)
    target_link_options(PresentationAudioSegmentRecoveryTest PRIVATE
        /DELAYLOAD:gstapp-1.0-0.dll /DELAYLOAD:gstreamer-1.0-0.dll
        /DELAYLOAD:gobject-2.0-0.dll /DELAYLOAD:glib-2.0-0.dll)
endif()
if(NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    add_test(NAME PresentationAudioSegmentRecoveryTest COMMAND PresentationAudioSegmentRecoveryTest
        "${_nearcast_presentation_foundation_runtime_root}")
else()
    add_test(NAME PresentationAudioSegmentRecoveryTest COMMAND PresentationAudioSegmentRecoveryTest)
endif()
# Includes a fresh plugin registry scan plus single/two-session timed PCM runs.
set_tests_properties(PresentationAudioSegmentRecoveryTest PROPERTIES TIMEOUT 30)

add_executable(PresentationVideoReconnectTest
    tests/presentation_video_reconnect_test.cpp
    src/media/gstreamer/GStreamerRuntime.cpp
)
target_compile_features(PresentationVideoReconnectTest PRIVATE cxx_std_17)
target_include_directories(PresentationVideoReconnectTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(PresentationVideoReconnectTest PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(PresentationVideoReconnectTest PRIVATE
    nearcast_presentation_win_gst_foundation nearcast_presentation_semantics)
if(NEARCAST_HID_GSTREAMER_ENABLED)
    target_link_libraries(PresentationVideoReconnectTest PRIVATE PkgConfig::GSTREAMER_HID)
elseif(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    target_link_libraries(PresentationVideoReconnectTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
endif()
if(MSVC AND (NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED))
    target_link_libraries(PresentationVideoReconnectTest PRIVATE delayimp)
    target_link_options(PresentationVideoReconnectTest PRIVATE
        /DELAYLOAD:gstapp-1.0-0.dll /DELAYLOAD:gstvideo-1.0-0.dll
        /DELAYLOAD:gstreamer-1.0-0.dll /DELAYLOAD:gobject-2.0-0.dll /DELAYLOAD:glib-2.0-0.dll)
endif()
if(NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    add_test(NAME PresentationVideoReconnectTest COMMAND PresentationVideoReconnectTest
        "${_nearcast_presentation_foundation_runtime_root}")
else()
    add_test(NAME PresentationVideoReconnectTest COMMAND PresentationVideoReconnectTest)
endif()
set_tests_properties(PresentationVideoReconnectTest PROPERTIES TIMEOUT 30)

add_executable(PresentationEvidenceRecorderTest
    tests/presentation_evidence_recorder_test.cpp
    src/verification/PresentationEvidenceRecorder.cpp
)
target_compile_features(PresentationEvidenceRecorderTest PRIVATE cxx_std_17)
target_include_directories(PresentationEvidenceRecorderTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(PresentationEvidenceRecorderTest PRIVATE
    nlohmann_json::nlohmann_json
)
add_test(NAME PresentationEvidenceRecorderTest COMMAND PresentationEvidenceRecorderTest)

add_test(
    NAME NearCastCliVideoFrameRateValidationTest
    COMMAND powershell.exe
        -NoProfile
        -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/tests/nearcast_cli_frame_rate_test.ps1
        -NearCastExe $<TARGET_FILE:nearcast>
)
set_tests_properties(NearCastCliVideoFrameRateValidationTest PROPERTIES TIMEOUT 30)

# nearcast delay-loads GStreamer so the normal MF-only package remains
# independent from the SDK.  A HID-GStreamer or AirPlay test executable still
# needs the matching runtime directory on PATH before Windows enters wWinMain;
# otherwise the loader error is displayed by an invisible WIN32 dialog and the
# invalid-command-line test waits forever.  Use the SDK roots selected by this
# configure instead of relying on the developer machine's ambient PATH.
set(_nearcast_cli_runtime_path_modifications "")
if(NEARCAST_HID_GSTREAMER_ENABLED AND NEARCAST_HID_GSTREAMER_BIN_DIR)
    list(APPEND _nearcast_cli_runtime_path_modifications
        "PATH=path_list_prepend:${NEARCAST_HID_GSTREAMER_BIN_DIR}")
endif()
if(NEARCAST_AIRPLAY_UXPLAY_ENABLED AND NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR)
    list(APPEND _nearcast_cli_runtime_path_modifications
        "PATH=path_list_prepend:${NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR}")
endif()
if(_nearcast_cli_runtime_path_modifications)
    list(REMOVE_DUPLICATES _nearcast_cli_runtime_path_modifications)
    set_tests_properties(NearCastCliVideoFrameRateValidationTest PROPERTIES
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications}"
    )
endif()

add_test(
    NAME AxentHidBoundaryTest
    COMMAND ${CMAKE_COMMAND}
        -DNEARCAST_REPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/verify_axent_hid_boundary.cmake
)

add_test(
    NAME UxPlayReleaseNonceGenerationTest
    COMMAND ${CMAKE_COMMAND}
        -DNEARCAST_REPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/verify_uxplay_release_nonce.cmake
)

if(NEARCAST_ENABLE_AXENT_EMBEDDED)
    add_executable(AxentDeviceInventoryTest
        tests/axent_device_inventory_test.cpp
        src/sources/AxentDeviceInventory.cpp
    )

    target_compile_features(AxentDeviceInventoryTest PRIVATE cxx_std_17)
    target_include_directories(AxentDeviceInventoryTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(AxentDeviceInventoryTest PRIVATE
        axent::libaxent
        ole32
        shell32
    )

    add_test(NAME AxentDeviceInventoryTest COMMAND AxentDeviceInventoryTest)

    add_executable(AxentDeviceInventoryHostTest
        tests/axent_device_inventory_host_test.cpp
        src/sources/AxentDeviceInventory.cpp
    )

    target_compile_features(AxentDeviceInventoryHostTest PRIVATE cxx_std_17)
    target_include_directories(AxentDeviceInventoryHostTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(AxentDeviceInventoryHostTest PRIVATE
        axent::libaxent
        ole32
        shell32
    )

    add_test(NAME AxentDeviceInventoryHostTest COMMAND AxentDeviceInventoryHostTest)

    add_executable(AxentBuildProofTest
        tests/axent_build_proof_test.cpp
    )

    target_compile_features(AxentBuildProofTest PRIVATE cxx_std_17)
    target_link_libraries(AxentBuildProofTest PRIVATE
        axent::libaxent
    )

    add_test(NAME AxentBuildProofTest COMMAND AxentBuildProofTest)

    add_executable(AxentMediaBridgeTest
        tests/axent_media_bridge_test.cpp
        src/sources/AxentMediaBridge.cpp
    )

    target_compile_features(AxentMediaBridgeTest PRIVATE cxx_std_17)
    target_include_directories(AxentMediaBridgeTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(AxentMediaBridgeTest PRIVATE
        axent::libaxent
    )

    add_test(NAME AxentMediaBridgeTest COMMAND AxentMediaBridgeTest)

    add_executable(HidReceiverProviderIntegrationTest
        tests/hid_receiver_provider_integration_test.cpp
        src/media/gstreamer/GStreamerRuntime.cpp
        src/sources/AxentMediaBridge.cpp
        src/sources/HidReceiverProvider.cpp
    )

    target_compile_features(HidReceiverProviderIntegrationTest PRIVATE cxx_std_17)
    target_include_directories(HidReceiverProviderIntegrationTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(HidReceiverProviderIntegrationTest PRIVATE
        axent::libaxent
        nearcast_presentation_win_gst_foundation
    )
    if(NEARCAST_HID_GSTREAMER_ENABLED)
        target_link_libraries(HidReceiverProviderIntegrationTest PRIVATE
            PkgConfig::GSTREAMER_HID)
    elseif(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
        target_link_libraries(HidReceiverProviderIntegrationTest PRIVATE
            PkgConfig::GSTREAMER_RENDERER)
    endif()

    if(NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED)
        add_test(NAME HidReceiverProviderIntegrationTest
            COMMAND HidReceiverProviderIntegrationTest
                "${_nearcast_presentation_foundation_runtime_root}")
        set_tests_properties(HidReceiverProviderIntegrationTest PROPERTIES
            TIMEOUT 30
            ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications}"
        )
    endif()

    add_executable(EmbeddedAxentSourceTest
        tests/embedded_axent_source_test.cpp
        src/airplay/AirPlayOverlayStatus.cpp
        src/sources/AxentDeviceInventory.cpp
        src/sources/EmbeddedAxentSource.cpp
        src/sources/AxentMediaBridge.cpp
        src/sources/HidReceiverProvider.cpp
        src/CastSourceCoordinator.cpp
        src/media/MediaCore.cpp
        src/media/gstreamer/GStreamerRuntime.cpp
        src/media/gstreamer/GStreamerAudioCaps.cpp
        src/media/gstreamer/GStreamerSplitBackend.cpp
        src/media/render/win32/MediaRenderHost.cpp
        src/verification/PresentationEvidenceRecorder.cpp
        src/Log.cpp
    )

    target_compile_features(EmbeddedAxentSourceTest PRIVATE cxx_std_17)
    target_include_directories(EmbeddedAxentSourceTest PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/generated
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        # ControlOperationSource is an intentionally private Axent producer
        # seam used only to make cancellation/late-completion races
        # deterministic in this characterization target.  Do not expose
        # Axent's private source tree to production NearCast targets.
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/axent/src
    )
    target_compile_definitions(EmbeddedAxentSourceTest PRIVATE
        NEARCAST_MEDIA_CORE_TESTING=1
        UNICODE
        _UNICODE
        WINVER=0x0A00
        _WIN32_WINNT=0x0A00
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        NEARCAST_ENABLE_AXENT_EMBEDDED=1
    )
    target_link_libraries(EmbeddedAxentSourceTest PRIVATE
        axent::libaxent
        axent::control_contract
        nearcast_presentation_win_gst_foundation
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
        advapi32
        mmdevapi
        propsys
        shell32
    )
    if(NEARCAST_HID_GSTREAMER_ENABLED)
        target_link_libraries(EmbeddedAxentSourceTest PRIVATE
            PkgConfig::GSTREAMER_HID)
    elseif(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
        target_link_libraries(EmbeddedAxentSourceTest PRIVATE
            PkgConfig::GSTREAMER_RENDERER)
    endif()
    if(MSVC AND (NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED))
        target_link_libraries(EmbeddedAxentSourceTest PRIVATE delayimp)
        target_link_options(EmbeddedAxentSourceTest PRIVATE
            /DELAYLOAD:gstapp-1.0-0.dll
            /DELAYLOAD:gstreamer-1.0-0.dll
            /DELAYLOAD:gobject-2.0-0.dll
            /DELAYLOAD:glib-2.0-0.dll
            /DELAYLOAD:gstaudio-1.0-0.dll
        )
    endif()

    add_test(NAME EmbeddedAxentSourceTest
        COMMAND EmbeddedAxentSourceTest
            "${_nearcast_presentation_foundation_runtime_root}")
    set_tests_properties(EmbeddedAxentSourceTest PROPERTIES
        TIMEOUT 45
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications}"
    )
endif()

add_executable(AirPlayOverlayStatusTest
    tests/airplay_overlay_status_test.cpp
    src/airplay/AirPlayOverlayStatus.cpp
)
target_compile_features(AirPlayOverlayStatusTest PRIVATE cxx_std_17)
target_include_directories(AirPlayOverlayStatusTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME AirPlayOverlayStatusTest COMMAND AirPlayOverlayStatusTest)

add_executable(AirPlayEventPayloadTest
    tests/airplay_event_payload_test.cpp
)
target_compile_features(AirPlayEventPayloadTest PRIVATE cxx_std_17)
target_include_directories(AirPlayEventPayloadTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(AirPlayEventPayloadTest PRIVATE
    axent::control_contract
)
add_test(NAME AirPlayEventPayloadTest COMMAND AirPlayEventPayloadTest)

add_executable(AirPlayAuthArgumentsTest
    tests/airplay_auth_arguments_test.cpp
)
target_compile_features(AirPlayAuthArgumentsTest PRIVATE cxx_std_17)
target_include_directories(AirPlayAuthArgumentsTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME AirPlayAuthArgumentsTest COMMAND AirPlayAuthArgumentsTest)

add_executable(AudioTimelineTest
    tests/audio_timeline_test.cpp
)

target_compile_features(AudioTimelineTest PRIVATE cxx_std_17)
target_include_directories(AudioTimelineTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

add_test(NAME AudioTimelineTest COMMAND AudioTimelineTest)

add_executable(GStreamerAudioCapsTest
    tests/gstreamer_audio_caps_test.cpp
    src/media/gstreamer/GStreamerAudioCaps.cpp
)
target_compile_features(GStreamerAudioCapsTest PRIVATE cxx_std_17)
target_include_directories(GStreamerAudioCapsTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME GStreamerAudioCapsTest COMMAND GStreamerAudioCapsTest)

add_executable(GStreamerAudioRecoveryPolicyTest
    tests/gstreamer_audio_recovery_policy_test.cpp
)
target_compile_features(GStreamerAudioRecoveryPolicyTest PRIVATE cxx_std_17)
target_include_directories(GStreamerAudioRecoveryPolicyTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME GStreamerAudioRecoveryPolicyTest COMMAND GStreamerAudioRecoveryPolicyTest)

add_executable(BonjourInstallRetryTest
    tests/bonjour_install_retry_test.cpp
    src/runtime/BonjourInstallRetry.cpp
)
target_compile_features(BonjourInstallRetryTest PRIVATE cxx_std_17)
target_include_directories(BonjourInstallRetryTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME BonjourInstallRetryTest COMMAND BonjourInstallRetryTest)

add_executable(AirPlayStartupSupervisorTest
    tests/airplay_startup_supervisor_test.cpp
    src/airplay/AirPlayStartupSupervisor.cpp
)
target_compile_features(AirPlayStartupSupervisorTest PRIVATE cxx_std_17)
target_include_directories(AirPlayStartupSupervisorTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME AirPlayStartupSupervisorTest COMMAND AirPlayStartupSupervisorTest)

if(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    add_executable(AirPlayReceiverHostPendingTest
        tests/airplay_receiver_host_pending_test.cpp
        src/airplay/AirPlayReceiverHost.cpp
        src/airplay/AirPlayStartupSupervisor.cpp
        src/CastSourceCoordinator.cpp
        src/Log.cpp
    )
    target_compile_features(AirPlayReceiverHostPendingTest PRIVATE cxx_std_17)
    target_include_directories(AirPlayReceiverHostPendingTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(AirPlayReceiverHostPendingTest PRIVATE
        NEARCAST_ENABLE_AIRPLAY_UXPLAY=1
        NEARCAST_AIRPLAY_HOST_TESTING=1
        UNICODE
        _UNICODE
        WINVER=0x0A00
        _WIN32_WINNT=0x0A00
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    target_link_libraries(AirPlayReceiverHostPendingTest PRIVATE
        nearcast_uxplay_runtime
        axent::control_contract
        shell32
    )
    add_test(NAME AirPlayReceiverHostPendingTest COMMAND AirPlayReceiverHostPendingTest)
    set_tests_properties(AirPlayReceiverHostPendingTest PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}"
    )
endif()

add_executable(AirPlayReceiverHostSessionTest
    tests/airplay_receiver_host_session_test.cpp
    src/airplay/AirPlayReceiverHost.cpp
    src/airplay/AirPlayStartupSupervisor.cpp
    src/CastSourceCoordinator.cpp
    src/Log.cpp
)
target_compile_features(AirPlayReceiverHostSessionTest PRIVATE cxx_std_17)
target_include_directories(AirPlayReceiverHostSessionTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(AirPlayReceiverHostSessionTest PRIVATE
    NEARCAST_ENABLE_AIRPLAY_UXPLAY=1
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_link_libraries(AirPlayReceiverHostSessionTest PRIVATE
    axent::control_contract
    shell32
)
add_test(NAME AirPlayReceiverHostSessionTest COMMAND AirPlayReceiverHostSessionTest)
set_tests_properties(AirPlayReceiverHostSessionTest PROPERTIES TIMEOUT 20)

add_executable(WindowsRuntimePrerequisitesTest
    tests/windows_runtime_prerequisites_test.cpp
    src/runtime/WindowsRuntimePrerequisites.cpp
)
target_compile_features(WindowsRuntimePrerequisitesTest PRIVATE cxx_std_17)
target_include_directories(WindowsRuntimePrerequisitesTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(WindowsRuntimePrerequisitesTest PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_link_libraries(WindowsRuntimePrerequisitesTest PRIVATE
    advapi32
    shell32
)
add_test(NAME WindowsRuntimePrerequisitesTest COMMAND WindowsRuntimePrerequisitesTest)

add_executable(GStreamerH264ContractTest
    tests/gstreamer_h264_contract_test.cpp
)
target_compile_features(GStreamerH264ContractTest PRIVATE cxx_std_17)
target_include_directories(GStreamerH264ContractTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME GStreamerH264ContractTest COMMAND GStreamerH264ContractTest)

add_executable(HidGstSplitPolicyTest
    tests/hid_gst_split_policy_test.cpp
)
target_compile_features(HidGstSplitPolicyTest PRIVATE cxx_std_17)
target_include_directories(HidGstSplitPolicyTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
add_test(NAME HidGstSplitPolicyTest COMMAND HidGstSplitPolicyTest)

if(NEARCAST_HID_GSTREAMER_ENABLED OR NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    add_executable(GStreamerRuntimeSmokeTest
        tests/gstreamer_runtime_smoke_test.cpp
        src/media/gstreamer/GStreamerRuntime.cpp
    )
    target_compile_features(GStreamerRuntimeSmokeTest PRIVATE cxx_std_17)
    target_include_directories(GStreamerRuntimeSmokeTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(GStreamerRuntimeSmokeTest PRIVATE
        NEARCAST_ENABLE_GSTREAMER_RUNTIME=1
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    target_link_libraries(GStreamerRuntimeSmokeTest PRIVATE
        nearcast_presentation_win_gst_foundation
    )
    if(NEARCAST_HID_GSTREAMER_ENABLED)
        set(_nearcast_gstreamer_smoke_root "${_nearcast_hid_gstreamer_root}")
        target_link_libraries(GStreamerRuntimeSmokeTest PRIVATE
            PkgConfig::GSTREAMER_HID
        )
    else()
        set(_nearcast_gstreamer_smoke_root "${_gstreamer_root}")
        target_link_libraries(GStreamerRuntimeSmokeTest PRIVATE
            PkgConfig::GSTREAMER_RENDERER
        )
    endif()
    if(MSVC)
        target_link_libraries(GStreamerRuntimeSmokeTest PRIVATE delayimp)
        target_link_options(GStreamerRuntimeSmokeTest PRIVATE
            /DELAYLOAD:gstreamer-1.0-0.dll
            /DELAYLOAD:gobject-2.0-0.dll
            /DELAYLOAD:glib-2.0-0.dll
        )
    endif()
    add_test(
        NAME GStreamerRuntimeSmokeTest
        COMMAND GStreamerRuntimeSmokeTest "${_nearcast_gstreamer_smoke_root}"
    )
    # Plugin scanning on a cold Windows machine (especially when the AirPlay
    # and HID SDKs share a registry) can legitimately take several seconds.
    # Keep the smoke test bounded, but leave enough headroom to avoid turning
    # a healthy READY→NULL check into a load-dependent timeout.
    set_tests_properties(GStreamerRuntimeSmokeTest PROPERTIES TIMEOUT 30)
endif()

add_executable(MediaCoreRecoveryTest
    tests/media_core_recovery_test.cpp
    src/media/MediaCore.cpp
    src/media/gstreamer/GStreamerAudioCaps.cpp
    src/media/gstreamer/GStreamerSplitBackend.cpp
    src/media/render/win32/MediaRenderHost.cpp
)

target_compile_features(MediaCoreRecoveryTest PRIVATE cxx_std_17)
target_include_directories(MediaCoreRecoveryTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(MediaCoreRecoveryTest PRIVATE
    NEARCAST_MEDIA_CORE_TESTING=1
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_link_libraries(MediaCoreRecoveryTest PRIVATE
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
    advapi32
    mmdevapi
    propsys
    shell32
)

add_test(NAME MediaCoreRecoveryTest COMMAND MediaCoreRecoveryTest)
set_tests_properties(MediaCoreRecoveryTest PROPERTIES TIMEOUT 15)

if(NEARCAST_AIRPLAY_UXPLAY_ENABLED)
    add_executable(AirPlayProtocolProbe tools/airplay_protocol_probe.cpp)
    find_library(_nearcast_webcast_webrtc NAMES gstwebrtc-1.0 PATHS "${_nearcast_presentation_foundation_runtime_root}/lib" NO_DEFAULT_PATH)
    find_library(_nearcast_webcast_sdp NAMES gstsdp-1.0 PATHS "${_nearcast_presentation_foundation_runtime_root}/lib" NO_DEFAULT_PATH)
    if(_nearcast_webcast_webrtc AND _nearcast_webcast_sdp)
        if(NOT TARGET OpenSSL::SSL OR NOT TARGET ixwebsocket)
            message(FATAL_ERROR "Unified WebCast local HTTPS fallback requires OpenSSL and IXWebSocket.")
        endif()
        # Axent's generic WS dependency normally builds without TLS. Enable its
        # existing OpenSSL implementation for our product-owned LAN service;
        # no AXTP transport or Core policy is added or modified.
        get_target_property(_nearcast_ix_definitions ixwebsocket COMPILE_DEFINITIONS)
        if(NOT "IXWEBSOCKET_USE_TLS" IN_LIST _nearcast_ix_definitions)
            target_compile_definitions(ixwebsocket PUBLIC IXWEBSOCKET_USE_TLS IXWEBSOCKET_USE_OPEN_SSL)
        elseif(NOT "IXWEBSOCKET_USE_OPEN_SSL" IN_LIST _nearcast_ix_definitions)
            message(FATAL_ERROR "Local WebCast requires the reviewed IXWebSocket OpenSSL backend.")
        endif()
        include(cmake/LocalWebCastIXTLS.cmake)
        nearcast_local_webcast_ix_tls(_nearcast_ix_openssl _nearcast_ix_server)
        get_target_property(_nearcast_ix_sources ixwebsocket SOURCES)
        list(FILTER _nearcast_ix_sources EXCLUDE REGEX "(^|/)(IXSocketOpenSSL|IXSocketServer)\\.cpp$")
        set_property(TARGET ixwebsocket PROPERTY SOURCES ${_nearcast_ix_sources})
        target_sources(ixwebsocket PRIVATE ${_nearcast_ix_openssl} ${_nearcast_ix_server})
        target_link_libraries(ixwebsocket PUBLIC OpenSSL::SSL OpenSSL::Crypto crypt32)
        add_library(nearcast_webcast_local STATIC src/webcast/LocalWebCastBackend.cpp)
        target_compile_features(nearcast_webcast_local PUBLIC cxx_std_17)
        target_compile_definitions(nearcast_webcast_local PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
        target_compile_options(nearcast_webcast_local PRIVATE /utf-8)
        target_include_directories(nearcast_webcast_local PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src PRIVATE ${NEARCAST_DNSSD_INCLUDE_DIR})
        target_link_libraries(nearcast_webcast_local PUBLIC nearcast_webcast_signaling PRIVATE ixwebsocket OpenSSL::SSL OpenSSL::Crypto ws2_32 iphlpapi shell32 ole32 advapi32 "${NEARCAST_DNSSD_LIBRARY}")
        add_library(nearcast_webcast_native STATIC src/webcast/GstWebRtcReceiver.cpp src/webcast/WebCastReceiverProvider.cpp src/webcast/WebCastUnifiedHost.cpp)
        target_compile_features(nearcast_webcast_native PUBLIC cxx_std_17)
        target_compile_definitions(nearcast_webcast_native PUBLIC GST_USE_UNSTABLE_API)
        target_link_libraries(nearcast_webcast_native PUBLIC nearcast_webcast_signaling nearcast_webcast_transport nearcast_webcast_local nearcast_presentation_win_gst_foundation
            "${_nearcast_webcast_webrtc}" "${_nearcast_webcast_sdp}")
        if(NEARCAST_HID_GSTREAMER_ENABLED)
            target_link_libraries(nearcast_webcast_native PUBLIC PkgConfig::GSTREAMER_HID)
        else()
            target_link_libraries(nearcast_webcast_native PUBLIC PkgConfig::GSTREAMER_RENDERER)
        endif()
        add_executable(WebCastNativeMediaTest tests/webcast_native_media_test.cpp src/media/gstreamer/GStreamerRuntime.cpp)
        target_link_libraries(WebCastNativeMediaTest PRIVATE nearcast_webcast_native)
        target_compile_definitions(WebCastNativeMediaTest PRIVATE NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
        add_test(NAME WebCastNativeMediaTest COMMAND WebCastNativeMediaTest)
        set_tests_properties(WebCastNativeMediaTest PROPERTIES TIMEOUT 75 ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications}")
        add_test(NAME WebCastManualKickTest COMMAND WebCastNativeMediaTest --manual-kick-only)
        set_tests_properties(WebCastManualKickTest PROPERTIES TIMEOUT 60 ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications}")
        add_test(NAME WebCastMissingRuntimeTest COMMAND WebCastNativeMediaTest --missing-runtime-only)
        set_tests_properties(WebCastMissingRuntimeTest PROPERTIES TIMEOUT 30 ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications}")
        add_executable(WebCastLocalFallbackTest tests/webcast_local_fallback_test.cpp src/media/gstreamer/GStreamerRuntime.cpp)
        target_link_libraries(WebCastLocalFallbackTest PRIVATE nearcast_webcast_native ixwebsocket OpenSSL::SSL OpenSSL::Crypto ws2_32)
        target_include_directories(WebCastLocalFallbackTest PRIVATE ${NEARCAST_DNSSD_INCLUDE_DIR})
        target_compile_definitions(WebCastLocalFallbackTest PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
        add_test(NAME WebCastLocalFallbackTest COMMAND WebCastLocalFallbackTest --fallback-only)
        set_tests_properties(WebCastLocalFallbackTest PROPERTIES TIMEOUT 90 ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR}")
        add_test(NAME WebCastDiscoveryEndpointTest COMMAND WebCastLocalFallbackTest --discovery-only)
        set_tests_properties(WebCastDiscoveryEndpointTest PROPERTIES TIMEOUT 60 ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR}")
    endif()
    target_link_libraries(AirPlayProtocolProbe PRIVATE nearcast_airplay_protocol_service)
    add_library(nearcast_airplay_unified STATIC src/airplay/AirPlayReceiverProvider.cpp)
    target_link_libraries(nearcast_airplay_unified PUBLIC nearcast_airplay_protocol_service nearcast_presentation_win_gst_foundation)
    add_executable(AirPlayUnifiedReceiver tools/airplay_protocol_probe.cpp src/media/gstreamer/GStreamerRuntime.cpp)
    target_compile_definitions(AirPlayUnifiedReceiver PRIVATE NEARCAST_AIRPLAY_UNIFIED_RECEIVER=1
        NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
    # All GStreamer/DXGI workers must share the host's physical-pixel coordinates.
    # UI-thread awareness alone lets caps renegotiation recreate a half-size
    # swapchain at 200% DPI until a UI-thread WM_SIZE corrects it.
    target_sources(AirPlayUnifiedReceiver PRIVATE resources/presentation-dpi.manifest)
    target_link_libraries(AirPlayUnifiedReceiver PRIVATE nearcast_airplay_unified)
    if(TARGET nearcast_webcast_native)
        target_compile_definitions(AirPlayUnifiedReceiver PRIVATE NEARCAST_WITH_WEBCAST=1)
        target_link_libraries(AirPlayUnifiedReceiver PRIVATE nearcast_webcast_native)
    endif()
    add_library(nearcast_presentation_controls_win STATIC src/ui/PresentationControlsHost.cpp src/ui/AirPlayPasswordToast.cpp src/ui/TouchMouseHalo.cpp)
    target_include_directories(nearcast_presentation_controls_win PRIVATE ${NEARCAST_WEBVIEW2_INCLUDE_DIR})
    target_compile_definitions(nearcast_presentation_controls_win PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(nearcast_presentation_controls_win PRIVATE /utf-8)
    target_link_libraries(nearcast_presentation_controls_win PUBLIC nearcast_presentation_controls user32 gdi32 ole32 dwmapi gdiplus advapi32)
    add_executable(ChromeTextRasterTest tests/chrome_text_raster_test.cpp)
    target_include_directories(ChromeTextRasterTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(ChromeTextRasterTest PRIVATE cxx_std_17)
    target_compile_definitions(ChromeTextRasterTest PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(ChromeTextRasterTest PRIVATE user32 gdi32 gdiplus)
    add_test(NAME ChromeTextRasterTest COMMAND ChromeTextRasterTest)
    # Test-only resources must not depend on the application's build allocation.
    configure_file(tests/icon_resources.rc.in generated/test-icon-resources.rc @ONLY)
    add_executable(WindowIconResourcesTest tests/window_icon_resources_test.cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/test-icon-resources.rc")
    target_include_directories(WindowIconResourcesTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(WindowIconResourcesTest PRIVATE cxx_std_17)
    target_compile_definitions(WindowIconResourcesTest PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(WindowIconResourcesTest PRIVATE user32 gdi32 advapi32)
    add_test(NAME WindowIconResourcesTest COMMAND WindowIconResourcesTest)
    target_link_libraries(AirPlayUnifiedReceiver PRIVATE nearcast_presentation_controls_win)
    find_file(_nearcast_controls_webview_loader WebView2Loader.dll
        PATHS "${NEARCAST_AIRPLAY_PREBUILT_ROOT}/webview2/runtimes/win-x64/native"
              "${WEBVIEW2_ROOT}/runtimes/win-x64/native"
              "${NEARCAST_WEBVIEW2_INCLUDE_DIR}/../../../runtimes/win-x64/native" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    add_custom_command(TARGET AirPlayUnifiedReceiver POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_nearcast_controls_webview_loader}" "$<TARGET_FILE_DIR:AirPlayUnifiedReceiver>/WebView2Loader.dll")
    add_executable(PresentationControlsWebViewTest tests/presentation_controls_webview_test.cpp
        src/media/gstreamer/GStreamerRuntime.cpp resources/presentation-dpi.manifest "${CMAKE_CURRENT_BINARY_DIR}/generated/test-icon-resources.rc")
    target_link_libraries(PresentationControlsWebViewTest PRIVATE nearcast_presentation_controls_win nearcast_presentation_win_gst_foundation)
    target_include_directories(PresentationControlsWebViewTest PRIVATE ${NEARCAST_WEBVIEW2_INCLUDE_DIR})
    target_compile_options(PresentationControlsWebViewTest PRIVATE /utf-8)
    target_compile_definitions(PresentationControlsWebViewTest PRIVATE NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
    if(NEARCAST_HID_GSTREAMER_ENABLED)
        target_link_libraries(PresentationControlsWebViewTest PRIVATE PkgConfig::GSTREAMER_HID)
    else()
        target_link_libraries(PresentationControlsWebViewTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
    endif()
    add_custom_command(TARGET PresentationControlsWebViewTest POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_nearcast_controls_webview_loader}" "$<TARGET_FILE_DIR:PresentationControlsWebViewTest>/WebView2Loader.dll")
    set(_nearcast_presentation_test_output "${CMAKE_CURRENT_BINARY_DIR}/Testing/presentation")
    file(MAKE_DIRECTORY "${_nearcast_presentation_test_output}")
    add_test(NAME PresentationControlsWebViewTest COMMAND PresentationControlsWebViewTest --host-only)
    add_test(NAME PresentationChromeMaterialTest COMMAND PresentationControlsWebViewTest --material-only)
    add_test(NAME PresentationNativeBackdropTest COMMAND PresentationControlsWebViewTest --native-backdrop-only)
    add_test(NAME PresentationControlsPageTest COMMAND PresentationControlsWebViewTest --page-only)
    add_test(NAME PresentationWindowPreferencesTest COMMAND PresentationControlsWebViewTest --window-preferences-only)
    set_tests_properties(PresentationWindowPreferencesTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    find_program(NEARCAST_TEST_NODE NAMES node)
    if(NEARCAST_TEST_NODE AND EXISTS "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe")
        add_test(NAME PresentationLayoutSelectorTest COMMAND "${NEARCAST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/presentation_layout_selector_test.mjs"
            --page-exe "$<TARGET_FILE:PresentationControlsWebViewTest>" "${_nearcast_presentation_test_output}/layout-selector-test")
        set_tests_properties(PresentationLayoutSelectorTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
            ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
        add_test(NAME PresentationToastLocaleTest COMMAND "${NEARCAST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/presentation_toast_locale_test.mjs"
            "$<TARGET_FILE:PresentationControlsWebViewTest>" "${_nearcast_presentation_test_output}/toast-locale-test")
        set_tests_properties(PresentationToastLocaleTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
            ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    endif()
    add_test(NAME PresentationSourceControlsTest COMMAND PresentationControlsWebViewTest --compact-only)
    add_test(NAME PresentationSourceExpandTest COMMAND PresentationControlsWebViewTest --source-expand-only)
    set_tests_properties(PresentationSourceExpandTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
        WORKING_DIRECTORY "${_nearcast_presentation_test_output}"
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    add_test(NAME PresentationSourceMaterialTest COMMAND PresentationControlsWebViewTest --source-material-only)
    add_test(NAME PresentationSourceD3DMaterialTest COMMAND PresentationControlsWebViewTest --source-d3d-material-only)
    add_test(NAME PresentationSourceH264MaterialTest COMMAND PresentationControlsWebViewTest --source-h264-material-only)
    add_test(NAME PresentationSourceContrastTest COMMAND PresentationControlsWebViewTest --source-contrast-only)
    add_test(NAME PresentationSourcePatternTest COMMAND PresentationControlsWebViewTest --source-pattern-only)
    # C++/WinRT uses C++20; keep the existing UI fixtures' C++17 UTF-8 contract.
    add_executable(PresentationCaptureGuardTest tests/presentation_capture_guard_test.cpp resources/presentation-dpi.manifest)
    target_compile_features(PresentationCaptureGuardTest PRIVATE cxx_std_20)
    target_link_libraries(PresentationCaptureGuardTest PRIVATE nearcast_presentation_controls_win windowsapp d3d11 dxgi)
    add_custom_command(TARGET PresentationCaptureGuardTest POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_nearcast_controls_webview_loader}" "$<TARGET_FILE_DIR:PresentationCaptureGuardTest>/WebView2Loader.dll")
    add_test(NAME PresentationSelfCaptureGuardTest COMMAND PresentationCaptureGuardTest --guard)
    add_test(NAME PresentationSelfCaptureDefaultTest COMMAND PresentationCaptureGuardTest)
    set_tests_properties(PresentationControlsWebViewTest PresentationChromeMaterialTest PresentationNativeBackdropTest PresentationControlsPageTest PresentationSourceControlsTest PresentationSourceMaterialTest PresentationSourceD3DMaterialTest PresentationSourceH264MaterialTest PresentationSourceContrastTest PresentationSourcePatternTest PresentationSelfCaptureGuardTest PresentationSelfCaptureDefaultTest PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
        WORKING_DIRECTORY "${_nearcast_presentation_test_output}"
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    add_test(NAME PresentationCaptionDragTest COMMAND PresentationControlsWebViewTest --drag-only)
    option(NEARCAST_ENABLE_NATIVE_TOUCH_DIAGNOSTICS "Register the standalone Win32 touch probe" OFF)
    if(NEARCAST_ENABLE_NATIVE_TOUCH_DIAGNOSTICS)
        foreach(_nearcast_probe_mode IN ITEMS baseline primary system-clock system-primary staggered)
            set(_nearcast_probe_test "PresentationNativeTouchProbe-${_nearcast_probe_mode}")
            add_test(NAME ${_nearcast_probe_test} COMMAND PresentationControlsWebViewTest --native-touch-probe ${_nearcast_probe_mode})
            set_tests_properties(${_nearcast_probe_test} PROPERTIES TIMEOUT 15 RUN_SERIAL TRUE
                ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
        endforeach()
    endif()
    add_test(NAME PresentationTouchbackModeTest COMMAND PresentationControlsWebViewTest --touchback-only)
    add_test(NAME PresentationTouchbackWindowOrderTest COMMAND PresentationControlsWebViewTest --touchback-window-order-only)
    add_test(NAME PresentationSelfCaptureInputTest COMMAND PresentationControlsWebViewTest --touchback-only)
    set_tests_properties(PresentationSelfCaptureInputTest PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE
        WORKING_DIRECTORY "${_nearcast_presentation_test_output}"
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR};NEARCAST_SELF_CAPTURE_GUARD=set:1")
    set_tests_properties(PresentationTouchbackModeTest PresentationTouchbackWindowOrderTest PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE
        WORKING_DIRECTORY "${_nearcast_presentation_test_output}"
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    set_tests_properties(PresentationCaptionDragTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    add_test(NAME WebCastCodePromptTest COMMAND PresentationControlsWebViewTest --webcast-code-only)
    set_tests_properties(WebCastCodePromptTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    if(NEARCAST_ENABLE_AXENT_EMBEDDED)
        add_library(nearcast_mixed_unified STATIC
            src/sources/UnifiedHidReceiverHost.cpp
            src/sources/AxentInputProducer.cpp
            src/sources/AxentDeviceInventory.cpp
            src/sources/HidReceiverProvider.cpp
            src/sources/AxentMediaBridge.cpp
            src/airplay/MixedPresentationRetention.cpp)
        target_compile_features(nearcast_mixed_unified PUBLIC cxx_std_17)
        target_link_libraries(nearcast_mixed_unified PUBLIC nearcast_airplay_unified nearcast_unified_input_owner axent::libaxent ole32 shell32)
        add_executable(UnifiedHidTouchbackTest tests/unified_hid_touchback_test.cpp src/media/gstreamer/GStreamerRuntime.cpp)
        target_link_libraries(UnifiedHidTouchbackTest PRIVATE nearcast_mixed_unified axent::axtp_adapter_test_support)
        if(NEARCAST_HID_GSTREAMER_ENABLED)
            target_link_libraries(UnifiedHidTouchbackTest PRIVATE PkgConfig::GSTREAMER_HID)
        else()
            target_link_libraries(UnifiedHidTouchbackTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
        endif()
        if(TARGET OpenSSL::applink)
            target_link_libraries(UnifiedHidTouchbackTest PRIVATE OpenSSL::applink)
        endif()
        target_compile_definitions(UnifiedHidTouchbackTest PRIVATE NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
        add_test(NAME UnifiedHidTouchbackTest COMMAND UnifiedHidTouchbackTest)
        set_tests_properties(UnifiedHidTouchbackTest PROPERTIES TIMEOUT 45
            ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
        target_compile_definitions(AirPlayUnifiedReceiver PRIVATE NEARCAST_AIRPLAY_WITH_HID=1)
        target_link_libraries(AirPlayUnifiedReceiver PRIVATE nearcast_mixed_unified)
        if(TARGET nearcast_webcast_native)
            add_library(nearcast_unified_host STATIC
                src/casting/UnifiedCastHost.cpp src/casting/UnifiedAppConfiguration.cpp src/control/UnifiedRuntimeControl.cpp)
            target_include_directories(nearcast_unified_host PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
            target_compile_definitions(nearcast_unified_host PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
                NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
            target_compile_options(nearcast_unified_host PRIVATE /utf-8)
            target_compile_definitions(nearcast_unified_host PUBLIC NEARCAST_WITH_UNIFIED_HOST=1)
            target_link_libraries(nearcast_unified_host PUBLIC nearcast_mixed_unified nearcast_unified_input_owner nearcast_webcast_native
                nearcast_presentation_controls_win nearcast_unified_control nearcast_control_plane shell32 advapi32)
            target_link_libraries(nearcast PRIVATE nearcast_unified_host)
            if(MSVC)
                # These imports arrive with WebCast/IXWebSocket. Resolve them
                # only after the product bootstrap installs its owned runtime
                # DLL directories; an SDK PATH must not be required to launch.
                target_link_options(nearcast PRIVATE
                    /DELAYLOAD:gstwebrtc-1.0-0.dll
                    /DELAYLOAD:gstsdp-1.0-0.dll
                    /DELAYLOAD:libssl-3-x64.dll)
            endif()
            target_compile_definitions(nearcast PRIVATE NEARCAST_WITH_UNIFIED_HOST=1)
            # The formal App must be runnable when built on its own. A full
            # build used to mask this dependency via the probe/UI test targets.
            add_custom_command(TARGET nearcast POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_nearcast_controls_webview_loader}" "$<TARGET_FILE_DIR:nearcast>/WebView2Loader.dll")
            target_link_libraries(AirPlayUnifiedReceiver PRIVATE nearcast_unified_host)
            target_compile_definitions(AirPlayUnifiedReceiver PRIVATE NEARCAST_WITH_UNIFIED_HOST=1)
            add_executable(UnifiedControlHostIntegrationTest tests/unified_control_host_integration_test.cpp
                src/media/gstreamer/GStreamerRuntime.cpp resources/presentation-dpi.manifest)
            target_link_libraries(UnifiedControlHostIntegrationTest PRIVATE nearcast_unified_host ixwebsocket bcrypt oleaut32)
            if(TARGET OpenSSL::applink)
                target_link_libraries(UnifiedControlHostIntegrationTest PRIVATE OpenSSL::applink)
            endif()
            target_compile_definitions(UnifiedControlHostIntegrationTest PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
            add_test(NAME UnifiedControlHostIntegrationTest COMMAND UnifiedControlHostIntegrationTest)
            add_test(NAME UnifiedTouchbackMasterTest COMMAND UnifiedControlHostIntegrationTest --touchback-master-only)
            add_test(NAME UnifiedTouchbackMasterPeerTest COMMAND UnifiedControlHostIntegrationTest --touchback-master-peer-only)
            add_test(NAME UnifiedTouchbackPresentationTest COMMAND UnifiedControlHostIntegrationTest --touchback-presentation-only)
            add_test(NAME UnifiedAutoTouchbackTest COMMAND UnifiedControlHostIntegrationTest --auto-touchback-only)
            add_test(NAME UnifiedTouchbackFrameRateTest COMMAND UnifiedControlHostIntegrationTest --touchback-frame-rate-only)
            add_test(NAME ReceiverSettingsWsTest COMMAND UnifiedControlHostIntegrationTest --receiver-settings-ws-only)
            set_tests_properties(ReceiverSettingsWsTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
                ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
            set_tests_properties(UnifiedTouchbackMasterTest UnifiedTouchbackMasterPeerTest UnifiedTouchbackPresentationTest UnifiedAutoTouchbackTest UnifiedTouchbackFrameRateTest PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
            set_tests_properties(UnifiedTouchbackMasterTest UnifiedTouchbackMasterPeerTest UnifiedTouchbackPresentationTest UnifiedAutoTouchbackTest UnifiedTouchbackFrameRateTest PROPERTIES
                ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
            file(READ "${CMAKE_CURRENT_SOURCE_DIR}/resources/dependencies/windows-unified.lock.json" _nearcast_dependency_lock)
            string(JSON _nearcast_audio_test_sha GET "${_nearcast_dependency_lock}" patchedAudioSha256)
            string(LENGTH "${_nearcast_audio_test_sha}" _nearcast_audio_sha_length)
            if(NOT _nearcast_audio_sha_length EQUAL 64 OR NOT _nearcast_audio_test_sha MATCHES "^[a-f0-9]+$")
                message(FATAL_ERROR "Invalid verified audio dependency fingerprint")
            endif()
            string(TOUPPER "${_nearcast_audio_test_sha}" _nearcast_audio_test_sha)
            set_tests_properties(UnifiedControlHostIntegrationTest PROPERTIES
                ENVIRONMENT "NEARCAST_TEST_PATCHED_AUDIO_SHA256=${_nearcast_audio_test_sha}")
            add_test(NAME UnifiedAirPlayPasswordPromptTest COMMAND UnifiedControlHostIntegrationTest --password-prompt-only)
            add_test(NAME UnifiedAirPlayPairingPinPromptTest COMMAND UnifiedControlHostIntegrationTest --pairing-pin-only)
            add_test(NAME UnifiedAirPlayHttpPairingPromptTest COMMAND UnifiedControlHostIntegrationTest --pairing-http-only)
            add_test(NAME UnifiedHiddenAppStartupTest COMMAND UnifiedControlHostIntegrationTest --hidden-app-startup)
            add_test(NAME UnifiedWebCastCodeDisplayTest COMMAND UnifiedControlHostIntegrationTest --webcast-code-display-only)
            add_test(NAME UnifiedTouchbackWindowPauseTest COMMAND UnifiedControlHostIntegrationTest --touchback-window-pause-only)
            add_test(NAME UnifiedTouchbackMonitorSwitchTest COMMAND UnifiedControlHostIntegrationTest --touchback-monitor-switch-only)
            add_test(NAME UnifiedTouchbackInputModeTest COMMAND UnifiedControlHostIntegrationTest --touchback-input-mode-only)
            set_tests_properties(UnifiedTouchbackInputModeTest UnifiedTouchbackWindowPauseTest UnifiedTouchbackMonitorSwitchTest PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
                ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
            set_tests_properties(UnifiedControlHostIntegrationTest UnifiedAirPlayPasswordPromptTest UnifiedAirPlayPairingPinPromptTest UnifiedAirPlayHttpPairingPromptTest UnifiedHiddenAppStartupTest PROPERTIES TIMEOUT 90
                ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
            set_tests_properties(UnifiedWebCastCodeDisplayTest PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
                ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
        endif()
        add_executable(MixedUnifiedReceiverIntegrationTest tests/mixed_unified_receiver_integration_test.cpp src/media/gstreamer/GStreamerRuntime.cpp)
        target_link_libraries(MixedUnifiedReceiverIntegrationTest PRIVATE nearcast_mixed_unified)
        if(NEARCAST_HID_GSTREAMER_ENABLED)
            target_link_libraries(MixedUnifiedReceiverIntegrationTest PRIVATE PkgConfig::GSTREAMER_HID)
        else()
            target_link_libraries(MixedUnifiedReceiverIntegrationTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
        endif()
        if(TARGET OpenSSL::applink)
            target_link_libraries(MixedUnifiedReceiverIntegrationTest PRIVATE OpenSSL::applink)
        endif()
        target_compile_definitions(MixedUnifiedReceiverIntegrationTest PRIVATE NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
        add_test(NAME MixedUnifiedReceiverIntegrationTest COMMAND MixedUnifiedReceiverIntegrationTest)
        set_tests_properties(MixedUnifiedReceiverIntegrationTest PROPERTIES TIMEOUT 45
            ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    endif()
    add_executable(AirPlayUnifiedReceiverTest tests/airplay_unified_receiver_test.cpp src/media/gstreamer/GStreamerRuntime.cpp)
    target_link_libraries(AirPlayUnifiedReceiverTest PRIVATE nearcast_airplay_unified)
    if(NEARCAST_HID_GSTREAMER_ENABLED)
        target_link_libraries(AirPlayUnifiedReceiver PRIVATE PkgConfig::GSTREAMER_HID)
        target_link_libraries(AirPlayUnifiedReceiverTest PRIVATE PkgConfig::GSTREAMER_HID)
    else()
        target_link_libraries(AirPlayUnifiedReceiver PRIVATE PkgConfig::GSTREAMER_RENDERER)
        target_link_libraries(AirPlayUnifiedReceiverTest PRIVATE PkgConfig::GSTREAMER_RENDERER)
    endif()
    target_compile_definitions(AirPlayUnifiedReceiverTest PRIVATE
        NEARCAST_UNIFIED_GST_ROOT="${_nearcast_presentation_foundation_runtime_root}")
    add_test(NAME AirPlayUnifiedReceiverTest COMMAND AirPlayUnifiedReceiverTest)
    set_tests_properties(AirPlayUnifiedReceiverTest PROPERTIES
        TIMEOUT 45 ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    # Intercept only external publication; real Bonjour encodes the TXT bytes.
    add_library(AirPlayDiscoveryTestDnsSd SHARED
        tests/airplay_discovery_test_dnssd.cpp tests/airplay_discovery_test_dnssd.def)
    target_compile_features(AirPlayDiscoveryTestDnsSd PRIVATE cxx_std_17)
    target_include_directories(AirPlayDiscoveryTestDnsSd PRIVATE ${NEARCAST_DNSSD_INCLUDE_DIR})
    target_link_libraries(AirPlayDiscoveryTestDnsSd PRIVATE ws2_32)
    add_executable(AirPlayProtocolProbeFlowTest tests/airplay_protocol_probe_flow_test.cpp)
    target_compile_features(AirPlayProtocolProbeFlowTest PRIVATE cxx_std_17)
    target_link_libraries(AirPlayProtocolProbeFlowTest PRIVATE nearcast_uxplay_airplay advapi32)
    add_dependencies(AirPlayProtocolProbeFlowTest AirPlayProtocolProbe AirPlayUnifiedReceiver AirPlayDiscoveryTestDnsSd)
    add_test(NAME AirPlayProtocolProbeFlowTest COMMAND AirPlayProtocolProbeFlowTest
        $<TARGET_FILE:AirPlayProtocolProbe> $<TARGET_FILE:AirPlayDiscoveryTestDnsSd>)
    set_tests_properties(AirPlayProtocolProbeFlowTest PROPERTIES TIMEOUT 45
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    add_test(NAME AirPlayUnifiedReceiverFlowTest COMMAND AirPlayProtocolProbeFlowTest
        $<TARGET_FILE:AirPlayUnifiedReceiver> $<TARGET_FILE:AirPlayDiscoveryTestDnsSd> --unified)
    set_tests_properties(AirPlayUnifiedReceiverFlowTest PROPERTIES TIMEOUT 45
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    add_test(NAME UnifiedReceiverUntilClosedFlowTest COMMAND AirPlayProtocolProbeFlowTest
        $<TARGET_FILE:AirPlayUnifiedReceiver> $<TARGET_FILE:AirPlayDiscoveryTestDnsSd> --until-closed)
    set_tests_properties(UnifiedReceiverUntilClosedFlowTest PROPERTIES TIMEOUT 45
        ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    if(NEARCAST_ENABLE_AXENT_EMBEDDED)
        add_test(NAME MixedUnifiedReceiverFlowTest COMMAND AirPlayProtocolProbeFlowTest
            $<TARGET_FILE:AirPlayUnifiedReceiver> $<TARGET_FILE:AirPlayDiscoveryTestDnsSd> --mixed)
        set_tests_properties(MixedUnifiedReceiverFlowTest PROPERTIES TIMEOUT 45
            ENVIRONMENT_MODIFICATION "${_nearcast_cli_runtime_path_modifications};PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    endif()
    add_test(NAME AirPlayProtocolProbeHelp COMMAND AirPlayProtocolProbe --help)
    add_test(NAME AirPlayProtocolProbeRejectImplicitLaunch COMMAND AirPlayProtocolProbe)
    add_test(NAME AirPlayProtocolProbeRejectBadCapacity COMMAND AirPlayProtocolProbe --run --name probe --key-file unused --capacity 17)
    add_test(NAME AirPlayProtocolProbeRejectUnboundedDuration COMMAND AirPlayProtocolProbe --run --name probe --key-file unused --seconds 601)
    add_test(NAME AirPlayProtocolProbeRejectUntilClosed COMMAND AirPlayProtocolProbe --run --name probe --key-file unused --until-closed)
    add_test(NAME AirPlayProtocolProbeRejectPasswordWithoutDisplay COMMAND AirPlayProtocolProbe --run --name probe --key-file unused --airplay-password)
    add_test(NAME AirPlayProtocolProbeRejectDisplayWithoutPassword COMMAND AirPlayProtocolProbe --run --name probe --key-file unused --password-file unused)
    add_test(NAME AirPlayProtocolProbeRejectPasswordKeyCollision COMMAND AirPlayProtocolProbe --run --name probe --key-file unused --airplay-password --password-file unused)
    set_tests_properties(AirPlayProtocolProbeRejectImplicitLaunch AirPlayProtocolProbeRejectBadCapacity
        AirPlayProtocolProbeRejectUnboundedDuration AirPlayProtocolProbeRejectUntilClosed AirPlayProtocolProbeRejectPasswordWithoutDisplay
        AirPlayProtocolProbeRejectDisplayWithoutPassword AirPlayProtocolProbeRejectPasswordKeyCollision PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(AirPlayProtocolProbeHelp AirPlayProtocolProbeRejectImplicitLaunch
        AirPlayProtocolProbeRejectBadCapacity AirPlayProtocolProbeRejectUnboundedDuration AirPlayProtocolProbeRejectUntilClosed
        AirPlayProtocolProbeRejectPasswordWithoutDisplay AirPlayProtocolProbeRejectDisplayWithoutPassword
        AirPlayProtocolProbeRejectPasswordKeyCollision PROPERTIES TIMEOUT 10
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")

    add_executable(AirPlayProtocolServiceTest tests/airplay_protocol_service_test.cpp)
    target_compile_features(AirPlayProtocolServiceTest PRIVATE cxx_std_17)
    target_link_libraries(AirPlayProtocolServiceTest PRIVATE nearcast_airplay_protocol_service)
    if(MSVC AND TARGET OpenSSL::applink)
        # OpenSSL's DLL accesses UxPlay FILE* for persisted PEM identities.
        # Applink belongs once in each executable, never transitively in the service library.
        target_link_libraries(AirPlayProtocolProbe PRIVATE OpenSSL::applink)
        target_link_libraries(AirPlayUnifiedReceiver PRIVATE OpenSSL::applink)
        target_link_libraries(AirPlayProtocolServiceTest PRIVATE OpenSSL::applink)
    endif()
    add_test(NAME AirPlayProtocolServiceTest COMMAND AirPlayProtocolServiceTest)
    set_tests_properties(AirPlayProtocolServiceTest PROPERTIES TIMEOUT 60
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")

    add_executable(UxPlayHttpdTeardownTest tests/uxplay_httpd_teardown_test.cpp)
    target_compile_features(UxPlayHttpdTeardownTest PRIVATE cxx_std_17)
    target_link_libraries(UxPlayHttpdTeardownTest PRIVATE nearcast_uxplay_airplay)
    add_executable(UxPlayHttpdStartFailureTest tests/uxplay_httpd_start_failure_test.c)
    target_link_libraries(UxPlayHttpdStartFailureTest PRIVATE nearcast_uxplay_airplay)
    foreach(_httpd_test IN ITEMS UxPlayHttpdTeardownTest UxPlayHttpdStartFailureTest)
        add_test(NAME ${_httpd_test} COMMAND ${_httpd_test})
        set_tests_properties(${_httpd_test} PROPERTIES TIMEOUT 30
            ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    endforeach()

    add_executable(UxPlayWorkerTeardownTest tests/uxplay_worker_teardown_test.cpp)
    target_compile_features(UxPlayWorkerTeardownTest PRIVATE cxx_std_17)
    target_link_libraries(UxPlayWorkerTeardownTest PRIVATE nearcast_uxplay_airplay)
    add_executable(UxPlayNtpStopTest tests/uxplay_ntp_stop_test.c)
    target_link_libraries(UxPlayNtpStopTest PRIVATE nearcast_uxplay_airplay)
    add_test(NAME UxPlayNtpStopTest COMMAND UxPlayNtpStopTest)
    set_tests_properties(UxPlayNtpStopTest PROPERTIES TIMEOUT 30
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")
    add_test(NAME UxPlayWorkerTeardownTest COMMAND UxPlayWorkerTeardownTest)
    set_tests_properties(UxPlayWorkerTeardownTest PROPERTIES TIMEOUT 30
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")

    add_executable(UxPlayCallbackScopeTest tests/uxplay_callback_scope_test.cpp)
    target_compile_features(UxPlayCallbackScopeTest PRIVATE cxx_std_17)
    target_link_libraries(UxPlayCallbackScopeTest PRIVATE nearcast_uxplay_airplay)
    add_test(NAME UxPlayCallbackScopeTest COMMAND UxPlayCallbackScopeTest)
    set_tests_properties(UxPlayCallbackScopeTest PROPERTIES TIMEOUT 30
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${NEARCAST_AIRPLAY_VCPKG_BIN_DIR};PATH=path_list_prepend:${NEARCAST_AIRPLAY_DNSSD_BIN_DIR}")

    add_executable(UxPlayControlSessionStateTest
        tests/uxplay_control_session_state_test.cpp
    )
    target_compile_features(UxPlayControlSessionStateTest PRIVATE cxx_std_17)
    target_include_directories(UxPlayControlSessionStateTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/uxplay
    )
    add_test(NAME UxPlayControlSessionStateTest COMMAND UxPlayControlSessionStateTest)

    add_executable(UxPlayAudioRecoveryPolicyTest
        tests/uxplay_audio_recovery_policy_test.cpp
    )
    target_compile_features(UxPlayAudioRecoveryPolicyTest PRIVATE cxx_std_17)
    target_include_directories(UxPlayAudioRecoveryPolicyTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/uxplay
    )
    add_test(NAME UxPlayAudioRecoveryPolicyTest COMMAND UxPlayAudioRecoveryPolicyTest)

    add_executable(UxPlayAvSyncDiagnosticsTest
        tests/uxplay_av_sync_diagnostics_test.cpp
    )
    target_compile_features(UxPlayAvSyncDiagnosticsTest PRIVATE cxx_std_17)
    target_include_directories(UxPlayAvSyncDiagnosticsTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/uxplay
    )
    add_test(NAME UxPlayAvSyncDiagnosticsTest COMMAND UxPlayAvSyncDiagnosticsTest)
endif()

add_executable(LogTest
    tests/log_test.cpp
    src/Log.cpp
)

target_compile_features(LogTest PRIVATE cxx_std_17)
target_include_directories(LogTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(LogTest PRIVATE
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    NEARCAST_LOG_TESTING=1
)
target_link_libraries(LogTest PRIVATE
    shell32
)

add_test(NAME LogTest COMMAND LogTest)

add_executable(SourceContractCompileTest
    tests/source_contract_compile_test.cpp
)

target_compile_features(SourceContractCompileTest PRIVATE cxx_std_17)
target_include_directories(SourceContractCompileTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(SourceContractCompileTest PRIVATE
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_link_libraries(SourceContractCompileTest PRIVATE axent::control_contract)
if(NEARCAST_ENABLE_AXENT_EMBEDDED)
    target_compile_definitions(SourceContractCompileTest PRIVATE NEARCAST_ENABLE_AXENT_EMBEDDED=1)
    target_link_libraries(SourceContractCompileTest PRIVATE axent::libaxent)
endif()

add_test(NAME SourceContractCompileTest COMMAND SourceContractCompileTest)

add_executable(InstallationIdentityTest
    tests/installation_identity_test.cpp
    src/identity/InstallationIdentity.cpp
)
target_compile_features(InstallationIdentityTest PRIVATE cxx_std_17)
target_include_directories(InstallationIdentityTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(InstallationIdentityTest PRIVATE
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_link_libraries(InstallationIdentityTest PRIVATE
    axent::libaxent
    rpcrt4
    shell32
    ole32
    advapi32
)
add_test(NAME InstallationIdentityTest COMMAND InstallationIdentityTest)

add_executable(ControlPlaneBrokerTest
    tests/control_plane_broker_test.cpp
    src/control/ControlPlane.cpp
    src/Log.cpp
)

target_compile_features(ControlPlaneBrokerTest PRIVATE cxx_std_17)
target_include_directories(ControlPlaneBrokerTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    # ControlOperationSource is an intentionally private Axent producer
    # seam used only by this characterization target. Keep the seam scoped to
    # tests; production NearCast targets must use Axent public contracts only.
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/axent/src
)
target_compile_definitions(ControlPlaneBrokerTest PRIVATE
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
target_link_libraries(ControlPlaneBrokerTest PRIVATE
    axent::axtp_control_endpoint
    user32
    iphlpapi
)

add_test(NAME ControlPlaneBrokerTest COMMAND ControlPlaneBrokerTest)

add_executable(ControlPlaneWebSocketCharacterizationTest
    tests/control_plane_websocket_characterization_test.cpp
    src/control/ControlPlane.cpp
    src/Log.cpp
)

target_compile_features(ControlPlaneWebSocketCharacterizationTest PRIVATE cxx_std_17)
target_include_directories(ControlPlaneWebSocketCharacterizationTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    # ControlOperationSource is an intentionally private Axent producer
    # seam used only by this characterization target. Keep the seam scoped to
    # tests; production NearCast targets must use Axent public contracts only.
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/axent/src
)
target_compile_definitions(ControlPlaneWebSocketCharacterizationTest PRIVATE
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
target_link_libraries(ControlPlaneWebSocketCharacterizationTest PRIVATE
    axent::axtp_control_endpoint
    ixwebsocket::ixwebsocket
    user32
    iphlpapi
)

add_test(
    NAME ControlPlaneWebSocketCharacterizationTest
    COMMAND ControlPlaneWebSocketCharacterizationTest
)
