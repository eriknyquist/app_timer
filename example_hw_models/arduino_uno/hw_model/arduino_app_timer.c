/**
 * @file arduino_app_timer.c
 * @author Erik Nyquist
 *
 * @brief Implements an app_timer HW model for the Arduino UNO platform, making use of the TIMER1
 *        peripheral to generate interrupts.
 *
 *        Note that this HW model is not suitable for projects that are already using TIMER1; for example,
 *        some motor/servo libraries use TIMER1 to generate a PWM signal.
 */

#include <Arduino.h>
#include <stdint.h>
#include "arduino_app_timer.h"


#ifdef __cplusplus
extern "C" {
#endif


/**
 * The Arduino UNO's clock frequency; the speed at which the timer will count if
 * prescaler is 0
 */
#define HW_SYS_CLK_FREQ         (16000000UL)

/**
 * Using a 16-bit timer/counter
 */
#define HW_TIMER_MAX_COUNT      ((app_timer_count_t) 0xffffu)


/**
 * TIMER1 tick rate; 16MHz clock with a prescaler of 1024, resulting in a tick rate of 15,625Hz
 */
#define HW_TIMER_TICK_FREQ      (HW_SYS_CLK_FREQ / 1024UL)


/**
 * Value most recently loaded into TCNT1 by _set_timer_period_counts
 */
static volatile uint16_t _preload = 0u;


// Convert milliseconds to TIMER1 counts
static app_timer_running_count_t _units_to_timer_counts(app_timer_period_t ms)
{
    /* Use 64-bit math; (ms * tick rate) overflows 32 bits for periods over ~4.6 minutes,
     * and dividing the tick rate down first would lose precision (15,625Hz is not a
     * whole number of ticks per millisecond) */
    uint64_t counts = (((uint64_t) ms) * HW_TIMER_TICK_FREQ) / 1000ULL;

    // Saturate, rather than wrap, if the period is too long for app_timer_running_count_t
    const app_timer_running_count_t max_counts = (app_timer_running_count_t) -1;
    return (counts > (uint64_t) max_counts) ? max_counts : (app_timer_running_count_t) counts;
}


// Read the TIMER1 counter
static app_timer_count_t _read_timer_counts(void)
{
    /* Return counts elapsed since the last preload, rather than the raw TCNT1 value. TCNT1
     * overflows to 0 (not to the preload value) when the period elapses, so the raw value
     * would jump backwards if read after the overflow but before the ISR has run (e.g. by
     * app_timer_start/app_timer_stop with interrupts disabled). Counting from the preload
     * value keeps the count continuous across the overflow. */
    return (app_timer_count_t) ((uint16_t) (TCNT1 - _preload));
}


// Configure TIMER1 to overflow after a specific number of counts
static void _set_timer_period_counts(app_timer_count_t counts)
{
    uint16_t preload = (uint16_t) ((HW_TIMER_MAX_COUNT + 1UL) - counts);
    _preload = preload;
    TCNT1 = preload;

    /* Clear any overflow flag left over from the previous period. Timer1 keeps counting
     * even while app_timer has it "stopped" (only the interrupt is disabled), so the flag
     * may have been set long ago, and would otherwise trigger the ISR as soon as the
     * interrupt is re-enabled, expiring the new head timer immediately. Writing a 1 clears it. */
    TIFR1 = (1 << TOV1);
}


// Start/stop TIMER1 from counting
static void _set_timer_running(bool enabled)
{
    if (enabled)
    {
        TIMSK1 |= (1 << TOIE1); // enable timer overflow interrupt
    }
    else
    {
        TIMSK1 &= ~(1 << TOIE1); // disable timer overflow interrupt
    }
}


// Enable/disable interrupts
static void _set_interrupts_enabled(bool enabled, app_timer_int_status_t *int_status)
{
	(void) int_status; // Unused for this hardware model

    if (enabled)
    {
        interrupts();
    }
    else
    {
        noInterrupts();
    }
}


// Initialize hardware model
static bool _init(void)
{
    app_timer_int_status_t int_status = 0u;
    _set_interrupts_enabled(false, &int_status);
    TCCR1A = 0;
    TCCR1B = 0;
    TCCR1B |= (1 << CS12) | (1 << CS10); // 1024 prescaler
    _set_interrupts_enabled(true, &int_status);
    return true;
}


// ISR for timer interrupt
ISR(TIMER1_OVF_vect)
{
    app_timer_target_count_reached();
}


// Hardware model definition
static app_timer_hw_model_t _arduino_hw_model = {
    .init = _init,
    .units_to_timer_counts = _units_to_timer_counts,
    .read_timer_counts = _read_timer_counts,
    .set_timer_period_counts = _set_timer_period_counts,
    .set_timer_running = _set_timer_running,
    .set_interrupts_enabled = _set_interrupts_enabled,
    .max_count = HW_TIMER_MAX_COUNT
};


/**
 * @see arduino_app_timer.h
 */
app_timer_error_e arduino_app_timer_init(void)
{
    return app_timer_init(&_arduino_hw_model);
}
#ifdef __cplusplus
}
#endif
