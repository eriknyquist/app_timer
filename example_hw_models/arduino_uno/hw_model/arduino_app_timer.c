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


/*
 * TIMER1 runs in normal mode, counting from 0 to 0xffff and wrapping back to 0, and is never
 * written to or stopped. Each period is scheduled with the output compare A interrupt, by
 * setting OCR1A to the current count plus the period. Because the counter is never reset,
 * this is a "continuous" counter (see APP_TIMER_CONTINUOUS_COUNTER), so app_timer can keep
 * track of time without losing any ticks when the period is changed.
 */


// Read the TIMER1 counter
static app_timer_count_t _read_timer_counts(void)
{
    return (app_timer_count_t) TCNT1;
}


// Configure TIMER1 to generate a compare match interrupt after a specific number of counts
static void _set_timer_period_counts(app_timer_count_t counts)
{
    /* Wraps modulo 0x10000 along with the counter. app_timer calls this with interrupts
     * disabled, and one TIMER1 tick is 1024 CPU cycles, so the counter can't move past
     * the new compare value before it is written, even for a period of 1 count. */
    OCR1A = (uint16_t) (TCNT1 + (uint16_t) counts);

    /* Clear any compare match flag left over from the previous period. TIMER1 keeps counting
     * even while app_timer has it "stopped" (only the interrupt is disabled), so the flag
     * may have been set long ago, and would otherwise trigger the ISR as soon as the
     * interrupt is re-enabled, expiring the new head timer immediately. Writing a 1 clears it. */
    TIFR1 = (1 << OCF1A);
}


// Enable/disable the TIMER1 compare match interrupt (the counter itself never stops)
static void _set_timer_running(bool enabled)
{
    if (enabled)
    {
        TIMSK1 |= (1 << OCIE1A); // enable timer compare match A interrupt
    }
    else
    {
        TIMSK1 &= ~(1 << OCIE1A); // disable timer compare match A interrupt
    }
}


#ifdef APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
/**
 * Set by the TIMER1 ISR, and cleared when app_timer_target_count_reached first disables interrupts
 */
static volatile bool _entered_timer_isr = false;
#endif // APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER


/* Disable interrupts, or restore them to how they were before they were disabled. They must not
 * be enabled unconditionally, because app_timer functions may be called with interrupts already
 * disabled (e.g. app_timer_start in a timer handler), and the caller relies on them staying so. */
static void _set_interrupts_enabled(bool enabled, app_timer_int_status_t *int_status)
{
    if (enabled)
    {
        // Don't let the compiler move memory accesses past the point where interrupts are enabled
        __asm__ __volatile__ ("" ::: "memory");
        SREG = (uint8_t) *int_status;
    }
    else
    {
        uint8_t status = SREG;
        noInterrupts();

#ifdef APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
        /* Interrupts are always disabled on entry to an ISR, so restoring that state would leave
         * them disabled for timer handlers. Make app_timer_target_count_reached enable them. */
        if (_entered_timer_isr)
        {
            _entered_timer_isr = false;
            status |= (1 << SREG_I);
        }
#endif // APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER

        *int_status = status;
    }
}


// Initialize hardware model
static bool _init(void)
{
    app_timer_int_status_t int_status = 0u;
    _set_interrupts_enabled(false, &int_status);
    TIMSK1 = 0;  // No TIMER1 interrupts until app_timer enables them
    TCCR1A = 0;  // Normal mode (the Arduino core sets TIMER1 up for PWM)
    TCCR1B = 0;
    TCCR1B |= (1 << CS12) | (1 << CS10); // 1024 prescaler
    _set_interrupts_enabled(true, &int_status);
    return true;
}


// ISR for timer interrupt
ISR(TIMER1_COMPA_vect)
{
#ifdef APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
    _entered_timer_isr = true;
#endif // APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER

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
