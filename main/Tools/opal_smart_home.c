#include "opal_smart_home.h"

#include <string.h>

enum {
    BRIDGE_UP = 1,
    LIGHT_VALID = 2,
    LIGHT_ON = 4,
    TEMP_VALID = 8,
    REQUEST_FAILED = 16,
    REQUEST_REFRESH = 2,
    STALE_US = 8500000,
    REQUEST_TIMEOUT_US = 5000000,
};

static bool number(const char **cursor, int limit, int *result)
{
    const char *text = *cursor;
    const bool negative = *text == '-';
    if (negative) ++text;
    int value = 0;
    if (*text < '0' || *text > '9') return false;
    do {
        const int digit = *text - '0';
        if (value > limit / 10 || (value == limit / 10 && digit > limit % 10)) return false;
        value = value * 10 + digit;
        ++text;
    } while (*text >= '0' && *text <= '9');
    *cursor = text;
    *result = negative ? -value : value;
    return true;
}

opal_smart_home_view_t opal_smart_home_view(opal_smart_home_t *state, int64_t now_us)
{
    if (state->pending_id && now_us - state->requested_us >= REQUEST_TIMEOUT_US) {
        state->pending_id = 0;
        state->failed = true;
    }
    const bool connected = (state->flags & BRIDGE_UP) && now_us >= state->seen_us &&
                           now_us - state->seen_us < STALE_US;
    return (opal_smart_home_view_t){
        .connected = connected,
        .light_valid = connected && (state->flags & LIGHT_VALID),
        .light_on = connected && (state->flags & LIGHT_VALID) && (state->flags & LIGHT_ON),
        .temp_valid = connected && (state->flags & TEMP_VALID),
        .pending = state->pending_id != 0,
        .failed = state->failed,
        .temp_deci_c = connected && (state->flags & TEMP_VALID) ? state->temp_deci_c : 0,
    };
}

bool opal_smart_home_ingest(opal_smart_home_t *state, const char *line, int64_t now_us)
{
    const char prefix[] = "opal hs ";
    if (strncmp(line, prefix, sizeof(prefix) - 1) != 0) return false;
    line += sizeof(prefix) - 1;
    int id, flags, temperature;
    if (!number(&line, UINT16_MAX, &id) || id < 0 || *line++ != ' ' ||
        !number(&line, 31, &flags) || flags < 0 || *line++ != ' ' ||
        !number(&line, 1000, &temperature) || temperature < -500 || *line) {
        return true;
    }
    (void)opal_smart_home_view(state, now_us);
    if (id != 0 && state->pending_id != (uint16_t)id) return true;
    state->flags = (uint8_t)flags;
    state->seen_us = now_us;
    state->temp_deci_c = (int16_t)temperature;
    if (id != 0) {
        state->pending_id = 0;
        state->failed = (flags & REQUEST_FAILED) != 0;
    }
    return true;
}

bool opal_smart_home_request(opal_smart_home_t *state, bool toggle_light, int64_t now_us,
                             uint16_t *id, uint8_t *set)
{
    const opal_smart_home_view_t view = opal_smart_home_view(state, now_us);
    if (view.pending || (toggle_light && !view.light_valid)) return false;
    if (++state->last_id == 0) ++state->last_id;
    state->pending_id = state->last_id;
    state->requested_us = now_us;
    state->failed = false;
    *id = state->pending_id;
    *set = toggle_light ? !view.light_on : REQUEST_REFRESH;
    return true;
}
