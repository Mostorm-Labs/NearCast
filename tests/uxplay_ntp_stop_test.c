/* Actual NTP implementation, synchronized only at its OS boundaries.
 * No private state inspection and no hooks in the production library. */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdbool.h>
#include "raop.h"
#include "threads.h"
#include "compat.h"
#include "netutils.h"
#include "byteutils.h"
#include "utils.h"

static HANDLE receive_returned, allow_return, stop_signaled;

static int wrapped_recvfrom(SOCKET fd, char *buffer, int length, int flags,
                            struct sockaddr *from, int *from_len) {
    int result = recvfrom(fd, buffer, length, flags, from, from_len);
    int error = WSAGetLastError();
    SetEvent(receive_returned);
    if (WaitForSingleObject(allow_return, 4000) != WAIT_OBJECT_0) {
        fprintf(stderr, "FAIL: worker receive barrier was not released\n");
        abort();
    }
    WSASetLastError(error);
    return result;
}
static int wrapped_signal(pthread_cond_t *cond) {
    int result = pthread_cond_signal(cond);
    if (result == 0) SetEvent(stop_signaled);
    return result;
}
#define recvfrom wrapped_recvfrom
#define pthread_cond_signal wrapped_signal
#include "../third_party/uxplay/lib/raop_ntp.c"
#undef recvfrom
#undef pthread_cond_signal

static DWORD WINAPI stop_worker(void *ntp) {
    raop_ntp_stop((raop_ntp_t *)ntp);
    return 0;
}
static int bind_udp(SOCKET fd, unsigned short *port) {
    struct sockaddr_in addr = {0};
    int length = sizeof(addr);
    BOOL exclusive = TRUE;
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&exclusive, sizeof(exclusive));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(*port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        getsockname(fd, (struct sockaddr *)&addr, &length) != 0) return 0;
    *port = ntohs(addr.sin_port);
    return 1;
}
static int exercise(void) {
    raop_callbacks_t callbacks = {0};
    logger_t *logger = logger_init();
    timing_protocol_t protocol = NTP;
    unsigned short remote_port = 0;
    SOCKET remote = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    raop_ntp_t *ntp;
    int cycle, failed = 0;
    if (remote == INVALID_SOCKET || !bind_udp(remote, &remote_port)) return 2;
    ntp = raop_ntp_init(logger, &callbacks, "127.0.0.1", 4, remote_port, &protocol);
    if (!ntp) return 2;
    for (cycle = 0; cycle < 3 && !failed; ++cycle) {
        unsigned short port = 0;
        HANDLE owner;
        ULONGLONG start, elapsed;
        DWORD joined;
        SOCKET released;
        ResetEvent(receive_returned); ResetEvent(allow_return); ResetEvent(stop_signaled);
        raop_ntp_start(ntp, &port);
        if (!port || WaitForSingleObject(receive_returned, 4000) != WAIT_OBJECT_0) abort();
        /* Worker passed running check, but has not yet entered timed wait. */
        owner = CreateThread(NULL, 0, stop_worker, ntp, 0, NULL);
        if (!owner || WaitForSingleObject(stop_signaled, 4000) != WAIT_OBJECT_0) abort();
        /* The REAL signal has completed with no waiter; no scheduling sleep. */
        start = GetTickCount64();
        SetEvent(allow_return);
        joined = WaitForSingleObject(owner, 1000);
        elapsed = GetTickCount64() - start;
        if (joined != WAIT_OBJECT_0) {
            fprintf(stderr, "FAIL: early stop signal lost; join exceeded 1000 ms\n");
            failed = 1;
            /* Reap the old implementation safely even when the oracle fails. */
            if (WaitForSingleObject(owner, 4000) != WAIT_OBJECT_0) abort();
        }
        printf("NTP early-stop cycle %d: join observation %llu ms\n", cycle + 1, elapsed);
        CloseHandle(owner);
        raop_ntp_stop(ntp); /* Repeated stop must remain idempotent. */
        released = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (!bind_udp(released, &port)) {
            fprintf(stderr, "FAIL: joined worker did not release UDP port\n");
            failed = 1;
        }
        closesocket(released);
    }
    raop_ntp_destroy(ntp);
    logger_destroy(logger);
    closesocket(remote);
    return failed;
}
int main(void) {
    WSADATA wsa;
    int result;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 2;
    receive_returned = CreateEvent(NULL, TRUE, FALSE, NULL);
    allow_return = CreateEvent(NULL, TRUE, FALSE, NULL);
    stop_signaled = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!receive_returned || !allow_return || !stop_signaled) return 2;
    result = exercise();
    CloseHandle(receive_returned); CloseHandle(allow_return); CloseHandle(stop_signaled);
    WSACleanup();
    return result;
}
