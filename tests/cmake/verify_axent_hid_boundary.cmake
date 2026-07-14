cmake_minimum_required(VERSION 3.21)

if(NOT DEFINED NEARCAST_REPO_ROOT OR NEARCAST_REPO_ROOT STREQUAL "")
    message(FATAL_ERROR "Set NEARCAST_REPO_ROOT to the NearCast repository root.")
endif()

set(_cmake_lists "${NEARCAST_REPO_ROOT}/CMakeLists.txt")
if(NOT EXISTS "${_cmake_lists}")
    message(FATAL_ERROR "CMakeLists.txt was not found under NEARCAST_REPO_ROOT='${NEARCAST_REPO_ROOT}'.")
endif()

function(_strip_cmake_comments INPUT OUTPUT_VAR)
    set(_text "${INPUT}")
    while(_text MATCHES "#\\[(=*)\\[")
        set(_equals "${CMAKE_MATCH_1}")
        string(LENGTH "${_equals}" _equals_length)
        string(FIND "${_text}" "#[${_equals}[" _comment_start)
        string(FIND "${_text}" "]${_equals}]" _comment_end)
        if(_comment_start LESS 0 OR _comment_end LESS _comment_start)
            break()
        endif()
        math(EXPR _comment_end_after "${_comment_end} + ${_equals_length} + 2")
        string(SUBSTRING "${_text}" 0 "${_comment_start}" _before_comment)
        string(SUBSTRING "${_text}" "${_comment_end_after}" -1 _after_comment)
        set(_text "${_before_comment}${_after_comment}")
    endwhile()
    string(REGEX REPLACE "#[^\n\r]*" "" _text "${_text}")
    set("${OUTPUT_VAR}" "${_text}" PARENT_SCOPE)
endfunction()

function(_strip_cpp_comments INPUT OUTPUT_VAR)
    set(_text "${INPUT}")
    while(_text MATCHES "/\\*")
        string(FIND "${_text}" "/*" _comment_start)
        string(FIND "${_text}" "*/" _comment_end)
        if(_comment_start LESS 0 OR _comment_end LESS _comment_start)
            break()
        endif()
        math(EXPR _comment_end_after "${_comment_end} + 2")
        string(SUBSTRING "${_text}" 0 "${_comment_start}" _before_comment)
        string(SUBSTRING "${_text}" "${_comment_end_after}" -1 _after_comment)
        set(_text "${_before_comment}${_after_comment}")
    endwhile()
    string(REGEX REPLACE "//[^\n\r]*" "" _text "${_text}")
    set("${OUTPUT_VAR}" "${_text}" PARENT_SCOPE)
endfunction()

file(READ "${_cmake_lists}" _cmake_text)
_strip_cmake_comments("${_cmake_text}" _cmake_without_comments)
# Keep this gate intentionally literal: production nearcast target mutations must
# stay visible in the root CMake file instead of hiding behind variable-expanded
# target names or source lists.
string(REGEX MATCHALL "(add_executable|target_sources|target_link_libraries)[ \t\r\n]*\\([ \t\r\n]*nearcast([ \t\r\n]|\\))[^)]*\\)" _nearcast_commands "${_cmake_without_comments}")

set(_violations "")
set(_found_nearcast_executable FALSE)
set(_found_nearcast_link_block FALSE)
set(_found_nearcast_control_contract FALSE)
foreach(_nearcast_command IN LISTS _nearcast_commands)
    if(_nearcast_command MATCHES "^add_executable")
        set(_found_nearcast_executable TRUE)
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_./-])src/hid/HidAxtpRuntimeHost\\.cpp([^A-Za-z0-9_./-]|$)")
            list(APPEND _violations "production nearcast target must not compile src/hid/HidAxtpRuntimeHost.cpp")
        endif()
    elseif(_nearcast_command MATCHES "^target_sources")
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_./-])src/hid/HidAxtpRuntimeHost\\.cpp([^A-Za-z0-9_./-]|$)")
            list(APPEND _violations "production nearcast target must not compile src/hid/HidAxtpRuntimeHost.cpp")
        endif()
    elseif(_nearcast_command MATCHES "^target_link_libraries")
        set(_found_nearcast_link_block TRUE)
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_:])axent::control_contract([^A-Za-z0-9_:]|$)")
            set(_found_nearcast_control_contract TRUE)
        endif()
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_:])axtp_[A-Za-z0-9_]+([^A-Za-z0-9_]|$)" OR
                _nearcast_command MATCHES "(^|[^A-Za-z0-9_:])axtp::[A-Za-z0-9_]+([^A-Za-z0-9_]|$)")
            list(APPEND _violations "production nearcast target must not link cpp-runtime targets directly")
        endif()
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_:])axtp_media_profile([^A-Za-z0-9_:]|$)" OR
                _nearcast_command MATCHES "(^|[^A-Za-z0-9_:])axtp::media_profile([^A-Za-z0-9_:]|$)")
            list(APPEND _violations "production nearcast target must not link the cpp-runtime media profile")
        endif()
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_:])axtp_stream([^A-Za-z0-9_:]|$)" OR
                _nearcast_command MATCHES "(^|[^A-Za-z0-9_:])axtp::stream([^A-Za-z0-9_:]|$)")
            list(APPEND _violations "production nearcast target must not link the cpp-runtime Host stream target")
        endif()
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_:-])axtp_transport_hidapi([^A-Za-z0-9_:-]|$)")
            list(APPEND _violations "production nearcast target must not link axtp_transport_hidapi")
        endif()
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_:-])axtp_transport_websocket_ix([^A-Za-z0-9_:-]|$)")
            list(APPEND _violations "production nearcast target must not link axtp_transport_websocket_ix")
        endif()
        if(_nearcast_command MATCHES "(^|[^A-Za-z0-9_:-])axtp_transport_[A-Za-z0-9_]+([^A-Za-z0-9_:-]|$)" OR
                _nearcast_command MATCHES "(^|[^A-Za-z0-9_:-])axtp::transport_[A-Za-z0-9_]+([^A-Za-z0-9_:-]|$)")
            list(APPEND _violations "production nearcast target must not link concrete cpp-runtime transports")
        endif()
    endif()
endforeach()

if(NOT _found_nearcast_executable)
    list(APPEND _violations "production nearcast executable source block was not found")
endif()
if(NOT _found_nearcast_link_block)
    list(APPEND _violations "production nearcast link block was not found")
endif()
if(NOT _found_nearcast_control_contract)
    list(APPEND _violations "production nearcast target must link axent::control_contract explicitly")
endif()

if(NOT _cmake_without_comments MATCHES "option[ \t\r\n]*\\([ \t\r\n]*NEARCAST_BUILD_LEGACY_7010[^)]*[ \t\r\n]OFF[ \t\r\n]*\\)")
    list(APPEND _violations "NEARCAST_BUILD_LEGACY_7010 must be an explicit default-OFF option")
endif()
if(NOT _cmake_without_comments MATCHES "add_library[ \t\r\n]*\\([ \t\r\n]*nearcast_legacy_7010[ \t\r\n]+STATIC")
    list(APPEND _violations "nearcast_legacy_7010 static target is missing")
endif()

# Runtime media targets remain temporarily available only to the exact
# deprecated 7010 target and its two characterization tests. Every production
# and non-legacy test target is forbidden from regaining those dependencies.
set(_legacy_7010_link_targets
    nearcast_legacy_7010
    HidAxtpProtocolTest
    HidAxtpWebSocketControlTest
)
string(REGEX MATCHALL "target_link_libraries[ \t\r\n]*\\([ \t\r\n]*[A-Za-z0-9_.:+-]+([ \t\r\n]|\\))[^)]*\\)" _target_link_commands "${_cmake_without_comments}")
foreach(_target_link_command IN LISTS _target_link_commands)
    if(NOT _target_link_command MATCHES "^target_link_libraries[ \t\r\n]*\\([ \t\r\n]*([A-Za-z0-9_.:+-]+)")
        list(APPEND _violations "could not identify a target_link_libraries owner while checking runtime media boundaries")
        continue()
    endif()

    set(_link_target "${CMAKE_MATCH_1}")
    if(_link_target IN_LIST _legacy_7010_link_targets)
        continue()
    endif()

    if(_target_link_command MATCHES "(^|[^A-Za-z0-9_:])axtp_[A-Za-z0-9_]+([^A-Za-z0-9_]|$)" OR
            _target_link_command MATCHES "(^|[^A-Za-z0-9_:])axtp::[A-Za-z0-9_]+([^A-Za-z0-9_]|$)")
        list(APPEND _violations "${_link_target} must not link cpp-runtime targets directly")
    endif()
    if(_target_link_command MATCHES "(^|[^A-Za-z0-9_:-])axtp_transport_[A-Za-z0-9_]+([^A-Za-z0-9_:-]|$)" OR
            _target_link_command MATCHES "(^|[^A-Za-z0-9_:-])axtp::transport_[A-Za-z0-9_]+([^A-Za-z0-9_:-]|$)")
        list(APPEND _violations "${_link_target} must not link concrete cpp-runtime transports directly")
    endif()

    if(_target_link_command MATCHES "(^|[^A-Za-z0-9_:])axtp_media_profile([^A-Za-z0-9_:]|$)" OR
            _target_link_command MATCHES "(^|[^A-Za-z0-9_:])axtp::media_profile([^A-Za-z0-9_:]|$)")
        list(APPEND _violations "${_link_target} must not link the cpp-runtime media profile; only the exact 7010 legacy targets are exempt")
    endif()
    if(_target_link_command MATCHES "(^|[^A-Za-z0-9_:])axtp_stream([^A-Za-z0-9_:]|$)" OR
            _target_link_command MATCHES "(^|[^A-Za-z0-9_:])axtp::stream([^A-Za-z0-9_:]|$)")
        list(APPEND _violations "${_link_target} must not link the cpp-runtime Host stream target; only the exact 7010 legacy targets are exempt")
    endif()
endforeach()

set(_legacy_7010_source_allowlist
    "src/hid/HidAxtpRuntimeHost.cpp"
    "src/hid/HidAxtpRuntimeHost.h"
)
set(_legacy_7010_test_source_allowlist
    "tests/hid_axtp_protocol_test.cpp"
    "tests/hid_axtp_websocket_control_test.cpp"
)

file(GLOB_RECURSE _production_source_files
    "${NEARCAST_REPO_ROOT}/src/*.cpp"
    "${NEARCAST_REPO_ROOT}/src/*.h"
    "${NEARCAST_REPO_ROOT}/src/*.hpp"
    "${NEARCAST_REPO_ROOT}/src/*.inc"
)
foreach(_source_file IN LISTS _production_source_files)
    file(RELATIVE_PATH _relative_source_file "${NEARCAST_REPO_ROOT}" "${_source_file}")
    string(REPLACE "\\" "/" _relative_source_file "${_relative_source_file}")
    if(_relative_source_file IN_LIST _legacy_7010_source_allowlist)
        continue()
    endif()

    file(READ "${_source_file}" _source_text)
    _strip_cpp_comments("${_source_text}" _source_without_comments)
    if(_source_without_comments MATCHES "#[ \t]*include[ \t]*[<\"](axtp_[A-Za-z0-9_]+\\.(h|hpp)|core/(protocol|runtime|support)/|json_rpc/|profiles/|sdk/|stream/|transports/)" OR
            _source_without_comments MATCHES "axtp::")
        list(APPEND _violations "${_relative_source_file} must use Axent contracts instead of cpp-runtime APIs")
    endif()
endforeach()

file(GLOB_RECURSE _test_source_files
    "${NEARCAST_REPO_ROOT}/tests/*.cpp"
    "${NEARCAST_REPO_ROOT}/tests/*.h"
    "${NEARCAST_REPO_ROOT}/tests/*.hpp"
)
foreach(_source_file IN LISTS _test_source_files)
    file(RELATIVE_PATH _relative_source_file "${NEARCAST_REPO_ROOT}" "${_source_file}")
    string(REPLACE "\\" "/" _relative_source_file "${_relative_source_file}")
    if(_relative_source_file IN_LIST _legacy_7010_test_source_allowlist)
        continue()
    endif()

    file(READ "${_source_file}" _source_text)
    _strip_cpp_comments("${_source_text}" _source_without_comments)
    if(_source_without_comments MATCHES "#[ \t]*include[ \t]*[<\"](axtp_[A-Za-z0-9_]+\\.(h|hpp)|core/(protocol|runtime|support)/|json_rpc/|profiles/|sdk/|stream/|transports/)" OR
            _source_without_comments MATCHES "axtp::")
        list(APPEND _violations "${_relative_source_file} must test Axent contracts instead of cpp-runtime APIs")
    endif()
endforeach()

if(_violations)
    string(REPLACE ";" "\n  - " _violation_text "${_violations}")
    message(FATAL_ERROR "Axent HID production boundary violations:\n  - ${_violation_text}")
endif()

message(STATUS "Axent HID and runtime media production boundaries verified.")
