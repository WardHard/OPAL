#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    OPAL_KEY_NONE, OPAL_KEY_CLICK, OPAL_KEY_DOUBLE, OPAL_KEY_HOLD,
    OPAL_KEY_SHUTDOWN
} opal_key_event_t;

typedef struct {
    int64_t changed_us, pressed_us, click_deadline_us;
    bool raw_down, stable_down, pending_click, hold_sent, press_in_counter;
} opal_key_state_t;

/* State starts zeroed. now_us must be monotonic. A hold fires once at 2 s.
 * Counter mode reports each debounced short release without waiting for a double tap. */
opal_key_event_t opal_key_update(opal_key_state_t *state, bool down, int64_t now_us, bool counter_mode);
