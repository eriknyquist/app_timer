/**
 * @file test_arduino_app_timer.c
 *
 * @brief Tests how the arduino UNO hardware model handles the global interrupt flag (the I bit
 *        in SREG), using a stand-in for the Arduino core (see arduino_stub/Arduino.h).
 */

#include "unity.h"
#include "Arduino.h"
#include "arduino_app_timer.h"
#include "app_timer_test_access.h"

#include <stdbool.h>
#include <stddef.h>

#define I_BIT ((uint8_t) (1 << SREG_I))

// Another SREG bit, which should not be affected
#define C_BIT ((uint8_t) 1u)

volatile uint8_t SREG;
volatile uint8_t TIMSK1;
volatile uint8_t TCCR1A;
volatile uint8_t TCCR1B;
volatile uint8_t TIFR1;
volatile uint16_t TCNT1;
volatile uint16_t OCR1A;

void TIMER1_COMPA_vect(void);

static app_timer_t _timer;
static app_timer_t _other_timer;

static uint32_t _handler_calls;
static bool _enabled_at_handler_start;
static bool _enabled_after_start;
static bool _enabled_after_stop;


static bool _interrupts_enabled(void)
{
    return 0u != (SREG & I_BIT);
}


// Run the TIMER1 ISR like the hardware does; interrupts are disabled on entry, and enabled on return
static void _run_timer_isr(void)
{
    TEST_ASSERT_TRUE(_interrupts_enabled());
    TCNT1 = OCR1A;
    noInterrupts();
    TIMER1_COMPA_vect();
    interrupts();
}


static void _other_handler(void *context)
{
    (void) context;
}


static void _handler(void *context)
{
    (void) context;
    _handler_calls += 1u;
    _enabled_at_handler_start = _interrupts_enabled();

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&_other_timer, 1000u, NULL));
    _enabled_after_start = _interrupts_enabled();

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stop(&_other_timer));
    _enabled_after_stop = _interrupts_enabled();
}


void setUp(void)
{
    app_timer_test_reset();
    SREG = I_BIT;
    _handler_calls = 0u;
    TEST_ASSERT_EQUAL(APP_TIMER_OK, arduino_app_timer_init());
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_create(&_timer, _handler, APP_TIMER_TYPE_REPEATING));
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_create(&_other_timer, _other_handler, APP_TIMER_TYPE_SINGLE_SHOT));
}


void tearDown(void)
{
}


// Interrupts are still enabled after app_timer_init (must run first, only the first init does anything)
void test_interrupts_enabled_after_init(void)
{
    TEST_ASSERT_TRUE(_interrupts_enabled());
}


// Interrupts stay enabled if they were enabled before starting/stopping a timer
void test_start_stop_with_interrupts_enabled(void)
{
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&_timer, 100u, NULL));
    TEST_ASSERT_TRUE(_interrupts_enabled());
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stop(&_timer));
    TEST_ASSERT_TRUE(_interrupts_enabled());
}


// Interrupts stay disabled if they were disabled before starting/stopping a timer
void test_start_stop_with_interrupts_disabled(void)
{
    SREG = C_BIT;

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&_timer, 100u, NULL));
    TEST_ASSERT_EQUAL_HEX8(C_BIT, SREG);
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&_timer, 100u, NULL));  // Already active
    TEST_ASSERT_EQUAL_HEX8(C_BIT, SREG);
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stop(&_timer));
    TEST_ASSERT_EQUAL_HEX8(C_BIT, SREG);
}


/* Interrupts are only enabled in timer handlers with APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER,
 * and starting/stopping timers in the handler doesn't change that */
void test_interrupts_in_handler(void)
{
#ifdef APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
    const bool expected = true;
#else
    const bool expected = false;
#endif // APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&_timer, 100u, NULL));

    for (uint32_t i = 0u; i < 3u; i++)
    {
        _run_timer_isr();

        TEST_ASSERT_EQUAL_UINT32(i + 1u, _handler_calls);
        TEST_ASSERT_EQUAL(expected, _enabled_at_handler_start);
        TEST_ASSERT_EQUAL(expected, _enabled_after_start);
        TEST_ASSERT_EQUAL(expected, _enabled_after_stop);
    }

    // Outside of the ISR, the state is restored as usual
    noInterrupts();
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stop(&_timer));
    TEST_ASSERT_FALSE(_interrupts_enabled());
}


int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_interrupts_enabled_after_init);
    RUN_TEST(test_start_stop_with_interrupts_enabled);
    RUN_TEST(test_start_stop_with_interrupts_disabled);
    RUN_TEST(test_interrupts_in_handler);

    return UNITY_END();
}
