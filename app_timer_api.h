/**
 * @file app_timer_api.h
 *
 * @author Erik K. Nyquist
 *
 * @brief Implements "application timers", allowing an arbitrary number of timed
 *        events to be driven by a single timer/counter source.
 *
 *        How to use this module;
 *
 *        1. Implement a hardware model for your specific time source, or use one of the samples
 *           in "example_hw_models" if there is an appropriate one. In this case, we'll use the
 *           arduino UNO hardware model, "arduino_app_timer.c" and "arduino_app_timer.h",
 *           for discussion's sake.
 *
 *        2. In your application code, ensure that "app_timer_init" is being called, and that
 *           a pointer to the app_timer_hw_model_t struct for your hardware model is passed in.
 *           The arduino hardware model provides a "arduino_app_timer_init" function which
 *           does exactly this.
 *
 *        3. Ensure that "app_timer.c" and "arduino_app_timer.c" (or whatever hardware model
 *           you are using, if not arduino) are compiled and linked in along with the rest of your
 *           application.
 *
 *        4. That's it. Now that "app_timer" has been initialized with a hardware model,
 *           you can use the functions from "app_timer_api.h" in your application code to
 *           create and run "app_timer_t" instances.
 */

#ifndef APP_TIMER_H
#define APP_TIMER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>


#define APP_TIMER_VERSION "v1.0.1"


/**
 * Defines the datatype used to represent the period for a timer (e.g. the
 * 'time_from_now' parameter passed to app_timer_start)
 */
 #if !defined(APP_TIMER_PERIOD_UINT32) && !defined(APP_TIMER_PERIOD_UINT64)
 #define APP_TIMER_PERIOD_UINT32
 #endif

/**
 * Defines the datatype used to represent a count value for the underlying hardware counter.
 */
#if !defined(APP_TIMER_COUNT_UINT16) && !defined(APP_TIMER_COUNT_UINT32)
#define APP_TIMER_COUNT_UINT32  // Store hardware counter value in 32 bits by default
#endif


/**
 * Defines the datatype used to represent a running counter that spans across multiple hardware counter overflows
 */
#if !defined(APP_TIMER_RUNNING_COUNT_UINT32) && !defined(APP_TIMER_RUNNING_COUNT_UINT64)
#define APP_TIMER_RUNNING_COUNT_UINT32  // Store running counter value in 32 bits by default
#endif


/**
 * Defines the datatype used to represent the interrupt status passed to 'set_interrupts_enabled'
 */
#if !defined(APP_TIMER_INT_UINT32) && !defined(APP_TIMER_INT_UINT64)
#define APP_TIMER_INT_UINT32  // Store interrupt status value in 32 bits by default
#endif


/**
 * Datatype used to represent the period for a timer (e.g. the 'time_from_now' parameter
 * passed to app_timer_start).
 *
 * For example, if you are using a hardware model that expects milliseconds for timer periods,
 * and uint32_t is used for timer periods, then the max. timer period you can pass to app_timer_start
 * is 2^32 milliseconds, or about 49 days
 */
#if defined(APP_TIMER_PERIOD_UINT32)
typedef uint32_t app_timer_period_t;
#elif defined(APP_TIMER_PERIOD_UINT64)
typedef uint64_t app_timer_period_t;
#else
#error "Timer period width is not defined"
#endif // APP_TIMER_PERIOD_*


/**
 * Datatype used to represent a count value for the underlying hardware counter.
 *
 * This should be set to an unsigned fixed-width integer type that is large enough
 * to hold the number of bits the counter has. For example, if using a 24-bit counter,
 * uint32_t would be sufficient, but not uint16_t.
 */
#if defined(APP_TIMER_COUNT_UINT16)
typedef uint16_t app_timer_count_t;
#elif defined(APP_TIMER_COUNT_UINT32)
typedef uint32_t app_timer_count_t;
#else
#error "Hardware counter width is not defined"
#endif // APP_TIMER_COUNTER_*


/**
 * Datatype used to represent a running counter that tracks total elapsed time
 * since one or more active timers have been running continuously.
 *
 * You should pick this according to the longest timer period you need, which is 31/32 of the
 * maximum value of this type, in counts. Let's say, for example, that you are using a counter
 * driven by a 32KHz clock; using uint32_t for the running counter allows timer periods of up
 * to about 36 hours, and uint64_t allows over a million years.
 *
 * This does not limit how long timers can be running for; the running counter wrapping
 * around to 0 while there are active timers is handled.
 */
#if defined(APP_TIMER_RUNNING_COUNT_UINT32)
typedef uint32_t app_timer_running_count_t;
#elif defined(APP_TIMER_RUNNING_COUNT_UINT64)
typedef uint64_t app_timer_running_count_t;
#else
#error "Running counter width is not defined"
#endif // APP_TIMER_RUNNING_COUNTER_*


/**
 * Datatype used to represent the interrupt status passed to 'set_interrupts_enabled'
 */
#if defined(APP_TIMER_INT_UINT32)
typedef uint32_t app_timer_int_status_t;
#elif defined(APP_TIMER_INT_UINT64)
typedef uint64_t app_timer_int_status_t;
#else
#error "Interrupt status type is not defined"
#endif // APP_TIMER_INT_*


/**
 * Callback for timer expiry
 */
typedef void (*app_timer_handler_t)(void *);


/**
 * Enumerates all error codes returned by timer functions
 */
typedef enum
{
    APP_TIMER_OK,                   ///< Operation successful
    APP_TIMER_NULL_PARAM,           ///< NULL pointer passed as parameter
    APP_TIMER_INVALID_PARAM,        ///< Invalid data passed as parameter
    APP_TIMER_INVALID_STATE,        ///< Operation not allowed in current state (has app_timer_init been called?)
    APP_TIMER_ERROR                 ///< Unspecified internal error
} app_timer_error_e;


/**
 * Enumerates all possible timer types
 */
typedef enum
{
    APP_TIMER_TYPE_SINGLE_SHOT,   ///< Timer expires once, no reloading
    /**
     * Continue reloading the timer on expiry, until stopped. Each expiry is due a whole number of
     * periods after the timer was started, even if previous expiries were handled late. If a timer
     * is more than a whole period late, the handler runs once, and the missed expiries are skipped.
     */
    APP_TIMER_TYPE_REPEATING,
    APP_TIMER_TYPE_COUNT
} app_timer_type_e;


/**
 * Holds all information required to track a single timer instance
 */
typedef struct _app_timer_t
{
    volatile app_timer_running_count_t start_counts;  ///< Timer counts when timer was started
    volatile app_timer_running_count_t total_counts;  ///< Total timer counts until the next expiry
    struct _app_timer_t *volatile next;               ///< Timer scheduled to expire after this one
    struct _app_timer_t *volatile previous;           ///< Timer scheduled to expire before this one
    app_timer_handler_t handler;                      ///< Handler to run on expiry
    void *context;                                    ///< Optional pointer to extra data

    /**
     * Bit flags for timer
     *
     * Bits 0-1  : timer state, one of _timer_state_e (defined in app_timer.c)
     * Bits 2-3  : timer type, one of app_timer_type_e
     * Bits 4-7  : unused
     */
    volatile uint8_t flags;
} app_timer_t;


/**
 * Defines an interface for interacting with arbitrary timer/counter hardware
 */
typedef struct
{
    /**
     * Initialize the hardware timer/counter
     *
     * @return  True if successful, otherwise false
     */
    bool (*init)(void);

    /**
     * Convert milliseconds to hardware timer/counter counts
     *
     * @param time   Time in arbitrary units
     *
     * @return  Time in hardware timer/counter counts
     */
    app_timer_running_count_t (*units_to_timer_counts)(app_timer_period_t time);

    /**
     * Read the current hardware timer/counter counts. The counter must count up from 0 to
     * #max_count, and then wrap around to 0.
     *
     * If the counter resets when it reaches the target count, then this function must add the
     * period that elapsed for as long as the interrupt is pending, so that the value doesn't go
     * back to 0 until a new period is set. Otherwise, that period is lost if a timer is started or
     * stopped in the meantime, and timers may expire early or late by that much (see "Counters
     * that reset at the target count" in README.md).
     *
     * @return  Current hardware timer/counter counts
     */
    app_timer_count_t (*read_timer_counts)(void);

    /**
     * Configure the hardware timer/counter to generate an interrupt after a specific number of counts
     *
     * By default, this function may reset the counter value. If APP_TIMER_CONTINUOUS_COUNTER is
     * defined, it must not: the counter must keep counting through this call (and through
     * #set_timer_running), and the interrupt must be generated #counts counts after this call.
     * That allows app_timer to keep track of time without losing any counts when the period is
     * changed (see "Continuous counter" in README.md).
     *
     * If an interrupt for the previous period is pending (generated, but not handled yet), this
     * function must clear it. Otherwise, #app_timer_target_count_reached will be called too soon
     * for the new period, and timers may expire early.
     *
     * @param counts  Number of counts after which a timer interrupt should be generated
     *                (this will always be >= 1 and <= #max_count)
     */
    void (*set_timer_period_counts)(app_timer_count_t counts);

    /**
     * Start/Stop the hardware counter running
     *
     * @param enabled  If true, start counting. If false, stop counting.
     */
    void (*set_timer_running)(bool enabled);

    /**
     * Enable/disable interrupts to protect access to the list of active timers
     *
     * @param enabled     If true, enable interrupts. If false, disable interrupts.
     *                    This function should disable/enable whatever interrupts are necessary
     *                    to protect access to the list of active timers, and that really depends
     *                    on your specific system setup; 'app_timer_start', 'app_timer_stop' and
     *                    'app_timer_target_count_reached' all modify the list of active timers, and if you
     *                    only ever call these functions in the same context (e.g. an ISR which is
     *                    always the same priority), then you may not need to disable any interrupts
     *                    here at all. Conversely, if you call 'app_timer_target_count_reached' in the
     *                    lowest-priority interrupt context, and 'app_timer_start'/'app_timer_stop'
     *                    in higher-priority interrupt contexts, then you might need to disable all
     *                    the higher-priority interrupts, or perhaps just all interrupts entirely.
     *
     * @param int_status  Pointer to interrupt status value. This is guaranteed to point
     *                    to the same location for both the 'enable' and 'disable' calls
     *                    for any one instance where interrupts are disabled to protect
     *                    access to the list of active timer instances. Every 'enable' call is
     *                    preceded by a 'disable' call with the same location, so you can use
     *                    this value to save the interrupt status when disabling interrupts, and
     *                    restore it when enabling them. You should do this if app_timer functions
     *                    may be called with interrupts already disabled (this includes calling
     *                    #app_timer_start, #app_timer_stop or #app_timer_stats in a timer handler),
     *                    otherwise interrupts will be enabled too early.
     */
    void (*set_interrupts_enabled)(bool enabled, app_timer_int_status_t *int_status);

    /**
     * The maximum value that the timer/counter can count up to before overflowing
     */
    app_timer_count_t max_count;
} app_timer_hw_model_t;


#ifdef APP_TIMER_STATS_ENABLE
/**
 * Holds information that can be collected about the current state of app_timer module
 */
typedef struct
{
    uint32_t num_timers;                            ///< Number of active timers currently
    uint32_t num_timers_high_watermark;             ///< Max. number of active timers seen at once
    uint32_t num_expiry_overflows;                  ///< Number of times a timer expired while handling other timers
    app_timer_t *next_active_timer;                 ///< Active timer instance that will expire next
    app_timer_running_count_t running_timer_count;  ///< Current _running_timer_count value
    bool inside_target_count_reached;               ///< True if app_timer_target_count_reached is in progress
} app_timer_stats_t;
#endif // APP_TIMER_STATS_ENABLE


/**
 * This function must be called whenever the timer/counter period set by the
 * last call to set_timer_period_counts (in the hardware model) has elapsed. For example,
 * If you are implementing an interrupt-driven app_timer layer, you probably want to
 * call this function inside the interrupt handler for expiration of the timer/counter
 * peripheral you are using.
 *
 * If that interrupt handler can be interrupted by a higher-priority one that calls #app_timer_start
 * or #app_timer_stop, then a new period may be set after the interrupt handler was entered, but
 * before it calls this function. This is handled if APP_TIMER_FREERUNNING_COUNTER or
 * APP_TIMER_CONTINUOUS_COUNTER is defined. Otherwise, it can't be detected, and may cause timers to
 * expire early, so the higher-priority interrupts must be prevented from doing that.
 */
void app_timer_target_count_reached(void);


/**
 * Initialize a timer instance. Must be called at least once before a timer can be
 * started with #app_timer_start.
 *
 * Must not be called on a timer that is active (stop it with #app_timer_stop first), except in the
 * timer's own handler. This is not checked, because a new timer instance may be uninitialized
 * memory; doing it will prevent other active timers from expiring.
 *
 * @param timer    Pointer to timer instance to initialize
 * @param handler  Handler to run on timer expiry. The handler will be called by 'app_timer_target_count_reached'.
 *                 The handler should return as quickly as possible; If the handler takes longer than
 *                 hw_model.max_count to return, then the app_timer module may fail to maintain an
 *                 accurate notion of time, which may cause future timer instances to expire at
 *                 unexpected times.
 * @param type     Type of timer to create
 *
 * @return #APP_TIMER_OK if successful
 */
app_timer_error_e app_timer_create(app_timer_t *timer, app_timer_handler_t handler, app_timer_type_e type);


/**
 * Start a timer. The timer instance provided must have already been initialized
 * by #app_timer_create, and the memory holding the timer instance must remain accessible
 * throughout the lifetime of the timer (don't put an app_timer_t on the stack). The
 * handler passed to #app_timer_create will be invoked when the timer expires.
 *
 * Calling #app_timer_start on a timer that has already been started will have no effect
 * on the timer, except in the timer's own handler, where it re-starts the timer with the new period.
 *
 * @param timer          Pointer to timer instance to start. Must have already been
 *                       initialized by #app_timer_create).
 * @param time_from_now  Timer expiration time, relative to now, in units determined by the
 *                       hardware model in use (the units_to_timer_ticks function in the hardware
 *                       model is responsible for converting this value to timer/counter ticks).
 *                       #APP_TIMER_INVALID_PARAM is returned if this is 0, or if it converts to
 *                       more than 31/32 of the maximum value of #app_timer_running_count_t.
 *                       If this is not 0, but converts to 0 counts, then 1 count is used.
 * @param context        Optional pointer to pass to handler function when it is called.
 *
 * @return #APP_TIMER_OK if successful
 */
app_timer_error_e app_timer_start(app_timer_t *timer, app_timer_period_t time_from_now, void *context);


/**
 * Stop a running timer instance.
 *
 * @param timer  Pointer to timer instance to stop.
 *
 * @return #APP_TIMER_OK if successful
 */
app_timer_error_e app_timer_stop(app_timer_t *timer);


/**
 * Checks whether a timer instance is active. This has different meanings depending
 * on the timer type;
 *
 * - APP_TIMER_TYPE_SINGLE_SHOT: The timer is active if it has been started by
 *   app_timer_start and not yet expired
 *
 * - APP_TIMER_TYPE_REPEATING: The timer is active if it has been started by
 *   app_timer_start and not yet stopped by app_timer_stop
 *
 * @param timer      Pointer to timer instance to check if active
 * @param is_active  Pointer to location to store result of active check
 *                   (true = active, false = not active)
 *
 * @return #APP_TIMER_OK if successful
 */
app_timer_error_e app_timer_is_active(app_timer_t *timer, bool *is_active);


/**
 * Initialize the app_timer module.
 *
 * @param model  Pointer to timer hardware model to use
 *
 * @return #APP_TIMER_OK if successful
 */
app_timer_error_e app_timer_init(app_timer_hw_model_t *model);


#ifdef APP_TIMER_STATS_ENABLE
/**
 * Fetch information about the current state of app_timer
 *
 * @param stats    Pointer to location to store result
 *
 * @return #APP_TIMER_OK if successful
 */
app_timer_error_e app_timer_stats(app_timer_stats_t *stats);
#endif // APP_TIMER_STATS_ENABLE

#ifdef __cplusplus
}
#endif

#endif // APP_TIMER_H
