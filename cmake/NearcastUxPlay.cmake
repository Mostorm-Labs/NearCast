set(NEARCAST_UXPLAY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../third_party/uxplay")
set(NEARCAST_UXPLAY_MSVC_COMPAT_DIR "${CMAKE_CURRENT_LIST_DIR}/uxplay/msvc")

set(NEARCAST_UXPLAY_AV_SYNC_STRATEGY "SESSION_ANCHOR" CACHE STRING
    "UxPlay mirror A/V timestamp strategy: LEGACY_REBASE, ABSOLUTE_NTP, or SESSION_ANCHOR.")
set_property(CACHE NEARCAST_UXPLAY_AV_SYNC_STRATEGY PROPERTY STRINGS
    LEGACY_REBASE ABSOLUTE_NTP SESSION_ANCHOR)
string(TOUPPER "${NEARCAST_UXPLAY_AV_SYNC_STRATEGY}" _nearcast_uxplay_av_sync_strategy)
if(_nearcast_uxplay_av_sync_strategy STREQUAL "LEGACY_REBASE")
    set(_nearcast_uxplay_av_sync_strategy_value 0)
elseif(_nearcast_uxplay_av_sync_strategy STREQUAL "ABSOLUTE_NTP")
    set(_nearcast_uxplay_av_sync_strategy_value 1)
elseif(_nearcast_uxplay_av_sync_strategy STREQUAL "SESSION_ANCHOR")
    set(_nearcast_uxplay_av_sync_strategy_value 2)
else()
    message(FATAL_ERROR
        "NEARCAST_UXPLAY_AV_SYNC_STRATEGY must be LEGACY_REBASE, ABSOLUTE_NTP, or SESSION_ANCHOR; got '${NEARCAST_UXPLAY_AV_SYNC_STRATEGY}'.")
endif()

add_library(nearcast_uxplay_config INTERFACE)
target_compile_definitions(nearcast_uxplay_config INTERFACE
    STANDALONE
    __STDC_CONSTANT_MACROS
    __STDC_LIMIT_MACROS
    TARGET_POSIX
    WIN32
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UXPLAY_AV_SYNC_STRATEGY=${_nearcast_uxplay_av_sync_strategy_value}
)
target_include_directories(nearcast_uxplay_config INTERFACE
    ${NEARCAST_UXPLAY_MSVC_COMPAT_DIR}
    ${NEARCAST_UXPLAY_ROOT}
    ${NEARCAST_UXPLAY_ROOT}/lib
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair
    ${NEARCAST_UXPLAY_ROOT}/renderers
    ${NEARCAST_UXPLAY_ROOT}/third_party/mongoose
)

add_library(nearcast_uxplay_llhttp STATIC
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp/api.c
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp/http.c
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp/llhttp.c
)
target_link_libraries(nearcast_uxplay_llhttp PUBLIC nearcast_uxplay_config)

add_library(nearcast_uxplay_playfair STATIC
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/hand_garble.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/modified_md5.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/omg_hax.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/playfair.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/sap_hash.c
)
target_link_libraries(nearcast_uxplay_playfair PUBLIC nearcast_uxplay_config)

add_library(nearcast_uxplay_mongoose STATIC
    ${NEARCAST_UXPLAY_ROOT}/third_party/mongoose/mongoose.c
)
target_link_libraries(nearcast_uxplay_mongoose PUBLIC nearcast_uxplay_config ws2_32)
target_compile_definitions(nearcast_uxplay_mongoose PRIVATE
    MG_ENABLE_DIRLIST=0
    MG_ENABLE_LOG=0
)

add_library(nearcast_uxplay_airplay STATIC
    ${NEARCAST_UXPLAY_ROOT}/lib/airplay_video.c
    ${NEARCAST_UXPLAY_ROOT}/lib/byteutils.c
    ${NEARCAST_UXPLAY_ROOT}/lib/compat.c
    ${NEARCAST_UXPLAY_ROOT}/lib/crypto.c
    ${NEARCAST_UXPLAY_ROOT}/lib/dnssd.c
    ${NEARCAST_UXPLAY_ROOT}/lib/fairplay_playfair.c
    ${NEARCAST_UXPLAY_ROOT}/lib/http_request.c
    ${NEARCAST_UXPLAY_ROOT}/lib/http_response.c
    ${NEARCAST_UXPLAY_ROOT}/lib/httpd.c
    ${NEARCAST_UXPLAY_ROOT}/lib/logger.c
    ${NEARCAST_UXPLAY_ROOT}/lib/mirror_buffer.c
    ${NEARCAST_UXPLAY_ROOT}/lib/netutils.c
    ${NEARCAST_UXPLAY_ROOT}/lib/pairing.c
    ${NEARCAST_UXPLAY_ROOT}/lib/raop.c
    ${NEARCAST_UXPLAY_ROOT}/lib/raop_buffer.c
    ${NEARCAST_UXPLAY_ROOT}/lib/raop_ntp.c
    ${NEARCAST_UXPLAY_ROOT}/lib/raop_rtp.c
    ${NEARCAST_UXPLAY_ROOT}/lib/raop_rtp_mirror.c
    ${NEARCAST_UXPLAY_ROOT}/lib/srp.c
    ${NEARCAST_UXPLAY_ROOT}/lib/utils.c
)
target_link_libraries(nearcast_uxplay_airplay PUBLIC
    nearcast_uxplay_config
    nearcast_uxplay_llhttp
    nearcast_uxplay_playfair
    OpenSSL::Crypto
    wsock32
    iphlpapi
    ws2_32
)
target_compile_definitions(nearcast_uxplay_airplay PUBLIC
    OPENSSL_API_COMPAT=0x10101000L
    plist_to_xml_free=plist_mem_free
)
target_include_directories(nearcast_uxplay_airplay PRIVATE
    ${NEARCAST_DNSSD_INCLUDE_DIR}
)
target_link_libraries(nearcast_uxplay_airplay PUBLIC
    ${NEARCAST_DNSSD_LIBRARY}
)

if(TARGET PkgConfig::LIBPLIST)
    target_link_libraries(nearcast_uxplay_airplay PUBLIC PkgConfig::LIBPLIST)
elseif(TARGET libplist::libplist)
    target_link_libraries(nearcast_uxplay_airplay PUBLIC libplist::libplist)
elseif(TARGET libplist::plist)
    target_link_libraries(nearcast_uxplay_airplay PUBLIC libplist::plist)
elseif(TARGET unofficial::libplist::libplist)
    target_link_libraries(nearcast_uxplay_airplay PUBLIC unofficial::libplist::libplist)
else()
    message(FATAL_ERROR "AirPlay/UxPlay libplist was found during dependency checks but no usable CMake/pkg-config target is available.")
endif()
if(DEFINED LIBPLIST_VERSION AND LIBPLIST_VERSION VERSION_GREATER_EQUAL "2.3.0")
    target_compile_definitions(nearcast_uxplay_airplay PUBLIC PLIST_230)
endif()

add_library(nearcast_uxplay_renderers STATIC
    ${NEARCAST_UXPLAY_ROOT}/renderers/audio_renderer.c
    ${NEARCAST_UXPLAY_ROOT}/renderers/video_renderer.c
    ${NEARCAST_UXPLAY_ROOT}/renderers/native_window.cpp
    ${NEARCAST_UXPLAY_ROOT}/renderers/shared_texture_bridge.cpp
)

# Explicit protocol service used by the isolated verifier. Product Host/runtime
# still select the legacy integration until the Unified adapter slice lands.
add_library(nearcast_airplay_protocol_service STATIC
    ${CMAKE_CURRENT_LIST_DIR}/../src/airplay/AirPlayProtocolService.cpp)
target_compile_features(nearcast_airplay_protocol_service PUBLIC cxx_std_17)
target_include_directories(nearcast_airplay_protocol_service PUBLIC ${CMAKE_CURRENT_LIST_DIR}/../src)
target_link_libraries(nearcast_airplay_protocol_service PUBLIC nearcast_uxplay_airplay)
target_link_libraries(nearcast_uxplay_renderers PUBLIC
    nearcast_uxplay_config
    nearcast_uxplay_airplay
    PkgConfig::GSTREAMER_RENDERER
    user32
    gdi32
    ole32
)
target_include_directories(nearcast_uxplay_renderers PRIVATE
    ${NEARCAST_WEBVIEW2_INCLUDE_DIR}
)
if(MSVC)
    target_compile_definitions(nearcast_uxplay_renderers PRIVATE
        UNICODE
        _UNICODE
        strtok_r=strtok_s
    )
endif()

add_library(nearcast_uxplay_runtime STATIC
    ${CMAKE_CURRENT_LIST_DIR}/../src/airplay/uxplay_runtime.cpp
    ${NEARCAST_UXPLAY_ROOT}/uxplay.cpp
)
set_source_files_properties(${NEARCAST_UXPLAY_ROOT}/uxplay.cpp PROPERTIES
    COMPILE_DEFINITIONS "UXPLAY_EMBEDDED_RUNTIME"
)
target_link_libraries(nearcast_uxplay_runtime PUBLIC
    nearcast_uxplay_config
    nearcast_uxplay_airplay
    nearcast_uxplay_renderers
    nearcast_uxplay_mongoose
)
target_include_directories(nearcast_uxplay_runtime PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/../src
    ${NEARCAST_UXPLAY_ROOT}
)

if(MSVC)
    foreach(_uxplay_target IN ITEMS
        nearcast_uxplay_llhttp
        nearcast_uxplay_playfair
        nearcast_uxplay_mongoose
        nearcast_uxplay_airplay
        nearcast_uxplay_renderers
        nearcast_uxplay_runtime
    )
        target_compile_options(${_uxplay_target} PRIVATE
            /wd4244
            /wd4267
            /wd4996
        )
    endforeach()
endif()

message(STATUS "nearcast AirPlay/UxPlay runtime enabled: airplay, renderers, mongoose, and embedded runtime targets were added.")
message(STATUS "nearcast UxPlay A/V sync strategy: ${_nearcast_uxplay_av_sync_strategy}")
