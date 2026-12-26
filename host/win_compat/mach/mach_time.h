/* mach_absolute_time() on Windows: a 24 MHz tick counter, the unit the engine
   was written against (dispatch.c, timer, kicker all divide by 24000000). */
#pragma once
#include <stdint.h>
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif
static inline uint64_t mach_absolute_time(void) {
    static LARGE_INTEGER freq;
    static int have;
    LARGE_INTEGER now;
    if (!have) {
        QueryPerformanceFrequency(&freq);
        have = 1;
    }
    QueryPerformanceCounter(&now);
    return (uint64_t)(((unsigned __int128)(uint64_t)now.QuadPart * 24000000ull) / (uint64_t)freq.QuadPart);
}
#ifdef __cplusplus
}
#endif
