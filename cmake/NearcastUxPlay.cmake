set(NEARCAST_UXPLAY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../third_party/uxplay")
set(NEARCAST_UXPLAY_MSVC_COMPAT_DIR "${NEARCAST_UXPLAY_ROOT}/nearcast/msvc")

add_library(nearcast_uxplay_config INTERFACE)
target_compile_definitions(nearcast_uxplay_config INTERFACE
    STANDALONE
    __STDC_CONSTANT_MACROS
    __STDC_LIMIT_MACROS
    TARGET_POSIX
    WIN32
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)
target_include_directories(nearcast_uxplay_config INTERFACE
    ${NEARCAST_UXPLAY_MSVC_COMPAT_DIR}
    ${NEARCAST_UXPLAY_ROOT}/lib
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp
)

add_library(nearcast_uxplay_llhttp STATIC
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp/api.c
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp/http.c
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp/llhttp.c
)
target_link_libraries(nearcast_uxplay_llhttp PUBLIC nearcast_uxplay_config)
target_include_directories(nearcast_uxplay_llhttp PUBLIC
    ${NEARCAST_UXPLAY_ROOT}/lib/llhttp
)

add_library(nearcast_uxplay_playfair STATIC
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/hand_garble.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/modified_md5.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/omg_hax.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/playfair.c
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair/sap_hash.c
)
target_link_libraries(nearcast_uxplay_playfair PUBLIC nearcast_uxplay_config)
target_include_directories(nearcast_uxplay_playfair PUBLIC
    ${NEARCAST_UXPLAY_ROOT}/lib/playfair
)

add_library(nearcast_uxplay_mongoose STATIC
    ${NEARCAST_UXPLAY_ROOT}/third_party/mongoose/mongoose.c
)
target_link_libraries(nearcast_uxplay_mongoose PUBLIC nearcast_uxplay_config ws2_32)
target_include_directories(nearcast_uxplay_mongoose PUBLIC
    ${NEARCAST_UXPLAY_ROOT}/third_party/mongoose
)
target_compile_definitions(nearcast_uxplay_mongoose PRIVATE
    MG_ENABLE_DIRLIST=0
    MG_ENABLE_LOG=0
)

add_library(nearcast_uxplay_core_probe STATIC
    ${NEARCAST_UXPLAY_ROOT}/lib/byteutils.c
    ${NEARCAST_UXPLAY_ROOT}/lib/compat.c
    ${NEARCAST_UXPLAY_ROOT}/lib/http_request.c
    ${NEARCAST_UXPLAY_ROOT}/lib/http_response.c
    ${NEARCAST_UXPLAY_ROOT}/lib/logger.c
    ${NEARCAST_UXPLAY_ROOT}/lib/utils.c
)
target_link_libraries(nearcast_uxplay_core_probe PUBLIC
    nearcast_uxplay_config
    nearcast_uxplay_llhttp
    ws2_32
)
target_include_directories(nearcast_uxplay_core_probe PUBLIC
    ${NEARCAST_UXPLAY_ROOT}/lib
)

if(MSVC)
    foreach(_uxplay_target IN ITEMS
        nearcast_uxplay_llhttp
        nearcast_uxplay_playfair
        nearcast_uxplay_mongoose
        nearcast_uxplay_core_probe
    )
        target_compile_options(${_uxplay_target} PRIVATE
            /wd4244
            /wd4267
            /wd4996
        )
    endforeach()
endif()

message(STATUS "nearcast AirPlay/UxPlay build skeleton enabled: llhttp, playfair, mongoose, and core compile probe targets were added.")
