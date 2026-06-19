#pragma once

#include <windows.h>
#include <process.h>

static int getpid(void)
{
    return _getpid();
}

static int usleep(unsigned int usec)
{
    Sleep((usec + 999U) / 1000U);
    return 0;
}
