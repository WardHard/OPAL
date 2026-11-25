#pragma once

#include "opal_pet_idle.h"

typedef struct {
    int64_t began_us;
    uint16_t hold_ms;
    uint8_t action;
    int8_t direction;
} opal_idle_cue_t;

typedef struct {
    int8_t peek;
    uint8_t smile;
} opal_idle_cue_layers_t;

enum {
    OPAL_IDLE_CUE_ATTACK_MS = 165,
    OPAL_IDLE_CUE_RELEASE_MS = 435,
    OPAL_IDLE_CUE_REFRACTORY_US = 24000000,
};

static inline void opal_idle_cue_start(opal_idle_cue_t *cue, int64_t now, unsigned action,
                                     unsigned dwell_ms, int style)
{
    cue->began_us = now;
    cue->hold_ms = 70U + dwell_ms / 5U;
    cue->action = action;
    cue->direction = style < 0 ? -1 : 1;
}

static inline unsigned opal_idle_cue_sample(opal_idle_cue_t *cue, int64_t now, bool allowed)
{
    if (!cue->action) return 0;
    const int64_t elapsed = now - cue->began_us;
    const unsigned hold_end = OPAL_IDLE_CUE_ATTACK_MS + cue->hold_ms;
    const unsigned end = hold_end + OPAL_IDLE_CUE_RELEASE_MS;
    if (!allowed || elapsed >= (int64_t)end * 1000) {
        cue->action = OPAL_PET_IDLE_NONE;
        return 0;
    }
    const unsigned age = (uint32_t)elapsed / 1000U;
    if (age >= OPAL_IDLE_CUE_ATTACK_MS && age <= hold_end) return 127U;
    const unsigned progress = age < OPAL_IDLE_CUE_ATTACK_MS
                            ? age * 127U / OPAL_IDLE_CUE_ATTACK_MS
                            : (end - age) * 127U / OPAL_IDLE_CUE_RELEASE_MS;
    return (progress * progress * (381U - 2U * progress) + 8064U) / 16129U;
}
