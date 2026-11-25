#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    OPAL_MINI_COUNTER_MAX = 9999,
    OPAL_MINI_COIN_MIN_MS = 1000,
    OPAL_MINI_COIN_MAX_MS = 10000,
};

typedef enum {
    OPAL_MINI_COIN_NONE,
    OPAL_MINI_COIN_HEADS,
    OPAL_MINI_COIN_TAILS
} opal_mini_coin_t;

typedef enum {
    OPAL_MINI_STOPWATCH_TOGGLE,
    OPAL_MINI_STOPWATCH_RESET,
    OPAL_MINI_COUNTER_INC,
    OPAL_MINI_COUNTER_DEC,
    OPAL_MINI_COUNTER_RESET,
    OPAL_MINI_FOCUS_TOGGLE,
    OPAL_MINI_FOCUS_RESET,
    OPAL_MINI_FOCUS_PRESET,
    OPAL_MINI_COIN_FLIP
} opal_mini_action_t;

/* Zero-initialize once. Store separately from the model sent to the renderer. */
typedef struct {
    uint64_t stopwatch_started_us, stopwatch_accumulated_us;
    uint64_t focus_started_us, coin_started_us;
    uint32_t focus_paused_us, coin_duration_ms;
    uint16_t counter, coin_heads, coin_tails;
    opal_mini_coin_t coin, coin_target;
    bool stopwatch_running, focus_running, focus_short;
} opal_mini_apps_t;

typedef struct {
    uint32_t stopwatch_ds, focus_seconds;
    uint16_t counter, coin_heads, coin_tails, coin_elapsed_ms, coin_duration_ms;
    uint8_t focus_preset_minutes;
    opal_mini_coin_t coin, coin_target;
    bool stopwatch_running, focus_running, focus_finished, coin_spinning;
} opal_mini_view_t;

/* All time arguments use the same monotonic timebase. OPAL_MINI_COIN_FLIP
 * is handled by the caller, which passes the model outcome to coin_begin.
 */
void opal_mini_apply(opal_mini_apps_t *apps, opal_mini_action_t action,
                     uint64_t now_us, uint32_t reserved);
bool opal_mini_coin_begin(opal_mini_apps_t *apps, opal_mini_coin_t outcome,
                          uint64_t now_us, uint32_t duration_ms);
/* Leaving the page retains flips that have already reached their deadline. */
void opal_mini_coin_cancel(opal_mini_apps_t *apps, uint64_t now_us);
opal_mini_view_t opal_mini_snapshot(const opal_mini_apps_t *apps, uint64_t now_us);
