/* Compile the REAL implementation with failures at its OS/thread boundary.
 * This translation unit is test-only; no hooks enter the production target. */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdbool.h>
#include "threads.h"
#include "netutils.h"
#include "httpd.h"

enum fault_kind { NO_FAULT, CREATE_FAIL, LISTEN4_FAIL, LISTEN6_FAIL };
static enum fault_kind fault;
static int listen_calls;
static int wrapped_create(pthread_t *thread, const void *attr, void *(*entry)(void *), void *arg) {
    if (fault == CREATE_FAIL) return EAGAIN;
    return pthread_create(thread, attr, entry, arg);
}
static int wrapped_listen(SOCKET fd, int backlog) {
    listen_calls++;
    if ((fault == LISTEN4_FAIL && listen_calls == 1) || (fault == LISTEN6_FAIL && listen_calls == 2)) {
        WSASetLastError(WSAEINVAL);
        return SOCKET_ERROR;
    }
    return listen(fd, backlog);
}
#define pthread_create wrapped_create
#define listen wrapped_listen
#include "../third_party/uxplay/lib/httpd.c"
#undef pthread_create
#undef listen

static int can_bind(unsigned short port, int ipv6) {
    SOCKET fd = socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
    BOOL exclusive = TRUE;
    int result;
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&exclusive, sizeof(exclusive));
    if (ipv6) {
        struct sockaddr_in6 addr = {0};
        DWORD only = 1;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (char *)&only, sizeof(only));
        addr.sin6_family = AF_INET6; addr.sin6_port = htons(port);
        result = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    } else {
        struct sockaddr_in addr = {0};
        addr.sin_family = AF_INET; addr.sin_port = htons(port);
        result = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    }
    closesocket(fd);
    return result == 0;
}
static int exercise(enum fault_kind kind) {
    logger_t *logger = logger_init();
    httpd_callbacks_t callbacks = {0};
    httpd_t *service = httpd_init(logger, &callbacks, 0);
    unsigned short port = 0;
    int result, ports_released, joined;
    fault = kind; listen_calls = 0;
    result = httpd_start(service, &port);
    if (kind == LISTEN6_FAIL && listen_calls < 2) {
        printf("IPv6 unavailable: second-listen fault not exercised\n");
        httpd_stop(service); httpd_destroy(service); logger_destroy(logger);
        return 0;
    }
    joined = !httpd_is_running(service);
    ports_released = can_bind(port, 0) && can_bind(port, 1);
    if (result >= 0 || !joined || !ports_released) {
        fprintf(stderr, "FAIL: start fault %d: result=%d joined=%d ports_released=%d\n", kind, result, joined, ports_released);
        httpd_destroy(service); logger_destroy(logger);
        return 1;
    }
    httpd_stop(service); httpd_stop(service);
    fault = NO_FAULT; listen_calls = 0;
    result = httpd_start(service, &port);
    if (result != 1) { fprintf(stderr, "FAIL: startup must be retryable\n"); return 1; }
    httpd_stop(service); httpd_stop(service);
    if (httpd_is_running(service) || !can_bind(port, 0) || !can_bind(port, 1)) {
        fprintf(stderr, "FAIL: retry stop must release all listeners\n"); return 1;
    }
    httpd_destroy(service); logger_destroy(logger);
    printf("startup fault %d rolled back; real retry/stop released listeners\n", kind);
    return 0;
}
int main(void) {
    WSADATA wsa;
    int result;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 2;
    result = exercise(CREATE_FAIL) || exercise(LISTEN4_FAIL) || exercise(LISTEN6_FAIL);
    WSACleanup();
    return result;
}
