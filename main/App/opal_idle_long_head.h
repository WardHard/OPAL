#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "opal_pet_idle.h"
#include "opal_idle_long_weights.inc"

enum { OPAL_IDLE_LONG_FEATURES = 64, OPAL_IDLE_LONG_REFRACTORY_MS = 36000 };

typedef struct {
    uint32_t last_cue_ms;
    uint8_t history[2];
} opal_idle_long_t;

/* Caller passes precomputed style, frozen recurrent outputs and the recent
 * measured gaze/mouth changes. Bit 0 of eligible is peek, bit 1 is smile.
 * The explicit presentation gate owns all touch, page and yawn priority. */
static inline unsigned opal_idle_long_step(opal_idle_long_t *state, uint32_t now_ms,
                                          const int8_t features[OPAL_IDLE_LONG_FEATURES],
                                          unsigned eligible, bool enabled)
{
    if (state->last_cue_ms && now_ms - state->last_cue_ms < OPAL_IDLE_LONG_REFRACTORY_MS)
        enabled = false;
    unsigned result = 0;
    int32_t best_margin = -1;
    for (unsigned k = 0; k < 2; ++k) {
        int32_t margin = idle_long_b[k] - idle_long_threshold[k];
        for (unsigned i = 0; i < OPAL_IDLE_LONG_FEATURES; ++i)
            margin += (int32_t)idle_long_w[k][i] * features[i];
        const unsigned history = state->history[k];
        const bool high = margin >= 0;
        state->history[k] = ((history << 1) & 6U) | (unsigned)(margin < -1700) | (high ? 8U : 0U);
        if (enabled && (eligible & (1U << k)) && (history & 8U) && (history & 6U) && margin > best_margin) {
            result = k == 0 ? OPAL_PET_IDLE_PEEK : OPAL_PET_IDLE_SMILE;
            best_margin = margin;
        }
    }
    if (result) state->last_cue_ms = now_ms;
    return result;
}
