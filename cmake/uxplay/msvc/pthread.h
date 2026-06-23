#pragma once

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <windows.h>

#if !defined(_MSC_VER) && !defined(_TIMESPEC_DEFINED)
#define _TIMESPEC_DEFINED
struct timespec {
    time_t tv_sec;
    long tv_nsec;
};
#endif

typedef HANDLE pthread_t;
typedef CRITICAL_SECTION pthread_mutex_t;
typedef CONDITION_VARIABLE pthread_cond_t;

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif

static int clock_gettime(int clock_id, struct timespec* value)
{
    (void)clock_id;
    if (value == NULL) {
        return EINVAL;
    }

    FILETIME fileTime;
    GetSystemTimePreciseAsFileTime(&fileTime);
    ULARGE_INTEGER now;
    now.LowPart = fileTime.dwLowDateTime;
    now.HighPart = fileTime.dwHighDateTime;

    const uint64_t windowsToUnix100ns = 116444736000000000ULL;
    const uint64_t unix100ns = now.QuadPart > windowsToUnix100ns ? now.QuadPart - windowsToUnix100ns : 0;
    value->tv_sec = (time_t)(unix100ns / 10000000ULL);
    value->tv_nsec = (long)((unix100ns % 10000000ULL) * 100ULL);
    return 0;
}

struct nearcast_pthread_start_context {
    void* (*start_routine)(void*);
    void* arg;
};

static DWORD WINAPI nearcast_pthread_trampoline(LPVOID value)
{
    struct nearcast_pthread_start_context* context = (struct nearcast_pthread_start_context*)value;
    void* (*start_routine)(void*) = context->start_routine;
    void* arg = context->arg;
    free(context);
    start_routine(arg);
    return 0;
}

static int pthread_create(pthread_t* thread, const void* attr, void* (*start_routine)(void*), void* arg)
{
    (void)attr;
    if (thread == NULL || start_routine == NULL) {
        return EINVAL;
    }

    struct nearcast_pthread_start_context* context =
        (struct nearcast_pthread_start_context*)malloc(sizeof(struct nearcast_pthread_start_context));
    if (context == NULL) {
        return ENOMEM;
    }

    context->start_routine = start_routine;
    context->arg = arg;
    *thread = CreateThread(NULL, 0, nearcast_pthread_trampoline, context, 0, NULL);
    if (*thread == NULL) {
        free(context);
        return (int)GetLastError();
    }

    return 0;
}

static int pthread_join(pthread_t thread, void** retval)
{
    (void)retval;
    if (thread == NULL) {
        return EINVAL;
    }

    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return 0;
}

static int pthread_mutex_init(pthread_mutex_t* mutex, const void* attr)
{
    (void)attr;
    if (mutex == NULL) {
        return EINVAL;
    }

    InitializeCriticalSection(mutex);
    return 0;
}

static int pthread_mutex_destroy(pthread_mutex_t* mutex)
{
    if (mutex == NULL) {
        return EINVAL;
    }

    DeleteCriticalSection(mutex);
    return 0;
}

static int pthread_mutex_lock(pthread_mutex_t* mutex)
{
    if (mutex == NULL) {
        return EINVAL;
    }

    EnterCriticalSection(mutex);
    return 0;
}

static int pthread_mutex_unlock(pthread_mutex_t* mutex)
{
    if (mutex == NULL) {
        return EINVAL;
    }

    LeaveCriticalSection(mutex);
    return 0;
}

static int pthread_cond_init(pthread_cond_t* cond, const void* attr)
{
    (void)attr;
    if (cond == NULL) {
        return EINVAL;
    }

    InitializeConditionVariable(cond);
    return 0;
}

static int pthread_cond_destroy(pthread_cond_t* cond)
{
    (void)cond;
    return 0;
}

static int pthread_cond_signal(pthread_cond_t* cond)
{
    if (cond == NULL) {
        return EINVAL;
    }

    WakeConditionVariable(cond);
    return 0;
}

static DWORD nearcast_pthread_timeout_ms(const struct timespec* abstime)
{
    if (abstime == NULL) {
        return INFINITE;
    }

    FILETIME fileTime;
    GetSystemTimePreciseAsFileTime(&fileTime);
    ULARGE_INTEGER now;
    now.LowPart = fileTime.dwLowDateTime;
    now.HighPart = fileTime.dwHighDateTime;

    const uint64_t windowsToUnix100ns = 116444736000000000ULL;
    const uint64_t now100ns = now.QuadPart > windowsToUnix100ns ? now.QuadPart - windowsToUnix100ns : 0;
    const uint64_t target100ns =
        ((uint64_t)abstime->tv_sec * 10000000ULL) + ((uint64_t)abstime->tv_nsec / 100ULL);

    if (target100ns <= now100ns) {
        return 0;
    }

    const uint64_t deltaMs = (target100ns - now100ns + 9999ULL) / 10000ULL;
    return deltaMs > INFINITE ? INFINITE - 1 : (DWORD)deltaMs;
}

static int pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex, const struct timespec* abstime)
{
    if (cond == NULL || mutex == NULL) {
        return EINVAL;
    }

    const BOOL ok = SleepConditionVariableCS(cond, mutex, nearcast_pthread_timeout_ms(abstime));
    if (ok) {
        return 0;
    }

    const DWORD error = GetLastError();
    return error == ERROR_TIMEOUT ? ETIMEDOUT : (int)error;
}
