/**
 * @file test_app_timer_options.c
 *
 * @brief Behavioural tests for app_timer, built once for each combination of build options
 *        (see the Makefile). Unlike test_app_timer.c, which checks the exact sequence of hardware
 *        model calls made by the default build, these tests drive app_timer with a simulated
 *        timer/counter, and check *when* timer handlers run.
 *
 * The simulated counter behaves like the least capable counter that the build options allow:
 *
 * - Default: the counter stops when it reaches the target count, and is reset to 0 when a new
 *   period is set.
 * - Default, with SIM_RESETTING_COUNTER (not an app_timer option, only used here): the counter is
 *   reset to 0 when it reaches the target count, and keeps counting. The hardware model accounts
 *   for the elapsed period while the interrupt is pending, as described in README.md.
 * - APP_TIMER_FREERUNNING_COUNTER: the counter keeps counting past the target count, but is still
 *   reset to 0 when a new period is set.
 * - APP_TIMER_CONTINUOUS_COUNTER: the counter is never reset; setting a new period just sets the
 *   compare value to the current count plus the period, and the counter wraps from max_count to 0.
 *
 * Time only passes when the test advances it (_sim_run_until), when a timer handler simulates its
 * own runtime (_sim_consume), or, if _sim.read_cost is set, while app_timer reads the counter (to
 * simulate the time it takes app_timer to run).
 */

#include "unity.h"
#include "app_timer_api.h"
#include "app_timer_test_access.h"

#include <stdint.h>
#include <stdbool.h>


#define SIM_MAX_COUNT (0xFFFFu)
#define SIM_MAX_COUNT_P1 (((uint64_t) SIM_MAX_COUNT) + 1u)

#define MAX_FIRES (128u)


// Simulated hardware timer/counter
typedef struct
{
    uint64_t now;               // Absolute simulated time in ticks
    app_timer_count_t count;    // Counter value
    app_timer_count_t target;   // Counter value at which the interrupt fires
    bool running;               // Counter enabled by set_timer_running
    bool halted;                // Counter stopped at the target count (default build only)
    bool armed;                 // Interrupt will fire when count reaches target
    bool pending;               // Interrupt has fired, and is waiting to be handled
    uint64_t pending_since;     // Time at which the pending interrupt fired
    bool irq_enabled;           // Last value passed to set_interrupts_enabled
    bool in_isr;                // True while app_timer_target_count_reached is being called
    uint64_t latency;           // Ticks between the interrupt firing and the ISR running
    uint64_t read_cost;         // Ticks that pass each time read_timer_counts is called
    uint32_t units_per_count;   // Time units per tick, for units_to_timer_counts (0 is the same as 1)
    uint32_t stop_calls;        // Number of set_timer_running(false) calls
    void (*other_isr)(void);    // Another pending interrupt, runs once when interrupts are next enabled
    void (*entry_isr)(void);    // Higher-priority interrupt, runs once when the timer ISR is next entered
    void (*convert_isr)(void);  // Another interrupt, runs once during the next units_to_timer_counts call
} sim_t;

static sim_t _sim;


/**
 * Advance the simulated counter by up to 'ticks' ticks, stopping early if the counter reaches
 * the target count. Returns the number of ticks advanced.
 */
static uint64_t _sim_step(uint64_t ticks)
{
    uint64_t step = ticks;
    bool hit = false;
    bool counting = _sim.running && !_sim.halted;

    if (counting && _sim.armed)
    {
        uint64_t to_target = (((uint64_t) _sim.target) + SIM_MAX_COUNT_P1 - ((uint64_t) _sim.count)) % SIM_MAX_COUNT_P1;
        if (0u == to_target)
        {
            to_target = SIM_MAX_COUNT_P1;
        }

        if (to_target <= step)
        {
            step = to_target;
            hit = true;
        }
    }

    _sim.now += step;

    if (counting)
    {
        _sim.count = (app_timer_count_t) ((((uint64_t) _sim.count) + step) % SIM_MAX_COUNT_P1);
    }

    if (hit)
    {
        _sim.armed = false;
        _sim.pending = true;
        _sim.pending_since = _sim.now;
#if defined(SIM_RESETTING_COUNTER)
        _sim.count = 0u;
#elif !defined(APP_TIMER_FREERUNNING_COUNTER) && !defined(APP_TIMER_CONTINUOUS_COUNTER)
        _sim.halted = true;
#endif
    }

    return step;
}


// Let 'ticks' ticks pass without handling interrupts (e.g. time spent inside app_timer, or in a handler)
static void _sim_consume(uint64_t ticks)
{
    while (ticks > 0u)
    {
        ticks -= _sim_step(ticks);
    }
}


// Let time pass up to absolute time 't', handling interrupts as they fire
static void _sim_run_until(uint64_t t)
{
    for (;;)
    {
        if (_sim.pending && _sim.irq_enabled && (_sim.now >= (_sim.pending_since + _sim.latency)))
        {
            _sim.pending = false;

            if (NULL != _sim.entry_isr)
            {
                void (*isr)(void) = _sim.entry_isr;
                _sim.entry_isr = NULL;
                isr();
            }

            _sim.in_isr = true;
            app_timer_target_count_reached();
            _sim.in_isr = false;
            continue;
        }

        if (_sim.now >= t)
        {
            break;
        }

        uint64_t ticks = t - _sim.now;

        if (_sim.pending && ((_sim.pending_since + _sim.latency) > _sim.now))
        {
            uint64_t until_isr = (_sim.pending_since + _sim.latency) - _sim.now;
            ticks = (until_isr < ticks) ? until_isr : ticks;
        }

        (void) _sim_step(ticks);
    }
}


// Hardware model functions

static bool _hw_init(void)
{
    return true;
}

static app_timer_running_count_t _hw_units_to_timer_counts(app_timer_period_t time)
{
    if (_sim.irq_enabled && (NULL != _sim.convert_isr))
    {
        void (*isr)(void) = _sim.convert_isr;
        _sim.convert_isr = NULL;
        isr();
    }

    // 1 unit == 1 tick, unless the test has set units_per_count
    return (app_timer_running_count_t) ((_sim.units_per_count > 1u) ? (time / _sim.units_per_count) : time);
}

static app_timer_count_t _hw_read_timer_counts(void)
{
    app_timer_count_t ret = _sim.count;

#ifdef SIM_RESETTING_COUNTER
    if (_sim.pending)
    {
        // Counter was reset when it reached the target count, so add the period that elapsed
        uint64_t count = ((uint64_t) _sim.target) + _sim.count;
        ret = (app_timer_count_t) ((count > SIM_MAX_COUNT) ? SIM_MAX_COUNT : count);
    }
#endif // SIM_RESETTING_COUNTER

    _sim_consume(_sim.read_cost);
    return ret;
}

static void _hw_set_timer_period_counts(app_timer_count_t counts)
{
    TEST_ASSERT_TRUE_MESSAGE(counts > 0u, "set_timer_period_counts called with 0");
    TEST_ASSERT_TRUE_MESSAGE(counts <= SIM_MAX_COUNT, "set_timer_period_counts called with more than max_count");

#if defined(APP_TIMER_CONTINUOUS_COUNTER)
    _sim.target = (app_timer_count_t) ((((uint64_t) _sim.count) + counts) % SIM_MAX_COUNT_P1);
#else
    _sim.count = 0u;
    _sim.target = counts;
#endif

    _sim.halted = false;
    _sim.armed = true;
    _sim.pending = false;
}

static void _hw_set_timer_running(bool enabled)
{
    _sim.running = enabled;

    if (!enabled)
    {
        _sim.stop_calls += 1u;
    }
}

static void _hw_set_interrupts_enabled(bool enabled, app_timer_int_status_t *status)
{
    (void) status;
    _sim.irq_enabled = enabled;

    if (enabled && (NULL != _sim.other_isr))
    {
        void (*isr)(void) = _sim.other_isr;
        _sim.other_isr = NULL;
        isr();
    }
}

static app_timer_hw_model_t _hw_model =
{
    .max_count = SIM_MAX_COUNT,
    .init = _hw_init,
    .units_to_timer_counts = _hw_units_to_timer_counts,
    .read_timer_counts = _hw_read_timer_counts,
    .set_timer_period_counts = _hw_set_timer_period_counts,
    .set_timer_running = _hw_set_timer_running,
    .set_interrupts_enabled = _hw_set_interrupts_enabled
};


// A timer, plus a record of when its handler ran, and what the handler should do

typedef struct
{
    app_timer_t timer;
    uint64_t fire_times[MAX_FIRES];
    bool irq_enabled_in_handler[MAX_FIRES];
    bool active_in_handler[MAX_FIRES];
    uint32_t fire_count;
    uint64_t handler_cost;   // Ticks the handler takes to run
    bool stop_in_handler;    // Handler stops its own timer
    app_timer_t *start_in_handler;   // Other timer started at the end of the handler, with a period of 50
    void (*raise_in_handler)(void);  // Other interrupt that becomes pending at the end of the handler
#ifdef APP_TIMER_STATS_ENABLE
    app_timer_stats_t stats_in_handler;
#endif // APP_TIMER_STATS_ENABLE
} test_timer_t;


static void _test_handler(void *context)
{
    test_timer_t *t = (test_timer_t *) context;

    TEST_ASSERT_TRUE_MESSAGE(_sim.in_isr, "handler called outside of app_timer_target_count_reached");
    TEST_ASSERT_TRUE_MESSAGE(t->fire_count < MAX_FIRES, "too many handler calls");

    t->fire_times[t->fire_count] = _sim.now;
    t->irq_enabled_in_handler[t->fire_count] = _sim.irq_enabled;
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_is_active(&t->timer, &t->active_in_handler[t->fire_count]));
    t->fire_count += 1u;

#ifdef APP_TIMER_STATS_ENABLE
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&t->stats_in_handler));
#endif // APP_TIMER_STATS_ENABLE

    _sim_consume(t->handler_cost);

    if (t->stop_in_handler)
    {
        TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stop(&t->timer));
    }

    if (NULL != t->start_in_handler)
    {
        // The context of each timer is its test_timer_t, which has the app_timer_t as its first member
        TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(t->start_in_handler, 50u, t->start_in_handler));
    }

    if (NULL != t->raise_in_handler)
    {
        _sim.other_isr = t->raise_in_handler;
    }
}


static void _create(test_timer_t *t, app_timer_type_e type)
{
    *t = (test_timer_t) {0};
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_create(&t->timer, _test_handler, type));
}


static void _start(test_timer_t *t, app_timer_period_t period)
{
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&t->timer, period, t));
}


static void _stop(test_timer_t *t)
{
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stop(&t->timer));
}


static void _init(void)
{
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_init(&_hw_model));
}


void setUp(void)
{
    app_timer_test_reset();
    _sim = (sim_t) {0};
    _sim.irq_enabled = true;
}


void tearDown(void)
{
}


// ---------------------------------------------------------------------------------------------
// Tests for every build


// A single-shot timer runs its handler once, on time
void test_single_shot_fires_on_time(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&a, 100u);
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT64(100u, a.fire_times[0]);
}


// A repeating timer runs its handler every period, on time, until it is stopped
void test_repeating_fires_on_time(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_REPEATING);

    _start(&a, 100u);
    _sim_run_until(1050u);
    _stop(&a);
    _sim_run_until(2000u);

    TEST_ASSERT_EQUAL_UINT32(10u, a.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
        TEST_ASSERT_EQUAL_UINT64((i + 1u) * 100u, a.fire_times[i]);
    }
}


// A timer period longer than the counter's max_count is handled across several counter periods
void test_period_longer_than_max_count(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&a, 200000u);
    _sim_run_until(300000u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT64(200000u, a.fire_times[0]);
}


// Timers started at different times run their handlers in order of expiry, on time
void test_multiple_timers_fire_in_order(void)
{
    _init();
    test_timer_t a, b, c;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&c, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&a, 300u);
    _sim_run_until(10u);
    _start(&b, 100u);   // New head timer
    _sim_run_until(20u);
    _start(&c, 200u);   // Goes between b and a
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, c.fire_count);
    TEST_ASSERT_EQUAL_UINT64(110u, b.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(220u, c.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(300u, a.fire_times[0]);
}


// Stopping the head timer re-configures the counter for the next one, which still fires on time
void test_stop_head_timer(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&a, 100u);
    _start(&b, 300u);
    _sim_run_until(50u);
    _stop(&a);
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(0u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(300u, b.fire_times[0]);
}


/* If a handler runs past the expiry of the next timer, the next timer still runs (shortly
 * after), and is counted in num_expiry_overflows */
void test_next_timer_overdue_after_slow_handler(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    a.handler_cost = 10u;

    _start(&a, 100u);
    _start(&b, 105u);
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(100u, a.fire_times[0]);
    // a's handler finishes at 110, then the counter is configured for 1 tick
    TEST_ASSERT_EQUAL_UINT64(111u, b.fire_times[0]);

#ifdef APP_TIMER_STATS_ENABLE
    app_timer_stats_t stats;
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(1u, stats.num_expiry_overflows);
#endif // APP_TIMER_STATS_ENABLE
}


// Timer used by the simulated interrupts below
static test_timer_t *_isr_timer = NULL;

static void _isr_start_timer(void)
{
    _start(_isr_timer, 50u);
}

static void _isr_stop_timer(void)
{
    _stop(_isr_timer);
}


/* An interrupt that was waiting for app_timer_target_count_reached runs as soon as interrupts
 * are enabled at the end of it. If it starts a timer when no others are active, the counter
 * must be started again, so that the timer (and any started after it) fires on time */
void test_start_from_pending_interrupt_only_timer(void)
{
    _init();
    test_timer_t a, b, c;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&c, APP_TIMER_TYPE_SINGLE_SHOT);
    a.raise_in_handler = _isr_start_timer;
    _isr_timer = &b;

    _start(&a, 100u);
    _sim_run_until(1000u);
    _start(&c, 1000u);
    _sim_run_until(5000u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, c.fire_count);
    TEST_ASSERT_EQUAL_UINT64(150u, b.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(2000u, c.fire_times[0]);
}


// As above, but the new timer replaces another active timer as the next one to expire
void test_start_from_pending_interrupt_new_head_timer(void)
{
    _init();
    test_timer_t a, b, c;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&c, APP_TIMER_TYPE_SINGLE_SHOT);
    a.raise_in_handler = _isr_start_timer;
    _isr_timer = &b;

    _start(&a, 100u);
    _start(&c, 10000u);
    _sim_run_until(20000u);

    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, c.fire_count);
    TEST_ASSERT_EQUAL_UINT64(150u, b.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(10000u, c.fire_times[0]);
}


// As above, but the interrupt stops the last active timer, which must stop the counter
void test_stop_from_pending_interrupt(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    a.raise_in_handler = _isr_stop_timer;
    _isr_timer = &b;

    _start(&a, 100u);
    _start(&b, 10000u);
    _sim_run_until(200u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_FALSE(_sim.running);

    _sim_run_until(20000u);
    TEST_ASSERT_EQUAL_UINT32(0u, b.fire_count);
}


/* Start timer a with the given period, but with an interrupt that starts it first (with a period
 * of 50) part-way through the app_timer_start call, while timer b is already active. The
 * interrupt's app_timer_start call wins, and the other one must have no effect; in particular, it
 * must not insert the timer into the active list a second time, which would corrupt the list. */
static void _check_start_interrupted_by_start(app_timer_period_t a_period, app_timer_period_t b_period)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _isr_timer = &a;

    _start(&b, b_period);
    _sim.convert_isr = _isr_start_timer;
    _start(&a, a_period);

    TEST_ASSERT_NULL_MESSAGE(_sim.convert_isr, "simulated interrupt did not run");
    TEST_ASSERT_TRUE(_sim.irq_enabled);

    // Each timer is linked to the other one only, in order of expiry
    app_timer_t *first = (b_period < 50u) ? &b.timer : &a.timer;
    app_timer_t *second = (b_period < 50u) ? &a.timer : &b.timer;
    TEST_ASSERT_NULL(first->previous);
    TEST_ASSERT_EQUAL_PTR(second, first->next);
    TEST_ASSERT_EQUAL_PTR(first, second->previous);
    TEST_ASSERT_NULL(second->next);

#ifdef APP_TIMER_STATS_ENABLE
    app_timer_stats_t stats;
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(2u, stats.num_timers);
#endif // APP_TIMER_STATS_ENABLE

    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(50u, a.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(b_period, b.fire_times[0]);
}


// Inserting a again would put it before b as well as after it, making the list a ring
void test_start_interrupted_by_start_shorter_period(void)
{
    _check_start_interrupted_by_start(20u, 30u);
}


// Inserting a again would move it from before b to after it, dropping b from the list
void test_start_interrupted_by_start_longer_period(void)
{
    _check_start_interrupted_by_start(100u, 60u);
}


// Inserting a again would link it to itself
void test_start_interrupted_by_start_same_period(void)
{
    _check_start_interrupted_by_start(50u, 60u);
}


// Time at which a 32-bit running count wraps around to 0, if timers have been active since time 0
#define RUNNING_COUNT_WRAP (0x100000000ull)

// Longest period that fits in a 32-bit running count (see MAX_TOTAL_COUNTS in app_timer.c)
#define MAX_PERIOD_32 (0xFFFFFFFFu - (0xFFFFFFFFu / 32u))


/* Keep a repeating timer active from time 0, so that the running count isn't reset, until 't'.
 * It next expires at 5000000000, which is after the running count wraps. */
static void _run_with_active_timer_until(test_timer_t *keepalive, uint64_t t)
{
    _create(keepalive, APP_TIMER_TYPE_REPEATING);
    _start(keepalive, 1000000000u);
    _sim_run_until(t);
    TEST_ASSERT_EQUAL_UINT32(4u, keepalive->fire_count);
}


// A repeating timer keeps firing on time when the running count wraps around to 0 (twice)
void test_running_count_wrap_repeating(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_REPEATING);

    _start(&a, 100000000u);
    _sim_run_until(10000000000ull);
    _stop(&a);

    TEST_ASSERT_EQUAL_UINT32(100u, a.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
        TEST_ASSERT_EQUAL_UINT64((i + 1u) * 100000000ull, a.fire_times[i]);
    }
}


// Timers that expire before, at and after the wrap are kept in order, and fire on time
void test_running_count_wrap_multiple_timers(void)
{
    _init();
    test_timer_t keepalive, before, at, after, late_start;
    _run_with_active_timer_until(&keepalive, RUNNING_COUNT_WRAP - 100u);
    _create(&before, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&at, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&after, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&late_start, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&after, 300u);
    _start(&before, 50u);
    _start(&at, 100u);
    _sim_run_until(RUNNING_COUNT_WRAP + 10u);
    _start(&late_start, 20u);  // Started after the wrap, expires before a timer started before it
    _sim_run_until(5000000000ull);

    TEST_ASSERT_EQUAL_UINT32(1u, before.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, at.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, late_start.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, after.fire_count);
    TEST_ASSERT_EQUAL_UINT32(5u, keepalive.fire_count);
    TEST_ASSERT_EQUAL_UINT64(RUNNING_COUNT_WRAP - 50u, before.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(RUNNING_COUNT_WRAP, at.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(RUNNING_COUNT_WRAP + 30u, late_start.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(RUNNING_COUNT_WRAP + 200u, after.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(5000000000ull, keepalive.fire_times[4]);
}


/* The running count wraps while a slow handler is running. A timer that became overdue in the
 * meantime fires straight away, and one started by the handler, after the wrap, fires on time */
void test_running_count_wrap_during_handler(void)
{
    _init();
    test_timer_t keepalive, slow, overdue, started;
    _run_with_active_timer_until(&keepalive, RUNNING_COUNT_WRAP - 100u);
    _create(&slow, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&overdue, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&started, APP_TIMER_TYPE_SINGLE_SHOT);
    slow.handler_cost = 10u;
    slow.start_in_handler = &started.timer;

    _start(&slow, 95u);
    _start(&overdue, 98u);
    _sim_run_until(5000000000ull);

    TEST_ASSERT_EQUAL_UINT32(1u, slow.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, overdue.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, started.fire_count);
    TEST_ASSERT_EQUAL_UINT32(5u, keepalive.fire_count);
    TEST_ASSERT_EQUAL_UINT64(RUNNING_COUNT_WRAP - 5u, slow.fire_times[0]);
    // Handler finishes at +5, then the counter is configured for 1 tick
    TEST_ASSERT_EQUAL_UINT64(RUNNING_COUNT_WRAP + 6u, overdue.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(RUNNING_COUNT_WRAP + 55u, started.fire_times[0]);
}


// The longest period fires on time, even if the running count wraps before it expires
void test_running_count_wrap_longest_period(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&a, 1000000000u);
    _sim_run_until(999999000u);
    _start(&b, MAX_PERIOD_32);
    _sim_run_until(6000000000ull);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(1000000000u, a.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(999999000ull + MAX_PERIOD_32, b.fire_times[0]);
}


// A period that is too long for app_timer_running_count_t is rejected, and the timer isn't started
void test_period_too_long(void)
{
    _init();
    test_timer_t a;
    bool active = true;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);

    app_timer_running_count_t max = (app_timer_running_count_t) -1;
    app_timer_period_t too_long = (app_timer_period_t) ((max - (max / 32u)) + 1u);

    TEST_ASSERT_EQUAL(APP_TIMER_INVALID_PARAM, app_timer_start(&a.timer, too_long, &a));
    TEST_ASSERT_EQUAL(APP_TIMER_INVALID_PARAM, app_timer_start(&a.timer, (app_timer_period_t) max, &a));
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_is_active(&a.timer, &active));
    TEST_ASSERT_FALSE(active);
    TEST_ASSERT_FALSE(_sim.running);
    TEST_ASSERT_TRUE(_sim.irq_enabled);

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_start(&a.timer, too_long - 1u, &a));
    _stop(&a);
}


/* A period shorter than one count, which units_to_timer_counts converts to 0, is rounded up to
 * 1 count (_hw_set_timer_period_counts checks that the counter is never configured for 0) */
void test_period_shorter_than_one_count_single_shot(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _sim.units_per_count = 10u;

    _start(&a, 9u);     // Only active timer
    _sim_run_until(100u);
    _start(&b, 1000u);
    _sim_run_until(150u);
    _start(&a, 9u);     // Replaces b as the head timer
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(2u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(1u, a.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(151u, a.fire_times[1]);
    TEST_ASSERT_EQUAL_UINT64(200u, b.fire_times[0]);
}


// As above, but for a repeating timer, which must fire once per count, and not forever
void test_period_shorter_than_one_count_repeating(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _sim.units_per_count = 10u;

    _start(&a, 9u);
    _sim_run_until(20u);
    _stop(&a);
    _sim_run_until(100u);

    TEST_ASSERT_EQUAL_UINT32(20u, a.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
        TEST_ASSERT_EQUAL_UINT64(i + 1u, a.fire_times[i]);
    }
}


/* A repeating timer that is often late, because another timer's handler is running when it is due,
 * doesn't drift; the lateness of one expiry must not affect the ones after it */
void test_repeating_no_drift_when_overdue(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _create(&b, APP_TIMER_TYPE_REPEATING);
    a.handler_cost = 10u;

    _start(&a, 100u);
    _start(&b, 105u);
    _sim_run_until(10550u);

    TEST_ASSERT_EQUAL_UINT32(105u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(100u, b.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
        TEST_ASSERT_EQUAL_UINT64((i + 1u) * 100u, a.fire_times[i]);
    }
    for (uint32_t i = 0u; i < b.fire_count; i++)
    {
        // At most a's handler runtime late, plus the 1 tick that the counter is configured for
        uint64_t expected = (i + 1u) * 105u;
        TEST_ASSERT_TRUE_MESSAGE(b.fire_times[i] >= expected, "timer expired early");
        TEST_ASSERT_TRUE_MESSAGE(b.fire_times[i] <= (expected + 11u), "timer drifted");
    }
}


/* If a repeating timer misses several periods, its handler runs once, as soon as possible, and
 * then it continues on its original schedule */
void test_repeating_skips_missed_periods(void)
{
    _init();
    test_timer_t slow, a, b;
    _create(&slow, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    slow.handler_cost = 350u;

    _start(&slow, 50u);
    _start(&a, 100u);
    _start(&b, 550u);
    _sim_run_until(750u);
    _stop(&a);

    // Handler finishes at 400, then the counter is configured for 1 tick
    TEST_ASSERT_EQUAL_UINT32(4u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT64(401u, a.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(500u, a.fire_times[1]);
    TEST_ASSERT_EQUAL_UINT64(600u, a.fire_times[2]);
    TEST_ASSERT_EQUAL_UINT64(700u, a.fire_times[3]);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(550u, b.fire_times[0]);
}


// A repeating timer is active until it is stopped, including while its own handler is running
void test_repeating_is_active_in_own_handler(void)
{
    _init();
    test_timer_t a;
    bool active = false;
    _create(&a, APP_TIMER_TYPE_REPEATING);

    _start(&a, 100u);
    _sim_run_until(250u);

    TEST_ASSERT_EQUAL_UINT32(2u, a.fire_count);
    TEST_ASSERT_TRUE(a.active_in_handler[0]);
    TEST_ASSERT_TRUE(a.active_in_handler[1]);
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_is_active(&a.timer, &active));
    TEST_ASSERT_TRUE(active);

    // Stopped by its own handler
    a.stop_in_handler = true;
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(3u, a.fire_count);
    TEST_ASSERT_TRUE(a.active_in_handler[2]);
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_is_active(&a.timer, &active));
    TEST_ASSERT_FALSE(active);
}


// A single-shot timer is not active once it has expired, including while its own handler is running
void test_single_shot_not_active_in_own_handler(void)
{
    _init();
    test_timer_t a;
    bool active = true;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&a, 100u);
    _sim_run_until(250u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_FALSE(a.active_in_handler[0]);
    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_is_active(&a.timer, &active));
    TEST_ASSERT_FALSE(active);
}


// Interrupts are enabled in timer handlers only with APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
void test_interrupts_in_handler(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_REPEATING);

    _start(&a, 100u);
    _sim_run_until(300u);
    _stop(&a);

    TEST_ASSERT_EQUAL_UINT32(3u, a.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
#ifdef APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
        TEST_ASSERT_TRUE(a.irq_enabled_in_handler[i]);
#else
        TEST_ASSERT_FALSE(a.irq_enabled_in_handler[i]);
#endif // APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
    }

    // Interrupts are always left enabled when app_timer_target_count_reached returns
    TEST_ASSERT_TRUE(_sim.irq_enabled);
}


// ---------------------------------------------------------------------------------------------
// Tests for specific build options


#if !defined(APP_TIMER_FREERUNNING_COUNTER) && !defined(APP_TIMER_CONTINUOUS_COUNTER)
/* The interrupt latency is not measured by these builds, so timers may expire late by up to that
 * much, but the whole period that elapsed before it must not be lost */
#define PENDING_LATENCY (10u)

static void _check_fired_once(test_timer_t *t, uint64_t due)
{
    TEST_ASSERT_EQUAL_UINT32(1u, t->fire_count);
    TEST_ASSERT_TRUE_MESSAGE(t->fire_times[0] >= due, "timer expired early");
    TEST_ASSERT_TRUE_MESSAGE(t->fire_times[0] <= (due + PENDING_LATENCY), "timer expired late");
}


// Start a timer of 50000 counts, and return when it is due, but its interrupt is still pending
static void _run_until_pending(test_timer_t *t)
{
    _create(t, APP_TIMER_TYPE_SINGLE_SHOT);
    _sim.latency = PENDING_LATENCY;
    _start(t, 50000u);
    _sim_run_until(50003u);
    TEST_ASSERT_TRUE(_sim.pending);
    TEST_ASSERT_EQUAL_UINT32(0u, t->fire_count);
}


// A short timer started while an expiry is pending doesn't make the timer that is due late
void test_short_timer_started_while_pending(void)
{
    _init();
    test_timer_t a, b;
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _run_until_pending(&a);

    _start(&b, 50u);
    _sim.latency = 0u;
    _sim_run_until(300000u);

    _check_fired_once(&a, 50000u);
    _check_fired_once(&b, 50050u);
}


// A long timer started while an expiry is pending doesn't expire early
void test_long_timer_started_while_pending(void)
{
    _init();
    test_timer_t a, b;
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _run_until_pending(&a);

    _start(&b, 60000u);
    _sim.latency = 0u;
    _sim_run_until(300000u);

    _check_fired_once(&a, 50000u);
    _check_fired_once(&b, 110000u);
}


// Stopping the timer that is due, while its expiry is pending, doesn't make the next one late
void test_head_timer_stopped_while_pending(void)
{
    _init();
    test_timer_t a, b;
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _start(&b, 60000u);
    _run_until_pending(&a);

    _stop(&a);
    _sim.latency = 0u;
    _sim_run_until(300000u);

    TEST_ASSERT_EQUAL_UINT32(0u, a.fire_count);
    _check_fired_once(&b, 60000u);
}


// Periods of max_count work with a pending expiry (the counter value can't go past max_count)
void test_long_period_started_while_pending(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _sim.latency = PENDING_LATENCY;

    _start(&a, 200000u);
    _sim_run_until(SIM_MAX_COUNT + 3u);
    TEST_ASSERT_TRUE(_sim.pending);
    _start(&b, 50u);
    _sim.latency = 0u;
    _sim_run_until(300000u);

    _check_fired_once(&b, SIM_MAX_COUNT + 50u);
    _check_fired_once(&a, 200000u);
}
#endif // !APP_TIMER_FREERUNNING_COUNTER && !APP_TIMER_CONTINUOUS_COUNTER


#if defined(APP_TIMER_FREERUNNING_COUNTER) || defined(APP_TIMER_CONTINUOUS_COUNTER)
/* Interrupt latency (time between the target count and the ISR running) makes each expiry
 * late, but is counted, so it doesn't make the following expiries any later */
void test_freerunning_latency_not_lost(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _sim.latency = 5u;

    _start(&a, 100u);
    _sim_run_until(1050u);
    _stop(&a);

    TEST_ASSERT_EQUAL_UINT32(10u, a.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
        TEST_ASSERT_EQUAL_UINT64(((i + 1u) * 100u) + 5u, a.fire_times[i]);
    }
}


/* A timer longer than max_count doesn't lose whole turns of the counter when each expiry is
 * handled late, whether by a single count or by almost half a turn */
void test_freerunning_long_period_with_latency(void)
{
    static const uint64_t latencies[] = {1u, 2u, 100u, 30000u};

    _init();

    for (uint32_t i = 0u; i < (sizeof(latencies) / sizeof(latencies[0])); i++)
    {
        setUp();
        test_timer_t a;
        _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
        _sim.latency = latencies[i];

        _start(&a, 200000u);
        _sim_run_until(400000u);

        TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
        TEST_ASSERT_EQUAL_UINT64(200000u + latencies[i], a.fire_times[0]);
    }
}


/* A repeating timer with a period of (or just under) max_count, so that the latency takes it
 * past a whole turn of the counter, still expires every period */
void test_freerunning_period_near_max_count_with_latency(void)
{
    static const app_timer_period_t periods[] = {SIM_MAX_COUNT - 5u, SIM_MAX_COUNT, SIM_MAX_COUNT + 1u};

    _init();

    for (uint32_t i = 0u; i < (sizeof(periods) / sizeof(periods[0])); i++)
    {
        setUp();
        test_timer_t a;
        _create(&a, APP_TIMER_TYPE_REPEATING);
        _sim.latency = 10u;

        _start(&a, periods[i]);
        _sim_run_until((((uint64_t) periods[i]) * 5u) + 100u);
        _stop(&a);

        TEST_ASSERT_EQUAL_UINT32(5u, a.fire_count);
        for (uint32_t j = 0u; j < a.fire_count; j++)
        {
            TEST_ASSERT_EQUAL_UINT64((((uint64_t) periods[i]) * (j + 1u)) + 10u, a.fire_times[j]);
        }
    }
}


static test_timer_t *_isr_other_timer = NULL;

static void _isr_stop_and_start_timer(void)
{
    _stop(_isr_other_timer);
    _start(_isr_timer, 50u);
}


/* A higher-priority interrupt stops the timer that is due, after the timer ISR was entered. The
 * new period that this sets has not elapsed, so the next timer must not expire yet. */
void test_freerunning_head_stopped_at_isr_entry(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _isr_timer = &a;
    _sim.entry_isr = _isr_stop_timer;

    _start(&a, 100u);
    _start(&b, 300u);
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(0u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(300u, b.fire_times[0]);
}


// As above, but the only timer is stopped, and another one started (so the counter is restarted)
void test_freerunning_only_timer_replaced_at_isr_entry(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _isr_other_timer = &a;
    _isr_timer = &b;
    _sim.entry_isr = _isr_stop_and_start_timer;

    _start(&a, 100u);
    _sim_run_until(1000u);

    TEST_ASSERT_EQUAL_UINT32(0u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(150u, b.fire_times[0]);
}


// As above, but a new head timer is started when part of a long period has elapsed
void test_freerunning_new_head_started_at_isr_entry(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _isr_timer = &b;
    _sim.entry_isr = _isr_start_timer;

    _start(&a, 200000u);
    _sim_run_until(300000u);

    // Counter is configured for at most half a turn at a time
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64((SIM_MAX_COUNT_P1 / 2u) + 50u, b.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT64(200000u, a.fire_times[0]);
}
#endif // APP_TIMER_FREERUNNING_COUNTER || APP_TIMER_CONTINUOUS_COUNTER


#if defined(APP_TIMER_RECONFIG_WITHOUT_STOPPING) || defined(APP_TIMER_CONTINUOUS_COUNTER)
// The counter is only stopped when there are no more active timers
void test_reconfig_without_stopping(void)
{
    _init();
    test_timer_t a, b, c;
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&c, APP_TIMER_TYPE_SINGLE_SHOT);
    _sim.stop_calls = 0u;

    _start(&a, 100u);
    _start(&b, 1000u);
    _sim_run_until(150u);
    _start(&c, 10u);    // New head timer
    _sim_run_until(170u);
    _stop(&a);          // Stop head timer, b becomes head
    _sim_run_until(500u);

    TEST_ASSERT_EQUAL_UINT32(0u, _sim.stop_calls);

    _sim_run_until(2000u);  // b expires, no more active timers

    TEST_ASSERT_EQUAL_UINT32(1u, _sim.stop_calls);
    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT32(1u, c.fire_count);
    TEST_ASSERT_EQUAL_UINT64(160u, c.fire_times[0]);
    TEST_ASSERT_EQUAL_UINT64(1000u, b.fire_times[0]);
}
#endif // APP_TIMER_RECONFIG_WITHOUT_STOPPING || APP_TIMER_CONTINUOUS_COUNTER


#ifdef APP_TIMER_CONTINUOUS_COUNTER
/* Time spent inside app_timer (here, 1 tick per counter read) can make an expiry late, but
 * never early, and the lateness doesn't add up: a repeating timer doesn't drift, however many
 * times the counter is re-configured for other timers */
void test_continuous_counter_no_drift(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _sim.read_cost = 1u;

    _start(&a, 100u);

    for (uint64_t i = 0u; i < 100u; i++)
    {
        // Start b from main context, so that it replaces a as the head timer
        _sim_run_until((i * 100u) + 50u);
        _start(&b, 20u);
    }

    _sim_run_until(10050u);
    _stop(&a);

    TEST_ASSERT_EQUAL_UINT32(100u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT32(100u, b.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
        uint64_t expected = (i + 1u) * 100u;
        TEST_ASSERT_TRUE_MESSAGE(a.fire_times[i] >= expected, "timer expired early");
        TEST_ASSERT_TRUE_MESSAGE(a.fire_times[i] <= (expected + 2u), "timer drifted");
    }
}


/* Time passing between app_timer reading the counter and setting the new period (here, 1 tick
 * per counter read) doesn't lose whole turns of the counter, even with no interrupt latency */
void test_continuous_counter_long_period_with_read_cost(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _sim.read_cost = 1u;

    _start(&a, 200000u);
    _sim_run_until(400000u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_TRUE_MESSAGE(a.fire_times[0] >= 200000u, "timer expired early");
    TEST_ASSERT_TRUE_MESSAGE(a.fire_times[0] <= 200002u, "timer expired late");
}


// The counter wraps from max_count to 0 many times while a long timer is running
void test_continuous_counter_wraps(void)
{
    _init();
    test_timer_t a, b;
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);

    // Start the counter part-way through its range, so the first period wraps
    _sim.count = SIM_MAX_COUNT - 10u;

    _start(&a, 50000u);
    _start(&b, 1000000u);
    _sim_run_until(1000000u);
    _stop(&a);

    TEST_ASSERT_EQUAL_UINT32(20u, a.fire_count);
    for (uint32_t i = 0u; i < a.fire_count; i++)
    {
        TEST_ASSERT_EQUAL_UINT64((i + 1u) * 50000u, a.fire_times[i]);
    }

    TEST_ASSERT_EQUAL_UINT32(1u, b.fire_count);
    TEST_ASSERT_EQUAL_UINT64(1000000u, b.fire_times[0]);
}
#endif // APP_TIMER_CONTINUOUS_COUNTER


#if defined(APP_TIMER_RUNNING_COUNT_UINT64) && defined(APP_TIMER_PERIOD_UINT64)
// Periods and running counts beyond 32 bits work with the 64-bit datatypes
void test_period_longer_than_32_bits(void)
{
    _init();
    test_timer_t a;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&a, 5000000000ull);
    _sim_run_until(6000000000ull);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_EQUAL_UINT64(5000000000ull, a.fire_times[0]);
}
#endif // APP_TIMER_RUNNING_COUNT_UINT64 && APP_TIMER_PERIOD_UINT64


#ifdef APP_TIMER_STATS_ENABLE
// app_timer_stats returns an error before app_timer_init (must run before any other test)
void test_stats_not_initialized(void)
{
    app_timer_stats_t stats;
    TEST_ASSERT_EQUAL(APP_TIMER_INVALID_STATE, app_timer_stats(&stats));
}


void test_stats_null_param(void)
{
    _init();
    TEST_ASSERT_EQUAL(APP_TIMER_NULL_PARAM, app_timer_stats(NULL));
}


/* An interrupt that arrives while app_timer_stats is collecting the stats has to wait until it is
 * done, so all the values are from before the interrupt */
void test_stats_interrupted(void)
{
    _init();
    test_timer_t a, b;
    app_timer_stats_t stats;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _isr_timer = &b;

    _start(&a, 100u);
    _sim.other_isr = _isr_start_timer;

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_NULL_MESSAGE(_sim.other_isr, "interrupts were not disabled and enabled again");
    TEST_ASSERT_TRUE(_sim.irq_enabled);
    TEST_ASSERT_EQUAL_UINT32(1u, stats.num_timers);
    TEST_ASSERT_EQUAL_UINT32(1u, stats.num_timers_high_watermark);
    TEST_ASSERT_EQUAL_PTR(&a.timer, stats.next_active_timer);

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(2u, stats.num_timers);
    TEST_ASSERT_EQUAL_PTR(&b.timer, stats.next_active_timer);
}


// num_timers, num_timers_high_watermark and next_active_timer follow timers starting, expiring and stopping
void test_stats_num_timers(void)
{
    _init();
    test_timer_t a, b, c;
    app_timer_stats_t stats;
    _create(&a, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    _create(&c, APP_TIMER_TYPE_SINGLE_SHOT);

    _start(&c, 300u);
    _start(&a, 100u);
    _start(&b, 200u);

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(3u, stats.num_timers);
    TEST_ASSERT_EQUAL_UINT32(3u, stats.num_timers_high_watermark);
    TEST_ASSERT_EQUAL_PTR(&a.timer, stats.next_active_timer);
    TEST_ASSERT_FALSE(stats.inside_target_count_reached);

    _sim_run_until(150u);   // a expires

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(2u, stats.num_timers);
    TEST_ASSERT_EQUAL_PTR(&b.timer, stats.next_active_timer);

    _stop(&c);

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(1u, stats.num_timers);

    _sim_run_until(1000u);  // b expires

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(0u, stats.num_timers);
    TEST_ASSERT_EQUAL_UINT32(3u, stats.num_timers_high_watermark);
    TEST_ASSERT_NULL(stats.next_active_timer);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.num_expiry_overflows);
}


/* A timer that stops itself in its handler was already unlinked (and counted) when it expired,
 * so stopping it must not decrement num_timers again */
void test_stats_timer_stopped_in_own_handler(void)
{
    _init();
    test_timer_t a, b;
    app_timer_stats_t stats;
    _create(&a, APP_TIMER_TYPE_REPEATING);
    _create(&b, APP_TIMER_TYPE_SINGLE_SHOT);
    a.stop_in_handler = true;

    _start(&a, 100u);
    _start(&b, 1000u);
    _sim_run_until(500u);

    TEST_ASSERT_EQUAL_UINT32(1u, a.fire_count);
    TEST_ASSERT_TRUE(a.stats_in_handler.inside_target_count_reached);
    TEST_ASSERT_EQUAL_UINT32(1u, a.stats_in_handler.num_timers);

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(1u, stats.num_timers);
    TEST_ASSERT_EQUAL_PTR(&b.timer, stats.next_active_timer);

    _sim_run_until(2000u);

    TEST_ASSERT_EQUAL(APP_TIMER_OK, app_timer_stats(&stats));
    TEST_ASSERT_EQUAL_UINT32(0u, stats.num_timers);
}
#endif // APP_TIMER_STATS_ENABLE


int main(void)
{
    UNITY_BEGIN();

#ifdef APP_TIMER_STATS_ENABLE
    RUN_TEST(test_stats_not_initialized);  // Must run before app_timer_init is called
#endif // APP_TIMER_STATS_ENABLE

    RUN_TEST(test_single_shot_fires_on_time);
    RUN_TEST(test_repeating_fires_on_time);
    RUN_TEST(test_period_longer_than_max_count);
    RUN_TEST(test_multiple_timers_fire_in_order);
    RUN_TEST(test_stop_head_timer);
    RUN_TEST(test_next_timer_overdue_after_slow_handler);
    RUN_TEST(test_start_from_pending_interrupt_only_timer);
    RUN_TEST(test_start_from_pending_interrupt_new_head_timer);
    RUN_TEST(test_stop_from_pending_interrupt);
    RUN_TEST(test_start_interrupted_by_start_shorter_period);
    RUN_TEST(test_start_interrupted_by_start_longer_period);
    RUN_TEST(test_start_interrupted_by_start_same_period);
    RUN_TEST(test_running_count_wrap_repeating);
    RUN_TEST(test_running_count_wrap_multiple_timers);
    RUN_TEST(test_running_count_wrap_during_handler);
    RUN_TEST(test_running_count_wrap_longest_period);
    RUN_TEST(test_period_too_long);
    RUN_TEST(test_period_shorter_than_one_count_single_shot);
    RUN_TEST(test_period_shorter_than_one_count_repeating);
    RUN_TEST(test_repeating_no_drift_when_overdue);
    RUN_TEST(test_repeating_skips_missed_periods);
    RUN_TEST(test_repeating_is_active_in_own_handler);
    RUN_TEST(test_single_shot_not_active_in_own_handler);
    RUN_TEST(test_interrupts_in_handler);

#if !defined(APP_TIMER_FREERUNNING_COUNTER) && !defined(APP_TIMER_CONTINUOUS_COUNTER)
    RUN_TEST(test_short_timer_started_while_pending);
    RUN_TEST(test_long_timer_started_while_pending);
    RUN_TEST(test_head_timer_stopped_while_pending);
    RUN_TEST(test_long_period_started_while_pending);
#endif

#if defined(APP_TIMER_FREERUNNING_COUNTER) || defined(APP_TIMER_CONTINUOUS_COUNTER)
    RUN_TEST(test_freerunning_latency_not_lost);
    RUN_TEST(test_freerunning_long_period_with_latency);
    RUN_TEST(test_freerunning_period_near_max_count_with_latency);
    RUN_TEST(test_freerunning_head_stopped_at_isr_entry);
    RUN_TEST(test_freerunning_only_timer_replaced_at_isr_entry);
    RUN_TEST(test_freerunning_new_head_started_at_isr_entry);
#endif

#if defined(APP_TIMER_RECONFIG_WITHOUT_STOPPING) || defined(APP_TIMER_CONTINUOUS_COUNTER)
    RUN_TEST(test_reconfig_without_stopping);
#endif

#ifdef APP_TIMER_CONTINUOUS_COUNTER
    RUN_TEST(test_continuous_counter_no_drift);
    RUN_TEST(test_continuous_counter_long_period_with_read_cost);
    RUN_TEST(test_continuous_counter_wraps);
#endif

#if defined(APP_TIMER_RUNNING_COUNT_UINT64) && defined(APP_TIMER_PERIOD_UINT64)
    RUN_TEST(test_period_longer_than_32_bits);
#endif

#ifdef APP_TIMER_STATS_ENABLE
    RUN_TEST(test_stats_null_param);
    RUN_TEST(test_stats_interrupted);
    RUN_TEST(test_stats_num_timers);
    RUN_TEST(test_stats_timer_stopped_in_own_handler);
#endif

    return UNITY_END();
}
