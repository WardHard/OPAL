#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int8_t amount;  /* Signed blend axis: wary through neutral to open delight. */
    int8_t mood;    /* Hysteresis for the two strong expressions. */
} opal_pet_expression_t;

typedef struct {
    uint8_t patch, next, mix;
} opal_pet_expression_layers_t;

/* Zero-init when entering the pet page. Call once per model step, using actual
 * elapsed time. Model channels are 0..127 except signed brow, which is negative
 * for focus. Contact accelerates the transition, engagement lets it decay. */
static inline void opal_pet_expression_step(opal_pet_expression_t *state, unsigned elapsed_ms,
                                            unsigned live_smile, unsigned tactile_smile,
                                            int brow, unsigned engagement, unsigned activity,
                                            bool contact)
{
    if (!elapsed_ms) return;
    if (elapsed_ms > 64U) elapsed_ms = 64U;

    const unsigned smile = (live_smile * (127U - engagement) + tactile_smile * engagement + 63U) / 127U;
    const unsigned emphasis = brow > 0 ? (unsigned)brow * engagement / 600U : 0U;
    const unsigned animation = smile + emphasis + (contact && activity > 26U ? (activity - 26U) / 10U : 0U);
    int target;
    if (engagement >= (state->mood < 0 ? 18U : 36U) && brow <= (state->mood < 0 ? -24 : -39)) {
        const unsigned focus = (unsigned)-brow * engagement / 96U;
        target = -26 - (int)(focus < 65U ? focus : 65U);
        state->mood = -1;
    } else {
        const unsigned enter = engagement >= 36U ? 50U : 39U;
        const unsigned leave = enter - 8U;
        if (animation >= (state->mood > 0 ? leave : enter)) {
            const unsigned lift = (animation - leave) * 2U;
            target = 76 + (int)(lift < 51U ? lift : 51U);
            state->mood = 1;
        } else {
            target = (int)(smile < 31U ? smile * 2U : 62U);
            state->mood = 0;
        }
    }
    const int delta = target - state->amount;
    const unsigned distance = delta < 0 ? (unsigned)-delta : (unsigned)delta;
    if (!distance) return;
    const unsigned divisor = contact ? 118U : target == 0 ? 240U : 185U;
    unsigned step = distance * elapsed_ms / divisor;
    if (!step) step = 1U;
    state->amount += delta < 0 ? -(int)step : (int)step;
}

static inline opal_pet_expression_layers_t opal_pet_expression_blend(unsigned from, unsigned to,
                                                                     unsigned value, unsigned span)
{
    if (from == to || !value) return (opal_pet_expression_layers_t){.patch = from};
    if (value >= span) return (opal_pet_expression_layers_t){.patch = to};
    const unsigned mix = value * 15U / span;
    return (opal_pet_expression_layers_t){.patch = from, .next = mix ? to : 0, .mix = mix};
}

/* angle == -1 is neutral, 0..3 map to left, right, up and down respectively.
 * Main and half-angle atlases share the directional patch IDs. */
static inline opal_pet_expression_layers_t opal_pet_expression_patch(const opal_pet_expression_t *state,
                                                                     int angle, unsigned patch_count)
{
    const int amount = state->amount;
    if (!amount || angle < -1 || angle > 3 || patch_count < 37U)
        return (opal_pet_expression_layers_t){0};
    if (angle >= 0) {
        const unsigned smile = 51U + (unsigned)angle * 4U;
        const unsigned added = 72U + (unsigned)angle * 3U;
        if (patch_count < smile) return (opal_pet_expression_layers_t){0};
        if (amount < 0)
            return opal_pet_expression_blend(0U, patch_count >= added ? added : 0U, (unsigned)-amount, 88U);
        if (amount <= 58 || patch_count < added + 2U)
            return opal_pet_expression_blend(0U, smile, (unsigned)amount, 58U);
        if (amount <= 99)
            return opal_pet_expression_blend(smile, added + 1U, (unsigned)amount - 58U, 41U);
        return opal_pet_expression_blend(added + 1U, added + 2U, (unsigned)amount - 99U, 28U);
    }
    const unsigned pressed = patch_count >= 86U ? 84U : 13U;
    const unsigned parted = patch_count >= 86U ? 85U : 32U;
    const unsigned open = patch_count >= 86U ? 86U : 37U;
    if (amount < 0) return opal_pet_expression_blend(0U, pressed, (unsigned)-amount, 88U);
    if (amount <= 32) return opal_pet_expression_blend(0U, 34U, (unsigned)amount, 32U);
    if (amount <= 54) return opal_pet_expression_blend(34U, 35U, (unsigned)amount - 32U, 22U);
    if (amount <= 73) return opal_pet_expression_blend(35U, 36U, (unsigned)amount - 54U, 19U);
    if (amount <= 101) return opal_pet_expression_blend(36U, parted, (unsigned)amount - 73U, 28U);
    return opal_pet_expression_blend(parted, open, (unsigned)amount - 101U, 26U);
}
