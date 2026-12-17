/**
 * @file app_timer_test_access.c
 *
 * @brief Builds app_timer.c for the unit tests, plus test-only access to its internal
 *        (static) state. Compiled instead of ../app_timer.c in the unit test build.
 */

#include "../app_timer.c"
#include "app_timer_test_access.h"


void app_timer_test_reset(void)
{
    _active_timers.head = NULL;
    _active_timers.tail = NULL;
    _running_timer_count = 0u;
    _inside_target_count_reached = false;
}
