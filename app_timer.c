/**
 * @file app_timer.c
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

#ifdef __cplusplus
extern "C" {
#endif

#include "app_timer_api.h"


/**
 * A continuous counter is also free-running, and must never be stopped just to set a new
 * period (stopping it would lose the time it is stopped for), so it implies both options.
 */
#ifdef APP_TIMER_CONTINUOUS_COUNTER
#ifndef APP_TIMER_FREERUNNING_COUNTER
#define APP_TIMER_FREERUNNING_COUNTER
#endif // APP_TIMER_FREERUNNING_COUNTER
#ifndef APP_TIMER_RECONFIG_WITHOUT_STOPPING
#define APP_TIMER_RECONFIG_WITHOUT_STOPPING
#endif // APP_TIMER_RECONFIG_WITHOUT_STOPPING
#endif // APP_TIMER_CONTINUOUS_COUNTER


/**
 * Bit mask and bit position for timer state
 */
#define FLAGS_STATE_MASK (0x3u)
#define FLAGS_STATE_POS  (0x0u)


/**
 * Bit mask and bit position for timer type
 */
#define FLAGS_TYPE_MASK (0xCu)
#define FLAGS_TYPE_POS  (0x2u)


/**
 * Largest value that app_timer_running_count_t can hold
 */
#define RUNNING_COUNT_MAX ((app_timer_running_count_t) -1)


/**
 * Longest timer period, in counts. Part of the range is kept free, so that a timer which is
 * overdue can always be told apart from one that isn't due yet (see _ticks_until_expiry).
 */
#define MAX_TOTAL_COUNTS (RUNNING_COUNT_MAX - (RUNNING_COUNT_MAX / 32u))


#ifdef APP_TIMER_STATS_ENABLE
static app_timer_stats_t _stats =
{
    .num_timers=0u,
    .num_timers_high_watermark=0u,
    .num_expiry_overflows=0u,
    .next_active_timer=NULL,
    .running_timer_count=0u,
    .inside_target_count_reached=false
};
#endif // APP_TIMER_STATS_ENABLE


/**
 * Represents a doubly-linked list of app_timer_t instances
 */
typedef struct
{
    app_timer_t *head;
    app_timer_t *tail;
} _timer_list_t;


/**
 * Represents all possible states that an app_timer_t instance can be in
 */
typedef enum
{
    TIMER_STATE_STOPPED = 0,  ///< Timer has not yet been started, or was stopped by app_timer_stop
    TIMER_STATE_EXPIRED,      ///< Timer was started and has since expired
    TIMER_STATE_ACTIVE,       ///< Timer has been started and not yet expired
} _timer_state_e;


/**
 * Keeps track of total elapsed timer counts, regardless of overflows, while there
 * are active timers
 */
static volatile app_timer_running_count_t _running_timer_count = 0u;

/**
 * The list of active timers stores all timer instances that have been started with
 * 'app_timer_start' but not yet expired.
 */
static volatile _timer_list_t _active_timers = { .head=NULL, .tail=NULL };

/**
 * The last value that was passed to set_timer_period_counts
 */
static volatile app_timer_count_t _last_timer_period = 0u;

/**
 * Hardware timer/counter value after it was last started (some timer/counters do not start counting from 0)
 */
static volatile app_timer_count_t _counts_after_last_start = 0u;

/**
 * True when app_timer_target_count_reached is executing
 */
static volatile bool _inside_target_count_reached = false;

#ifdef APP_TIMER_FREERUNNING_COUNTER
/**
 * True if the current period was set by app_timer_start or app_timer_stop, and not at the end of
 * app_timer_target_count_reached. An expiry of the previous period may already have been on its
 * way to app_timer_target_count_reached by then, so the next expiry may not be for this period.
 */
static volatile bool _expiry_may_be_stale = false;
#endif // APP_TIMER_FREERUNNING_COUNTER

/**
 * True when app_timer_init has completed successfully
 */
static bool _initialized = false;

/**
 * Pointer to the hardware model in use
 */
static app_timer_hw_model_t *_hw_model = NULL;


/**
 * Calculate number of ticks until an active timer expires. Should only be used on
 * timers that are known to be active (i.e. timers linked into the active timers list).
 *
 * The running count may wrap around to 0 while timers are active, so timestamps can't be compared
 * directly; only the difference between two timestamps is meaningful. A difference larger than the
 * timer's period means one of two things:
 *
 * - The timer is overdue, so the difference is negative, and has wrapped to just below the maximum
 * - The timer was started after 'now' (by a handler, while expired timers are being handled), so
 *   the difference is just above the period
 *
 * The values between the period and the maximum are split evenly between these two cases.
 *
 * @param now    Current timestamp in ticks
 * @param timer  Pointer to timer instance
 *
 * @return Ticks until timer should expire (will be 0 if timer should have already expired)
 */
static inline app_timer_running_count_t _ticks_until_expiry(app_timer_running_count_t now, app_timer_t *timer)
{
    app_timer_running_count_t expiry = timer->start_counts + timer->total_counts;

    app_timer_running_count_t remaining = expiry - now;

    if ((remaining > timer->total_counts) &&
        ((remaining - timer->total_counts) > ((RUNNING_COUNT_MAX - timer->total_counts) / 2u)))
    {
        // Expiry was in the past
        return 0u;
    }

    return remaining;
}


/**
 * Inserts a new timer into the doubly-linked list of active timers, ensuring that the order of the
 * list is maintained (the next timer to expire must always be the head of the list).
 *
 * @note The #start_counts and #total_counts fields of the timer must be set before calling
 *       this function. #start_counts should be set to the timestamp in counts when the current
 *       period of the timer started, and #total_counts should be set to the timer period
 *       in counts.
 *
 * @param timer Pointer to timer instance to insert
 * @param now   Current timestamp in timer counts
 */
static void _insert_active_timer(app_timer_t *timer, app_timer_running_count_t now)
{
    // Set timer state to active
    timer->flags &= ~FLAGS_STATE_MASK;
    timer->flags |= (TIMER_STATE_ACTIVE << FLAGS_STATE_POS);

#ifdef APP_TIMER_STATS_ENABLE
    _stats.num_timers += 1u;

    if (_stats.num_timers_high_watermark < _stats.num_timers)
    {
        _stats.num_timers_high_watermark = _stats.num_timers;
    }
#endif // APP_TIMER_STATS_ENABLE

    if (NULL == _active_timers.head)
    {
        // No other active timers
        _active_timers.head = timer;
        _active_timers.tail = timer;
        return;
    }

    app_timer_t *curr = _active_timers.head;
    app_timer_running_count_t ticks_until_expiry = _ticks_until_expiry(now, timer);

    /* Pending timers are maintained as a doubly-linked list, in ascending order
     * of expiry time, such that the timer set to expire next is always the head of
     * the list. In order to maintain this, we just need to walk the list and look
     * for the first timer with an expiry time *later* than that of the new timer,
     * and insert the new timer before that one. */
    while (NULL != curr)
    {
        // Timer ticks until this timer expires (0u if it should have already expired)
        if (_ticks_until_expiry(now, curr) > ticks_until_expiry)
        {
            // First timer seen that expires later than new timer, break out
            break;
        }

        curr = curr->next;
    }

    if (NULL == curr)
    {
        /* Traversed the list without finding any timers that expire later than new timer,
         * so the new timer goes at the end and becomes the new tail of the list. */
        timer->previous = _active_timers.tail;

        if (NULL != _active_timers.tail)
        {
            _active_timers.tail->next = timer;
        }

        _active_timers.tail = timer;
        timer->next = NULL;
    }
    else
    {
        // Found a timer that expires later than the new timer; insert new timer before it
        if (NULL != curr->previous)
        {
            curr->previous->next = timer;
        }

        timer->previous = curr->previous;
        timer->next = curr;
        curr->previous = timer;

        if (curr == _active_timers.head)
        {
            _active_timers.head = timer;
        }
    }
}


/**
 * Removes a timer from a doubly-linked list of timers.
 *
 * @param list   Pointer to list containing timer to be removed
 * @param timer  Pointer to timer instance to unlink
 */
static void _remove_timer_from_list(volatile _timer_list_t *list, app_timer_t *timer)
{
    if (list->head == timer)
    {
        // Removing head timer
        list->head = timer->next;
    }

    if (list->tail == timer)
    {
        // Removing tail timer
        list->tail = timer->previous;
    }

    if (NULL != timer->next)
    {
        timer->next->previous = timer->previous;
    }

    if (NULL != timer->previous)
    {
        timer->previous->next = timer->next;
    }

    timer->next = NULL;
    timer->previous = NULL;
}


/**
 * Helper function to configure the hardware timer/counter to expire after a certain
 * number of counts.
 *
 * @param total_counts   Total timer/counter counts until expiry (if this value is larger
 *                       than _hw_model.max_count, then the timer/counter will be configured
 *                       for _hw_model.max_count instead)
 */
static void _configure_timer(app_timer_running_count_t total_counts)
{
    app_timer_count_t counts_from_now = (total_counts > ((app_timer_running_count_t) _hw_model->max_count)) ?
                                       _hw_model->max_count :
                                       (app_timer_count_t) total_counts;

    _hw_model->set_timer_period_counts(counts_from_now);
    _last_timer_period = counts_from_now;
}


/**
 * Helper function to configure the hardware timer/counter for the expiry of the head active
 * timer. If the period is shortened here, app_timer_target_count_reached will find that the
 * head timer is not due yet, and configure the counter again for the remaining counts.
 *
 * With APP_TIMER_FREERUNNING_COUNTER, elapsed time is measured by comparing two counter values,
 * which can't tell a whole turn of the counter (max_count + 1 counts) from no time at all. So,
 * the period is limited to half a turn, which leaves the other half for the expiry to be handled
 * late; with a period of max_count, being a single count late would lose a whole turn.
 *
 * @param total_counts   Total timer/counter counts until expiry
 */
static void _configure_timer_for_expiry(app_timer_running_count_t total_counts)
{
#ifdef APP_TIMER_FREERUNNING_COUNTER
    app_timer_running_count_t half_turn = (((app_timer_running_count_t) _hw_model->max_count) / 2u) + 1u;

    if (total_counts > half_turn)
    {
        total_counts = half_turn;
    }

    _expiry_may_be_stale = !_inside_target_count_reached;
#endif // APP_TIMER_FREERUNNING_COUNTER

    _configure_timer(total_counts);
}


/**
 * Returns the number of hardware timer/counter ticks from one counter value to a later one.
 *
 * The counter counts from 0 to _hw_model->max_count, and then wraps around to 0, so if the
 * later value is smaller, the counter has wrapped in between. (This is computed explicitly,
 * rather than by unsigned subtraction, because the counter may wrap at a smaller value than
 * app_timer_count_t does, e.g. a 16-bit counter with a uint32_t app_timer_count_t, and because
 * a uint16_t app_timer_count_t would be promoted to signed int by the subtraction.)
 *
 * @param from  Earlier counter value
 * @param to    Later counter value
 *
 * @return Ticks elapsed from 'from' to 'to'
 */
static inline app_timer_running_count_t _counts_between(app_timer_count_t from, app_timer_count_t to)
{
    if (to >= from)
    {
        return (app_timer_running_count_t) (to - from);
    }

    // Counter wrapped from max_count back to 0
    return ((app_timer_running_count_t) (_hw_model->max_count - from)) + ((app_timer_running_count_t) to) + 1u;
}


/**
 * Returns the number of hardware timer/counter ticks elapsed since _counts_after_last_start
 * was recorded.
 */
static inline app_timer_running_count_t _counts_since_last_start(void)
{
    return _counts_between(_counts_after_last_start, _hw_model->read_timer_counts());
}


/**
 * Returns the total number of ticks elapsed since the first of the currently active
 * app_timer instances were started (Should return 0 when no app_timer instances are running)
 */
static inline app_timer_running_count_t _total_timer_counts(void)
{
    return _running_timer_count + _counts_since_last_start();
}


/**
 * Adds the ticks elapsed since _counts_after_last_start to _running_timer_count, and makes
 * the counter value just read the new _counts_after_last_start, using a single counter read
 * for both so that no ticks are lost in between.
 */
static inline void _sync_running_count(void)
{
    app_timer_count_t now = _hw_model->read_timer_counts();
    _running_timer_count += _counts_between(_counts_after_last_start, now);
    _counts_after_last_start = now;
}


/**
 * Brings _running_timer_count up to date, and configures the hardware timer/counter to
 * expire when the head active timer is due. Must only be called when the active list is
 * not empty, and the counter has been running since _counts_after_last_start was recorded.
 *
 * With APP_TIMER_CONTINUOUS_COUNTER, the counter keeps counting through set_timer_period_counts,
 * so the counter value read by _sync_running_count stays a valid reference and no time is lost.
 * Otherwise, the counter may be reset by set_timer_period_counts, so the time between reading
 * the counter and it restarting from the new reference cannot be measured, and is lost.
 *
 * @return True if the head timer was already due (hardware configured for 1 tick instead)
 */
static bool _sync_and_configure_for_head(void)
{
    _sync_running_count();

#ifndef APP_TIMER_RECONFIG_WITHOUT_STOPPING
    _hw_model->set_timer_running(false);
#endif // APP_TIMER_RECONFIG_WITHOUT_STOPPING

    app_timer_running_count_t ticks_until_expiry = _ticks_until_expiry(_running_timer_count, _active_timers.head);

    /* If the head timer should have already expired (e.g. it expired while we were handling
     * other expired timers), just configure the hardware for 1 tick (never 0), and the head
     * timer will be handled in the next app_timer_target_count_reached call (although it does
     * have the downside that the head timer will expire at least 1 tick late) */
    bool expiry_overflow = (0u == ticks_until_expiry);
    _configure_timer_for_expiry(expiry_overflow ? 1u : ticks_until_expiry);

#ifndef APP_TIMER_RECONFIG_WITHOUT_STOPPING
    _hw_model->set_timer_running(true);
#endif // APP_TIMER_RECONFIG_WITHOUT_STOPPING

#ifndef APP_TIMER_CONTINUOUS_COUNTER
    // Counter may have been reset by set_timer_period_counts, so take a new reference
    _counts_after_last_start = _hw_model->read_timer_counts();
#endif // APP_TIMER_CONTINUOUS_COUNTER

    return expiry_overflow;
}


/**
 * Moves the start time of an expired repeating timer forward to the start of its next period.
 *
 * Periods are counted from when the timer was due, not from when it was handled, so that being
 * handled late doesn't make all of the following expiries late. If the timer is so late that one
 * or more of the following expiries have also passed, then they are skipped.
 *
 * @param timer  Pointer to timer instance, must be due
 * @param now    Current timestamp in timer counts
 */
static void _start_next_period(app_timer_t *timer, app_timer_running_count_t now)
{
    app_timer_running_count_t period = timer->total_counts;
    app_timer_running_count_t due = timer->start_counts + period;
    app_timer_running_count_t late_by = now - due;

    if (late_by >= period)
    {
        due += (late_by / period) * period;
    }

    timer->start_counts = due;
}


/**
 * @see app_timer_api.h
 */
void app_timer_target_count_reached(void)
{
    /* Set flag indicating we are in the function handling an elapsed count, so
     * that any calls to app_timer_start inside handlers will know not to configure
     * the timer, since we will do that at the end of this function. This does not
     * need to be protected from interrupts. */
    _inside_target_count_reached = true;

    // Disable interrupts to update _running_timer_count and pop expired timers off the list
    app_timer_int_status_t int_status = 0u;
    _hw_model->set_interrupts_enabled(false, &int_status);

    // The tick on which the head active timer should have expired
    app_timer_running_count_t expiry_count = _running_timer_count + _last_timer_period;

    // Update _running_timer_count with ticks elapsed since last update
#ifdef APP_TIMER_FREERUNNING_COUNTER
    // Counter kept counting past the target, so this also counts the interrupt latency
    app_timer_running_count_t previous_count = _running_timer_count;
    _sync_running_count();

    /* If app_timer_start or app_timer_stop set a new period just before we got here (e.g. in a
     * higher-priority interrupt), then this expiry may be for the period before that, and the
     * new period has not elapsed yet. Go by the time that has really elapsed in that case. */
    if (_expiry_may_be_stale && ((_running_timer_count - previous_count) < _last_timer_period))
    {
        expiry_count = _running_timer_count;
    }
#else
    _running_timer_count += (app_timer_running_count_t) _last_timer_period;
#endif // APP_TIMER_FREERUNNING_COUNTER

    /* Configure the counter for the max. period, so that it can time how long it takes to
     * handle all expired timers (without expiring again in the meantime) */
#ifdef APP_TIMER_CONTINUOUS_COUNTER
    // Counter is not reset, so the counter value read above remains the reference
    _configure_timer(_hw_model->max_count);
#else
#ifndef APP_TIMER_RECONFIG_WITHOUT_STOPPING
    _hw_model->set_timer_running(false);
#endif // APP_TIMER_RECONFIG_WITHOUT_STOPPING
    _configure_timer(_hw_model->max_count);
#ifndef APP_TIMER_RECONFIG_WITHOUT_STOPPING
    _hw_model->set_timer_running(true);
#endif // APP_TIMER_RECONFIG_WITHOUT_STOPPING
    _counts_after_last_start = _hw_model->read_timer_counts();
#endif // APP_TIMER_CONTINUOUS_COUNTER

    // Remove all expired timers from the active list, and run their handlers
    while ((NULL != _active_timers.head) && (_ticks_until_expiry(expiry_count, _active_timers.head) == 0u))
    {
        app_timer_t *curr = _active_timers.head;

        // Unlink timer from active list
        _remove_timer_from_list(&_active_timers, curr);

#ifdef APP_TIMER_STATS_ENABLE
        _stats.num_timers -= 1u;
#endif // APP_TIMER_STATS_ENABLE

        // Clear state bits, set timer state to expired
        curr->flags &= ~FLAGS_STATE_MASK;
        curr->flags |= (TIMER_STATE_EXPIRED << FLAGS_STATE_POS);

        // Run the handler
        if (NULL != curr->handler)
        {
#ifdef APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
            _hw_model->set_interrupts_enabled(true, &int_status);
#endif // APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER

            curr->handler(curr->context);

#ifdef APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
            _hw_model->set_interrupts_enabled(false, &int_status);
#endif // APP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER

        }

        // Extract timer type from flags var
        app_timer_type_e type = (app_timer_type_e) ((curr->flags & FLAGS_TYPE_MASK) >> FLAGS_TYPE_POS);

        // Extract timer state from flags var
        _timer_state_e state = (_timer_state_e) ((curr->flags & FLAGS_STATE_MASK) >> FLAGS_STATE_POS);

        if ((APP_TIMER_TYPE_REPEATING == type) && (TIMER_STATE_EXPIRED == state))
        {
            /* Timer is repeating, and was not-restarted or stopped by the handler,
             * so must be re-inserted with a new start time. */
            _start_next_period(curr, expiry_count);
            _insert_active_timer(curr, expiry_count);
        }
    }

    if (NULL == _active_timers.head)
    {
        // No more active timers, stop the counter
        _running_timer_count = 0u;
        _hw_model->set_timer_running(false);
    }
    else
    {
        /* Update running timer count with time taken to run expired handlers, and
         * configure timer for the next expiration */
        bool expiry_overflow = _sync_and_configure_for_head();

#ifdef APP_TIMER_STATS_ENABLE
        _stats.num_expiry_overflows += (uint32_t) expiry_overflow;
#else
        (void) expiry_overflow;
#endif // APP_TIMER_STATS_ENABLE
    }

    /* Must be cleared before enabling interrupts; a pending interrupt may run as soon as they
     * are enabled, and if it calls app_timer_start or app_timer_stop, then they must configure
     * the counter themselves, since we have already finished doing that here. */
    _inside_target_count_reached = false;

    _hw_model->set_interrupts_enabled(true, &int_status);
}


/**
 * @see app_timer_api.h
 */
app_timer_error_e app_timer_create(app_timer_t *timer, app_timer_handler_t handler, app_timer_type_e type)
{
    if (!_initialized)
    {
        return APP_TIMER_INVALID_STATE;
    }

    if (NULL == timer)
    {
        return APP_TIMER_NULL_PARAM;
    }

    if (APP_TIMER_TYPE_COUNT <= type)
    {
        return APP_TIMER_INVALID_PARAM;
    }

    timer->handler = handler;
    timer->start_counts = 0u;
    timer->total_counts = 0u;
    timer->next = NULL;
    timer->previous = NULL;

    /* Set timer type. Other flags should be 0 by default */
    timer->flags = ((((uint8_t) type) << FLAGS_TYPE_POS) & FLAGS_TYPE_MASK);

    return APP_TIMER_OK;
}


/**
 * @see app_timer_api.h
 */
app_timer_error_e app_timer_start(app_timer_t *timer, app_timer_period_t time_from_now, void *context)
{
    if (!_initialized)
    {
        return APP_TIMER_INVALID_STATE;
    }

    if (NULL == timer)
    {
        return APP_TIMER_NULL_PARAM;
    }

    if (0u == time_from_now)
    {
        return APP_TIMER_INVALID_PARAM;
    }

    app_timer_running_count_t total_counts = _hw_model->units_to_timer_counts(time_from_now);

    if (total_counts > MAX_TOTAL_COUNTS)
    {
        return APP_TIMER_INVALID_PARAM;
    }

    /* The period may be shorter than a single count, but must not be 0 counts; the hardware can't
     * be configured for that, and a repeating timer would always be due again immediately */
    if (0u == total_counts)
    {
        total_counts = 1u;
    }

    /* Disable interrupts, don't want another app_timer function being called from ISR
     * context to interrupt modification of the list of active timers */
    app_timer_int_status_t int_status = 0u;
    _hw_model->set_interrupts_enabled(false, &int_status);

    /* Read timer state. Must be done with interrupts disabled, otherwise an interrupt could
     * start this timer after we read it, and it would be inserted into the list twice */
    _timer_state_e state = (_timer_state_e) ((timer->flags & FLAGS_STATE_MASK) >> FLAGS_STATE_POS);

    if (TIMER_STATE_ACTIVE == state)
    {
        // Timer is already active
        _hw_model->set_interrupts_enabled(true, &int_status);
        return APP_TIMER_OK;
    }

    timer->context = context;
    timer->total_counts = total_counts;

    // Were any timers running before this one?
    bool only_timer = (NULL == _active_timers.head);

    /* timer->start_counts must be set before calling _insert_active_timer; the expiry
     * time of the timer must be known in order to position the new timer correctly
     * within the list */
    if (only_timer && !_inside_target_count_reached)
    {
        /* No other timers are running, and we're not being called from
         * app_timer_target_count_reached, so start_counts should be 0. */
        timer->start_counts = 0u;
    }
    else
    {
        /* Other timers are already running, or we are being called from
         * app_timer_target_count_reached. Calculate timestamp for start_counts based on
         * the current hardware timer/counter value. */
        timer->start_counts = _total_timer_counts();
    }

    // Insert timer into list
    _insert_active_timer(timer, timer->start_counts);

    /* If this is the new head of the list, we need to re-configure the hardware timer/counter */
    if ((timer == _active_timers.head) && !_inside_target_count_reached)
    {
        if (!only_timer)
        {
            /* We've replaced another timer as the head timer; update _running_timer_count
             * with the ticks that have elapsed for the previous head timer, and re-configure
             * the counter for the new head timer */
            (void) _sync_and_configure_for_head();
        }
        else
        {
            // Only active timer; the counter is not running, so start it
#if defined(APP_TIMER_CONTINUOUS_COUNTER)
            /* Start the counter and take the reference count *before* setting the period, so
             * that the time taken to set it can only make the timer expire late, never early */
            _hw_model->set_timer_running(true);
            _counts_after_last_start = _hw_model->read_timer_counts();
            _configure_timer_for_expiry(timer->total_counts);
#elif defined(APP_TIMER_RECONFIG_WITHOUT_STOPPING)
            _configure_timer_for_expiry(timer->total_counts);
            _hw_model->set_timer_running(true);
            _counts_after_last_start = _hw_model->read_timer_counts();
#else
            _hw_model->set_timer_running(false);
            _configure_timer_for_expiry(timer->total_counts);
            _hw_model->set_timer_running(true);
            _counts_after_last_start = _hw_model->read_timer_counts();
#endif // APP_TIMER_CONTINUOUS_COUNTER
        }
    }

    _hw_model->set_interrupts_enabled(true, &int_status);

    return APP_TIMER_OK;
}


/**
 * @see app_timer_api.h
 */
app_timer_error_e app_timer_stop(app_timer_t *timer)
{
    if (!_initialized)
    {
        return APP_TIMER_INVALID_STATE;
    }

    if (NULL == timer)
    {
        return APP_TIMER_NULL_PARAM;
    }

    /* Disable interrupts, don't want another app_timer function being called from ISR
     * context to interrupt modification of the list of active timers */
    app_timer_int_status_t int_status = 0u;
    _hw_model->set_interrupts_enabled(false, &int_status);

    // Read timer state
    _timer_state_e state = (_timer_state_e) ((timer->flags & FLAGS_STATE_MASK) >> FLAGS_STATE_POS);

    if ((TIMER_STATE_ACTIVE == state) || (TIMER_STATE_EXPIRED == state))
    {
        // Remove from active timers list
        bool head_removed  = (_active_timers.head == timer);
        _remove_timer_from_list(&_active_timers, timer);

#ifdef APP_TIMER_STATS_ENABLE
        /* Expired timers were already unlinked (and counted) by
         * app_timer_target_count_reached, so only count active timers here */
        if (TIMER_STATE_ACTIVE == state)
        {
            _stats.num_timers -= 1u;
        }
#endif // APP_TIMER_STATS_ENABLE

        // Clear state bits to set timer state to stopped
        timer->flags &= ~FLAGS_STATE_MASK;

        // Don't want to touch the hardware if called from app_timer_target_count_reached
        if (!_inside_target_count_reached)
        {
            if (NULL == _active_timers.head)
            {
                // If this was the only active timer, stop the counter
                _hw_model->set_timer_running(false);
                _running_timer_count = 0u;
            }
            else if (head_removed)
            {
                /* Head timer removed, and there are more active timers. Need to update
                 * _running_timer_count and re-configure counter (unless we're being called
                 * from inside app_timer_target_count_reached, which will re-config the counter
                 * as needed when it finishes). If the new head timer should have already
                 * expired, the counter is configured for 1 tick (never 0). */
                (void) _sync_and_configure_for_head();
            }
            else
            {
                ; // Nothing to do if removed timer wasn't the head, or if inside target_count_reached
            }
        }
    }

    _hw_model->set_interrupts_enabled(true, &int_status);
    return APP_TIMER_OK;
}


/**
 * @see app_timer_api.h
 */
app_timer_error_e app_timer_is_active(app_timer_t *timer, bool *is_active)
{
    if (!_initialized)
    {
        // Not initialized
        return APP_TIMER_INVALID_STATE;
    }

    if ((NULL == timer) || (NULL == is_active))
    {
        return APP_TIMER_NULL_PARAM;
    }

    // Read flags only once, so that timer state and type are consistent if an interrupt changes them
    uint8_t flags = timer->flags;
    _timer_state_e state = (_timer_state_e) ((flags & FLAGS_STATE_MASK) >> FLAGS_STATE_POS);
    app_timer_type_e type = (app_timer_type_e) ((flags & FLAGS_TYPE_MASK) >> FLAGS_TYPE_POS);

    /* A repeating timer is only in the expired state while its own handler is running, and
     * will be re-started after that unless the handler stops it, so it is still active */
    *is_active = (TIMER_STATE_ACTIVE == state) ||
                 ((TIMER_STATE_EXPIRED == state) && (APP_TIMER_TYPE_REPEATING == type));

    return APP_TIMER_OK;
}


#ifdef APP_TIMER_STATS_ENABLE
/**
 * @see app_timer_api.h
 */
app_timer_error_e app_timer_stats(app_timer_stats_t *stats)
{
    if (!_initialized)
    {
        // Not initialized
        return APP_TIMER_INVALID_STATE;
    }

    if (NULL == stats)
    {
        return APP_TIMER_NULL_PARAM;
    }

    // Disable interrupts, so that all the values are from the same point in time
    app_timer_int_status_t int_status = 0u;
    _hw_model->set_interrupts_enabled(false, &int_status);

    _stats.running_timer_count = _running_timer_count;
    _stats.inside_target_count_reached = _inside_target_count_reached;
    _stats.next_active_timer = _active_timers.head;

    *stats = _stats;

    _hw_model->set_interrupts_enabled(true, &int_status);

    return APP_TIMER_OK;
}
#endif // APP_TIMER_STATS_ENABLE


/**
 * @see app_timer_api.h
 */
app_timer_error_e app_timer_init(app_timer_hw_model_t *model)
{
    if (_initialized)
    {
        // Already initialized
        return APP_TIMER_OK;
    }

    if (NULL == model)
    {
        return APP_TIMER_NULL_PARAM;
    }

    if ((0u == model->max_count) ||
        (NULL == model->init) ||
        (NULL == model->units_to_timer_counts) ||
        (NULL == model->read_timer_counts) ||
        (NULL == model->set_timer_period_counts) ||
        (NULL == model->set_timer_running) ||
        (NULL == model->set_interrupts_enabled))
    {
        return APP_TIMER_INVALID_PARAM;
    }

    _hw_model = model;

    if (!_hw_model->init())
    {
        return APP_TIMER_ERROR;
    }

    /* Enable interrupt(s) initially. They must be disabled first, since the hardware model may
     * save the interrupt status when disabling them, and restore it when enabling them. */
    app_timer_int_status_t int_status = 0u;
    _hw_model->set_interrupts_enabled(false, &int_status);
    _hw_model->set_timer_running(false);
    _hw_model->set_interrupts_enabled(true, &int_status);

    _initialized = true;

    return APP_TIMER_OK;
}

#ifdef __cplusplus
}
#endif
