/**
 * @file timing.c
 * @author Erik Nyquist
 *
 * @brief Implements platform-specific time measurement function
 */


// Must be defined before including any headers, to get clock_gettime when building with -std=c99
#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 199309L
#endif // __linux__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdlib.h>
#include <stdint.h>

#if defined(_WIN32)
#include <Windows.h>
static uint64_t _perf_freq;
#elif defined(__linux__)
#include <time.h>
#elif defined(ARDUINO)
#include <Arduino.h>
#else
#error "Platform not supported"
#endif // _WIN32


/**
 * @see timing.h
 */
uint64_t timing_usecs_elapsed(void)
{
#if defined(_WIN32)
    LARGE_INTEGER tcounter = {0};
    uint64_t tick_value = 0u;
    if (QueryPerformanceCounter(&tcounter) != 0)
    {
        tick_value = tcounter.QuadPart;
    }

    if (0u == _perf_freq)
    {
        return 0u; // timing_init not called, or QueryPerformanceFrequency failed
    }

    /* Convert ticks to microseconds without dividing the frequency down first, which would
     * truncate (e.g. 3.579545MHz -> 3 ticks per usec, ~19% error) or divide by 0 (< 1MHz).
     * Split into whole seconds + remainder, so that ticks * 1000000 can't overflow. */
    uint64_t secs = tick_value / _perf_freq;
    uint64_t remainder_ticks = tick_value % _perf_freq;
    return (secs * 1000000ULL) + ((remainder_ticks * 1000000ULL) / _perf_freq);
#elif defined(__linux__)
    // Monotonic clock, so that changes to the system time don't affect timers
    struct timespec ts = {.tv_sec=0, .tv_nsec=0};
    (void) clock_gettime(CLOCK_MONOTONIC, &ts);
    return (((uint64_t) ts.tv_sec) * 1000000ULL) + (((uint64_t) ts.tv_nsec) / 1000ULL);
#elif defined(ARDUINO)
    /* micros() returns a 32-bit value, which wraps about every 71 minutes. Extend it to
     * 64 bits by counting the wraps; this relies on this function being called at least
     * once per wrap, which the polling loop does (and it is not safe to call from interrupts).
     * Make sure to use APP_TIMER_COUNT_UINT32 when using this polling model on arduino platforms. */
    static uint32_t last_micros = 0u;
    static uint64_t wrapped_usecs = 0u;

    uint32_t now = micros();
    if (now < last_micros)
    {
        wrapped_usecs += (1ULL << 32);
    }

    last_micros = now;
    return wrapped_usecs + (uint64_t) now;
#else
#error "Platform not supported"
#endif // _WIN32
}


/**
 * @see timing.h
 */
void timing_init(void)
{
#if defined(_WIN32)
    LARGE_INTEGER tcounter = {0};
    if (QueryPerformanceFrequency(&tcounter) != 0)
    {
        _perf_freq = tcounter.QuadPart;
    }
#elif defined(__linux__)
    // Nothing to do
#elif defined(ARDUINO)
    // Nothing to do
#else
#error "Platform not supported"
#endif // _WIN32
}

#ifdef __cplusplus
}
#endif
