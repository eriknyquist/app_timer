/**
 * @file polling_app_timer.c
 * @author Erik Nyquist
 *
 * @brief Implements an app_timer HW model for any C program running on a modern OS,
 *        using a polling approach
 */

#include <stdint.h>
#include <stdbool.h>
#include "polling_app_timer.h"
#include "timing.h"


#ifdef __cplusplus
extern "C" {
#endif


/**
 * 60 minutes in microseconds; the longest period that will be configured. This leaves a good 11
 * minutes of slack to ensure we don't overflow a uint32 before the polling loop makes it around
 */
#define MAX_COUNT (60u * 60 * 1000u * 1000u)


/**
 * This model implements a "continuous" counter (see APP_TIMER_CONTINUOUS_COUNTER): the counter
 * value is microseconds since _init, wrapping from MAX_COUNT back to 0, and it is never stopped
 * or reset; setting a period only records when that period started. This means app_timer can
 * keep track of time without losing any ticks when the period is changed.
 */
static uint64_t _base_usecs = 0u;                ///< timing_usecs_elapsed() value at _init
static uint64_t _period_start_usecs = 0u;        ///< timing_usecs_elapsed() value when the current period was set
static app_timer_count_t _period_counts = 0u;    ///< Length of the current period, in counts
static bool _running = false;                    ///< True if the counter is "running" (expiries enabled)


static app_timer_running_count_t _units_to_timer_counts(app_timer_period_t ms)
{
    /* Saturate, rather than wrap, if the period is too long for app_timer_running_count_t
     * (app_timer_start will return an error in that case) */
    const app_timer_running_count_t max_counts = (app_timer_running_count_t) -1;
    return (ms > (max_counts / 1000u)) ? max_counts : (((app_timer_running_count_t) ms) * 1000u);
}


static app_timer_count_t _read_timer_counts(void)
{
    uint64_t usecs = timing_usecs_elapsed() - _base_usecs;
    return (app_timer_count_t) (usecs % (((uint64_t) MAX_COUNT) + 1u));
}


static void _set_timer_period_counts(app_timer_count_t counts)
{
    _period_start_usecs = timing_usecs_elapsed();
    _period_counts = counts;
}


static void _set_timer_running(bool enabled)
{
    _running = enabled;
}


static void _set_interrupts_enabled(bool enabled, app_timer_int_status_t *int_status)
{
    (void) enabled;
    (void) int_status;
    ; // Nothing needed here
}


// Initialize hardware model
static bool _init(void)
{
    timing_init();
    _base_usecs = timing_usecs_elapsed();
    return true;
}


// Hardware model definition
static app_timer_hw_model_t _polling_hw_model = {
    .init = _init,
    .units_to_timer_counts = _units_to_timer_counts,
    .read_timer_counts = _read_timer_counts,
    .set_timer_period_counts = _set_timer_period_counts,
    .set_timer_running = _set_timer_running,
    .set_interrupts_enabled = _set_interrupts_enabled,
    .max_count = MAX_COUNT
};


/**
 * @see polling_app_timer.h
 */
app_timer_error_e polling_app_timer_init(void)
{
    return app_timer_init(&_polling_hw_model);
}

/**
 * @see polling_app_timer.h
 */
void polling_app_timer_poll(void)
{
    /* This doesn't use the counter value, because that wraps at MAX_COUNT; if the period is close to
     * MAX_COUNT, the counter could wrap past the start of the period before we get here */
    if (_running && ((timing_usecs_elapsed() - _period_start_usecs) >= _period_counts))
    {
        app_timer_target_count_reached();
    }
}

#ifdef __cplusplus
}
#endif
