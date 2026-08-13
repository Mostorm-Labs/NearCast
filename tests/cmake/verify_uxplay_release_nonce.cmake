if(NOT DEFINED NEARCAST_REPO_ROOT)
    message(FATAL_ERROR "NEARCAST_REPO_ROOT is required")
endif()

set(_handler "${NEARCAST_REPO_ROOT}/third_party/uxplay/lib/raop_handlers.h")
if(NOT EXISTS "${_handler}")
    message(FATAL_ERROR "UxPlay RAOP handler is missing: ${_handler}")
endif()

file(READ "${_handler}" _source)

if(_source MATCHES "assert[ \t]*\\([^;]*pairing_session_make_nonce")
    message(FATAL_ERROR
        "pairing_session_make_nonce must not be called inside assert; "
        "Release builds compile assert expressions out")
endif()

if(NOT _source MATCHES
   "nonce_result[ \t]*=[ \t]*pairing_session_make_nonce[ \t]*\\(")
    message(FATAL_ERROR
        "UxPlay authentication nonce generation result is not checked outside assert")
endif()

if(NOT _source MATCHES
   "if[ \t]*\\([ \t]*nonce_result[ \t]*\\)[ \t\r\n]*\\{")
    message(FATAL_ERROR
        "UxPlay authentication nonce generation failure is not handled")
endif()

message(STATUS "UxPlay Release authentication nonce generation verified.")
