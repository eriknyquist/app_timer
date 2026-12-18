/**
 * @file app_timer_test_access.h
 *
 * @brief Test-only access to app_timer internal state (unit tests only, not part of the API)
 */

#ifndef APP_TIMER_TEST_ACCESS_H
#define APP_TIMER_TEST_ACCESS_H

/**
 * Reset app_timer's active timer list and running count, so that a unit test which
 * fails part-way through (leaving its timers in the active list) can't corrupt or
 * crash the tests that follow. Also resets the last configured period, the counter reference
 * and (with APP_TIMER_STATS_ENABLE) the stats. Does not change the initialized state or hardware model.
 */
void app_timer_test_reset(void);

#endif // APP_TIMER_TEST_ACCESS_H
