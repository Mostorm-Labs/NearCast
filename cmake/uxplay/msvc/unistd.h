#pragma once

#include <windows.h>

static int usleep(unsigned int usec)
{
    Sleep((usec + 999U) / 1000U);
    return 0;
}
