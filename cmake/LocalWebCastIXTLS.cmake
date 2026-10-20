# Isolated build patch for the pinned IXWebSocket OpenSSL server. Upstream's
# nonblocking SSL_accept loop neither waits nor expires and runs on the accept
# thread, so one silent TCP client can spin and prevent owned shutdown.
# Keep the vendored checkout untouched; reject drift instead of silently patching
# an unknown version. This normalized-source SHA is independent of git eol mode.
function(nearcast_local_webcast_ix_tls output server_output)
    set(upstream "${CMAKE_CURRENT_SOURCE_DIR}/third_party/axent/third_party/IXWebSocket/ixwebsocket")
    file(READ "${upstream}/IXSocketOpenSSL.cpp" text)
    string(REPLACE "\r\n" "\n" text "${text}")
    string(SHA256 fingerprint "${text}")
    if(NOT fingerprint STREQUAL "befffe0990b053651d0938545618be56f9ae95c49dd4ca062f22e87fd171cd45")
        message(FATAL_ERROR "Review LocalWebCastIXTLS.cmake for changed IXWebSocket OpenSSL source: ${fingerprint}")
    endif()
    string(FIND "${text}" "    bool SocketOpenSSL::openSSLServerHandshake(std::string& errMsg)" start)
    string(FIND "${text}" "    bool SocketOpenSSL::handleTLSOptions(std::string& errMsg)" end)
    if(start LESS 0 OR end LESS start)
        message(FATAL_ERROR "IXWebSocket TLS patch anchors absent")
    endif()
    string(SUBSTRING "${text}" 0 ${start} prefix)
    string(SUBSTRING "${text}" ${end} -1 suffix)
    set(handshake [=[    bool SocketOpenSSL::openSSLServerHandshake(std::string& errMsg)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (_ssl_connection == nullptr || _ssl_context == nullptr) return false;
            ERR_clear_error();
            const int result = SSL_accept(_ssl_connection);
            if (result == 1) return true;
            const int reason = SSL_get_error(_ssl_connection, result);
            if (reason != SSL_ERROR_WANT_READ && reason != SSL_ERROR_WANT_WRITE)
            {
                errMsg = getSSLError(result);
                return false;
            }
            const auto ready = Socket::poll(reason == SSL_ERROR_WANT_READ, 50, _sockfd, nullptr);
            if (ready == PollResultType::Error || ready == PollResultType::CloseRequest)
            {
                errMsg = "TLS server handshake socket closed";
                return false;
            }
        }
        errMsg = "TLS server handshake timeout";
        return false;
    }

]=])
    set(text "${prefix}${handshake}${suffix}")
    string(REPLACE "#include <cassert>" "#include <cassert>\n#include <chrono>" text "${text}")
    set(patched "${CMAKE_CURRENT_BINARY_DIR}/patched-dependencies/ixwebsocket/IXSocketOpenSSL.cpp")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/patched-dependencies/ixwebsocket")
    file(WRITE "${patched}.in" "${text}")
    configure_file("${patched}.in" "${patched}" COPYONLY)
    target_include_directories(ixwebsocket PRIVATE "${upstream}")
    set(${output} "${patched}" PARENT_SCOPE)

    # Windows SO_REUSEADDR can share an already listening endpoint, even if
    # the first listener permitted reuse. Require exclusive ownership instead.
    file(READ "${upstream}/IXSocketServer.cpp" server)
    string(REPLACE "\r\n" "\n" server "${server}")
    string(SHA256 server_fingerprint "${server}")
    if(NOT server_fingerprint STREQUAL "ad5f4bb07a960cf05eaaeb765c8e762294a91838e0f3ec19a81034aa5c94cfe3")
        message(FATAL_ERROR "Review LocalWebCastIXTLS.cmake for changed IXWebSocket server source: ${server_fingerprint}")
    endif()
    set(old_bind "        if (setsockopt(_serverFd, SOL_SOCKET, SO_REUSEADDR, (char*) &enable, sizeof(enable)) < 0)")
    set(new_bind [=[#ifdef _WIN32
        const int bindOption = SO_EXCLUSIVEADDRUSE;
#else
        const int bindOption = SO_REUSEADDR;
#endif
        if (setsockopt(_serverFd, SOL_SOCKET, bindOption, (char*) &enable, sizeof(enable)) < 0)]=])
    string(REPLACE "${old_bind}" "${new_bind}" server "${server}")
    string(REPLACE "Make that socket reusable. (allow restarting this server at will)" "Use platform-specific listener ownership (exclusive on Windows)." server "${server}")
    string(REPLACE "setsockopt(SO_REUSEADDR)" "setsockopt(listener ownership)" server "${server}")
    set(patched_server "${CMAKE_CURRENT_BINARY_DIR}/patched-dependencies/ixwebsocket/IXSocketServer.cpp")
    file(WRITE "${patched_server}.in" "${server}")
    configure_file("${patched_server}.in" "${patched_server}" COPYONLY)
    set(${server_output} "${patched_server}" PARENT_SCOPE)
endfunction()
