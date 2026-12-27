/**
 * @file test_polling_app_timer.c
 *
 * @brief Tests timekeeping in the polling hardware model, and in the timing.c file that it uses,
 *        with a fake system clock.
 */

#ifdef __linux__
// Needed for clock_gettime with -std=c99 (timing.c also defines this, but it must come before any includes)
#define _POSIX_C_SOURCE 199309L
#endif // __linux__

#include "unity.h"
#include "polling_app_timer.h"
#include "app_timer_test_access.h"

#include <stdint.h>
#include <stdbool.h>
#include <time.h>

#define USECS_PER_MIN (60ull * 1000ull * 1000ull)
#define MS_PER_MIN    (60u * 1000u)

// Time between polls, chosen so that polls don't line up with timer expiries
#define POLL_INTERVAL_USECS (997u)

// Fake system time
static uint64_t _now_usecs = 0u;


#ifdef __linux__
// Build timing.c into this file, with a fake clock_gettime
static int _fake_clock_gettime(clockid_t clock, struct timespec *ts)
{
    // Any other clock may jump when the system time is changed
    TEST_ASSERT_EQUAL(CLOCK_MONOTONIC, clock);

    ts->tv_sec = (time_t) (_now_usecs / 1000000u);
    ts->tv_nsec = (long) ((_now_usecs % 1000000u) * 1000u);
    return 0;
}

#define clock_gettime _fake_clock_gettime
#include "timing.c"
#undef clock_gettime
#else
// The other platforms' clocks can't be faked, so only the hardware model is tested
#include "timing.h"

void timing_init(void)
{
}

uint64_t timing_usecs_elapsed(void)
{
    return _now_usecs;
}
#endif // __linux__


static app_timer_t _timer;
static uint32_t _fire_count;
static uint64_t _fire_time;


static void _handler(void *context)
{
    (void) context;
    _fire_count += 1u;
    _fire_time = _now_usecs;
}


static void _poll_for(uint64_t usecs)
{
    uint64_t end = _now_usecs + usecs;

    while (_now_usecs < end)
    {
        _now_usecs += POLL_INTERVAL_USECS;
        polling_app_timer_poll();
    }
}


// Check that a single-shot timer fires once, at the first poll after it is due
static void _check_fires_on_time(uint32_t minutes)
{
    _fire_count = 0u;
    uint64_t due = _now_usecs + (minutes * USECS_PER_MIN);

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&_timer, minutes * MS_PER_MIN, NULL));
    _poll_for((minutes + 5u) * USECS_PER_MIN);

    TEST_ASSERT_EQUAL_UINT32(1u, _fire_count);
    TEST_ASSERT_TRUE_MESSAGE(_fire_time >= due, "timer expired early");
    // The default build loses the time between the expiry and the poll for each counter period (at most 2 here)
    TEST_ASSERT_TRUE_MESSAGE(_fire_time <= (due + (3u * POLL_INTERVAL_USECS)), "timer expired late");
}


void setUp(void)
{
    app_timer_test_reset();
    _now_usecs = 1234567890123456ull;
    _fire_count = 0u;
    TEST_ASSERT_EQUAL(APP_TIMER_OK, polling_app_timer_init());
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_create(&_timer, _handler, APP_TIMER_TYPE_SINGLE_SHOT));
}


void tearDown(void)
{
}


// Whole seconds and fractions of a second are both converted to microseconds
void test_timing_usecs_elapsed(void)
{
    _now_usecs = 5000001u;
    TEST_ASSERT_EQUAL_UINT64(5000001u, timing_usecs_elapsed());

    _now_usecs = 5999999u;
    TEST_ASSERT_EQUAL_UINT64(5999999u, timing_usecs_elapsed());

    // More than 32 bits of seconds
    _now_usecs = 5000000000123456ull;
    TEST_ASSERT_EQUAL_UINT64(5000000000123456ull, timing_usecs_elapsed());
}


// Timers shorter than the longest counter period (60 minutes)
void test_short_periods(void)
{
    _check_fires_on_time(1u);
    _check_fires_on_time(59u);
}


/* Timers as long as the longest counter period, or longer. The end of the counter period must be
 * noticed even if the counter has already wrapped by the time it is polled. */
void test_periods_longer_than_max_count(void)
{
    _check_fires_on_time(60u);
    _check_fires_on_time(61u);
    _check_fires_on_time(69u);
}


/* 72 minutes is more than 2^32 microseconds. It must be rejected if that doesn't fit in
 * app_timer_running_count_t, and not wrap around to a much shorter period. */
void test_period_longer_than_32_bits(void)
{
#ifdef APP_TIMER_RUNNING_COUNT_UINT64
    _check_fires_on_time(72u);
#else
    bool active = true;
    TEST_ASSERT_EQUAL(APP_TIMER_INVALID_PARAM, app_timer_start(&_timer, 72u * MS_PER_MIN, NULL));
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_is_active(&_timer, &active));
    TEST_ASSERT_FALSE(active);
#endif // APP_TIMER_RUNNING_COUNT_UINT64

    // The longest period that can be passed in must never wrap to a short one
    (void) app_timer_start(&_timer, (app_timer_period_t) -1, NULL);
    _fire_count = 0u;
    _poll_for(10u * USECS_PER_MIN);
    TEST_ASSERT_EQUAL_UINT32(0u, _fire_count);
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stop(&_timer));
}


int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_timing_usecs_elapsed);
    RUN_TEST(test_short_periods);
    RUN_TEST(test_periods_longer_than_max_count);
    RUN_TEST(test_period_longer_than_32_bits);

    return UNITY_END();
}
