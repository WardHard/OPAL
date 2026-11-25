#include "opal_mini_apps.h"

enum {
    SECONDS_PER_MINUTE = 60,
    MICROSECONDS_PER_SECOND = 1000000,
    MICROSECONDS_PER_TENTH = 100000,
    FOCUS_WORK_MINUTES = 25,
    FOCUS_BREAK_MINUTES = 5
};

static const uint64_t stopwatch_limit_us = UINT64_C(5999900000); /* 99:59.9 */

static uint64_t elapsed_since(uint64_t started_us, uint64_t now_us)
{
    return now_us >= started_us ? now_us - started_us : 0;
}

static uint64_t stopwatch_elapsed(const opal_mini_apps_t *apps, uint64_t now_us)
{
    const uint64_t committed_us = apps->stopwatch_accumulated_us;
    if (!apps->stopwatch_running) return committed_us;
    const uint64_t elapsed_us = elapsed_since(apps->stopwatch_started_us, now_us);
    return elapsed_us >= stopwatch_limit_us - committed_us ?
           stopwatch_limit_us : committed_us + elapsed_us;
}

static uint8_t focus_minutes(const opal_mini_apps_t *apps)
{
    return apps->focus_short ? FOCUS_BREAK_MINUTES : FOCUS_WORK_MINUTES;
}

static uint32_t focus_remaining(const opal_mini_apps_t *apps, uint64_t now_us)
{
    const uint32_t before_us = apps->focus_paused_us ? apps->focus_paused_us :
        (uint32_t)focus_minutes(apps) * SECONDS_PER_MINUTE * MICROSECONDS_PER_SECOND;
    if (!apps->focus_running) return before_us;
    const uint64_t elapsed_us = elapsed_since(apps->focus_started_us, now_us);
    return elapsed_us >= before_us ? 0 : before_us - (uint32_t)elapsed_us;
}

static void focus_reset(opal_mini_apps_t *apps)
{
    apps->focus_running = false;
    apps->focus_paused_us = 0;
}

static bool coin_completed(const opal_mini_apps_t *apps, uint64_t now_us)
{
    return apps->coin_duration_ms &&
           elapsed_since(apps->coin_started_us, now_us) >= (uint64_t)apps->coin_duration_ms * 1000u;
}

static uint16_t tally(uint16_t value, bool increment)
{
    return increment && value < UINT16_MAX ? value + 1u : value;
}

static void coin_commit(opal_mini_apps_t *apps)
{
    apps->coin = apps->coin_target;
    apps->coin_heads = tally(apps->coin_heads, apps->coin == OPAL_MINI_COIN_HEADS);
    apps->coin_tails = tally(apps->coin_tails, apps->coin == OPAL_MINI_COIN_TAILS);
}

bool opal_mini_coin_begin(opal_mini_apps_t *apps, opal_mini_coin_t outcome,
                          uint64_t now_us, uint32_t duration_ms)
{
    if ((outcome != OPAL_MINI_COIN_HEADS && outcome != OPAL_MINI_COIN_TAILS) ||
        duration_ms < OPAL_MINI_COIN_MIN_MS || duration_ms > OPAL_MINI_COIN_MAX_MS)
        return false;
    if (apps->coin_duration_ms) {
        if (!coin_completed(apps, now_us)) return false;
        coin_commit(apps);
    }
    apps->coin_started_us = now_us;
    apps->coin_duration_ms = duration_ms;
    apps->coin_target = outcome;
    return true;
}

void opal_mini_coin_cancel(opal_mini_apps_t *apps, uint64_t now_us)
{
    if (coin_completed(apps, now_us)) coin_commit(apps);
    apps->coin_duration_ms = 0;
    apps->coin_target = OPAL_MINI_COIN_NONE;
}

void opal_mini_apply(opal_mini_apps_t *apps, opal_mini_action_t action,
                     uint64_t now_us, uint32_t reserved)
{
    (void)reserved;
    switch (action) {
    case OPAL_MINI_STOPWATCH_TOGGLE:
        if (apps->stopwatch_running) {
            apps->stopwatch_accumulated_us = stopwatch_elapsed(apps, now_us);
            apps->stopwatch_running = false;
        } else if (apps->stopwatch_accumulated_us < stopwatch_limit_us) {
            apps->stopwatch_started_us = now_us;
            apps->stopwatch_running = true;
        }
        break;
    case OPAL_MINI_STOPWATCH_RESET:
        apps->stopwatch_running = false;
        apps->stopwatch_accumulated_us = 0;
        break;
    case OPAL_MINI_COUNTER_INC:
        if (apps->counter < OPAL_MINI_COUNTER_MAX) ++apps->counter;
        break;
    case OPAL_MINI_COUNTER_DEC:
        if (apps->counter) --apps->counter;
        break;
    case OPAL_MINI_COUNTER_RESET:
        apps->counter = 0;
        break;
    case OPAL_MINI_FOCUS_TOGGLE: {
        const uint32_t remaining_us = focus_remaining(apps, now_us);
        if (apps->focus_running && remaining_us) {
            apps->focus_paused_us = remaining_us;
            apps->focus_running = false;
        } else {
            apps->focus_paused_us = remaining_us;
            apps->focus_started_us = now_us;
            apps->focus_running = true;
        }
        break;
    }
    case OPAL_MINI_FOCUS_RESET:
        focus_reset(apps);
        break;
    case OPAL_MINI_FOCUS_PRESET:
        apps->focus_short = !apps->focus_short;
        focus_reset(apps);
        break;
    case OPAL_MINI_COIN_FLIP:
        break;
    }
}

opal_mini_view_t opal_mini_snapshot(const opal_mini_apps_t *apps, uint64_t now_us)
{
    const uint64_t elapsed_us = stopwatch_elapsed(apps, now_us);
    const uint32_t remaining_us = focus_remaining(apps, now_us);
    const bool completed = coin_completed(apps, now_us);
    const bool spinning = apps->coin_duration_ms && !completed;
    const opal_mini_coin_t face = completed ? apps->coin_target : apps->coin;
    return (opal_mini_view_t){
        .stopwatch_ds = (uint32_t)(elapsed_us / MICROSECONDS_PER_TENTH),
        .focus_seconds = (remaining_us + MICROSECONDS_PER_SECOND - 1u) / MICROSECONDS_PER_SECOND,
        .counter = apps->counter,
        .coin_heads = tally(apps->coin_heads, completed && face == OPAL_MINI_COIN_HEADS),
        .coin_tails = tally(apps->coin_tails, completed && face == OPAL_MINI_COIN_TAILS),
        .coin_elapsed_ms = spinning ? (uint16_t)(elapsed_since(apps->coin_started_us, now_us) / 1000u) : 0,
        .coin_duration_ms = spinning ? (uint16_t)apps->coin_duration_ms : 0,
        .focus_preset_minutes = focus_minutes(apps),
        .coin = face,
        .coin_target = spinning ? apps->coin_target : OPAL_MINI_COIN_NONE,
        .coin_spinning = spinning,
        .stopwatch_running = apps->stopwatch_running && elapsed_us < stopwatch_limit_us,
        .focus_running = apps->focus_running && remaining_us != 0,
        .focus_finished = apps->focus_running && remaining_us == 0
    };
}
