#include "opal_keys.h"

enum { DEBOUNCE_US = 30000, DOUBLE_US = 320000, HOLD_US = 2000000 };

opal_key_event_t opal_key_update(opal_key_state_t *s, bool down, int64_t now, bool counter_mode)
{
    if (!s) return OPAL_KEY_NONE;
    if (counter_mode) s->pending_click = false;
    if (down != s->raw_down) {
        s->raw_down = down;
        s->changed_us = now;
    }
    if (down != s->stable_down && now - s->changed_us >= DEBOUNCE_US) {
        s->stable_down = down;
        if (down) {
            s->pressed_us = s->changed_us;
            s->hold_sent = false;
            s->press_in_counter = counter_mode;
        } else if (s->hold_sent) {
            return OPAL_KEY_NONE;
        } else if (s->changed_us - s->pressed_us >= HOLD_US) {
            /* Polling may miss the threshold if the release is already in progress. */
            s->pending_click = false;
            return OPAL_KEY_HOLD;
        } else if (s->press_in_counter) {
            return counter_mode ? OPAL_KEY_CLICK : OPAL_KEY_NONE;
        } else if (!counter_mode) {
            if (s->pending_click && now <= s->click_deadline_us) {
                s->pending_click = false;
                return OPAL_KEY_DOUBLE;
            }
            s->pending_click = true;
            s->click_deadline_us = now + DOUBLE_US;
        }
    }
    if (down && s->stable_down && !s->hold_sent && now - s->pressed_us >= HOLD_US) {
        s->hold_sent = true;
        s->pending_click = false;
        return OPAL_KEY_HOLD;
    }
    if (s->pending_click && !s->stable_down && now > s->click_deadline_us) {
        s->pending_click = false;
        return OPAL_KEY_CLICK;
    }
    return OPAL_KEY_NONE;
}
