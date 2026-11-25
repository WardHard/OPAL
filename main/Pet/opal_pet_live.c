#include "opal_pet_live.h"

#include <stddef.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#include <xtensa/xtruntime.h>
#endif

enum { FEATURES = 24, HIDDEN = 48, CHANNELS = 8 };

#include "opal_pet_live_weights.inc"
#include "opal_pet_live_eye_weights.inc"

#if defined(CONFIG_IDF_TARGET_ESP32S3)
static const int8_t live_w1[HIDDEN][FEATURES + HIDDEN + CHANNELS] __attribute__((aligned(16)));
static const int8_t live_w2[HIDDEN][HIDDEN] __attribute__((aligned(16)));
static const int8_t live_w3[CHANNELS][HIDDEN] __attribute__((aligned(16)));
_Static_assert((FEATURES + HIDDEN + CHANNELS) % 16 == 0 && HIDDEN % 16 == 0,
               "PIE rows must contain whole 16-byte vectors");
#endif

static inline int dot_q7(const int8_t *input, const int8_t *weights, unsigned length)
{
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    /* Both operands are 16-byte aligned. Read the unscaled accumulator
     * before another task can use the vector registers on this core. */
    const unsigned saved_level = XTOS_DISABLE_EXCM_INTERRUPTS;
    unsigned blocks = length / 16U;
    int sum;
    __asm__ volatile (
        "memw\n"
        "ee.zero.accx\n"
        "1:\n"
        "ee.vld.128.ip q0, %[input], 16\n"
        "ee.vld.128.ip q1, %[weights], 16\n"
        "addi %[blocks], %[blocks], -1\n"
        "ee.vmulas.s8.accx q0, q1\n"
        "bnez %[blocks], 1b\n"
        "rur.accx_0 %[sum]\n"
        : [sum] "=r" (sum), [input] "+&r" (input), [weights] "+&r" (weights), [blocks] "+&r" (blocks)
        :
        : "memory"
    );
    XTOS_RESTORE_JUST_INTLEVEL(saved_level);
#else
    int sum = 0;
    for (unsigned i = 0; i < length; ++i) sum += input[i] * weights[i];
#endif
    return sum;
}

static const uint8_t maximum_step[CHANNELS] = {28, 28, 14, 14, 20, 28, 57, 19};
static const uint16_t period_floor[3] = {3050, 2550, 4200};
static const uint16_t period_range[3] = {3851, 3000, 5100};

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static int round_shift7(int value)
{
    return value < 0 ? -((-value + 64) >> 7) : (value + 64) >> 7;
}

static uint32_t random_word(uint32_t *seed)
{
    uint32_t word = *seed;
    word ^= word << 13;
    word ^= word >> 17;
    word ^= word << 5;
    *seed = word;
    return word;
}

static uint16_t new_period(opal_pet_live_t *state, unsigned lane)
{
    return period_floor[lane] + random_word(&state->phase_seed) % period_range[lane];
}

enum {
    BLINK_MIN_GAP_MS = 1250,
    BLINK_VISIBLE_LID = 72,
    BLINK_REOPENED_LID = 88,
    BLINK_NEAR_SHUT_LID = 13,
    TOUCH_EYE_SIGNAL_MS = 272,
    EYE_PRESENTATION_MS = 480,
    TOUCH_REFLEX_CLEAR_MS = 900,
};

static int touch_eye_signal(opal_pet_live_t *state, const opal_pet_live_input_t *input, unsigned dt)
{
    const bool fresh_eye_contact = input->contact && input->eye_contact && !state->touch_was_down &&
                                   state->touch_clear_ms >= TOUCH_REFLEX_CLEAR_MS;
    state->touch_was_down = input->contact;
    state->touch_clear_ms = input->contact ? 0 :
        clamp(state->touch_clear_ms + dt, 0, TOUCH_REFLEX_CLEAR_MS);
    const unsigned previous_age = state->eye_elapsed_ms;
    state->eye_elapsed_ms = fresh_eye_contact ? 0 :
        clamp(state->eye_elapsed_ms + dt, 0, EYE_PRESENTATION_MS);
    if (fresh_eye_contact || (input->contact && input->eye_contact && state->eye_held_ms == previous_age))
        state->eye_held_ms = state->eye_elapsed_ms;
    return clamp(TOUCH_EYE_SIGNAL_MS - state->eye_elapsed_ms, 0, TOUCH_EYE_SIGNAL_MS) *
           127 / TOUCH_EYE_SIGNAL_MS;
}

static unsigned debounce_aperture(opal_pet_live_t *state, unsigned predicted, unsigned dt)
{
    state->blink_elapsed_ms = clamp(state->blink_elapsed_ms + dt, 0, BLINK_MIN_GAP_MS);
    if (state->blink_in_progress) {
        if (predicted >= BLINK_REOPENED_LID) state->blink_in_progress = false;
        return predicted;
    }
    if (predicted >= BLINK_VISIBLE_LID) return predicted;
    if (state->blink_elapsed_ms < BLINK_MIN_GAP_MS) return BLINK_REOPENED_LID;

    state->blink_in_progress = true;
    state->blink_elapsed_ms = 0;
    return predicted;
}

static unsigned present_aperture(opal_pet_live_t *state, unsigned aperture)
{
    if (!state->blink_in_progress) {
        state->lid_reopening = false;
        return aperture;
    }
    /* A near-closed blink can deepen or hold before reopening. Once its
     * opening edge has begun, do not show a second closing edge in that blink. */
    if (state->openness <= BLINK_NEAR_SHUT_LID && aperture > state->openness)
        state->lid_reopening = true;
    return state->lid_reopening && aperture < state->openness ? state->openness : aperture;
}

/* Independent latent time signals supply aperiodic context to the network. */
static void features(opal_pet_live_t *state, const opal_pet_live_input_t *input, int8_t *x)
{
    const unsigned dt = clamp(input->tick_ms, 20, 50);
    x[0] = input->contact * 127;
    for (unsigned i = 1; i <= 4; ++i) x[i] = 0;
    if (input->contact) {
        x[1] = input->target_x;
        x[2] = input->target_y;
        x[3] = input->velocity_x;
        x[4] = input->velocity_y;
    }
    x[5] = input->style;
    x[6] = clamp(input->accent, 0, 127);
    x[7] = clamp(input->idle_ms, 0, 15000) * 127 / 15000;
    x[8] = clamp(input->page_seconds, 0, 90) * 127 / 90;
    x[9] = ((int)dt - 33) * 6;
    for (unsigned i = 0; i < 6; ++i) x[10 + i] = input->action == i + 1 ? 127 : 0;

    if (!state->phase_seed) {
        const uint32_t seed = (uint32_t)(input->style + 128) * UINT32_C(0x9e3779b9) ^
                              (uint32_t)(input->accent + 1) * UINT32_C(0x85ebca6b);
        state->phase_seed = seed ? seed : 1;
        for (unsigned i = 0; i < 3; ++i) {
            state->period_ms[i] = new_period(state, i);
            state->phase_ms[i] = i == 0 ? 400 + random_word(&state->phase_seed) % 500 :
                                 random_word(&state->phase_seed) % state->period_ms[i];
        }
    }
    for (unsigned i = 0; i < 3; ++i) {
        state->phase_ms[i] += dt;
        if (state->phase_ms[i] >= state->period_ms[i]) {
            state->phase_ms[i] -= state->period_ms[i];
            state->period_ms[i] = new_period(state, i);
        }
        const unsigned phase = state->phase_ms[i];
        const unsigned period = state->period_ms[i];
        const unsigned distance = phase * 2 < period ? phase : period - phase;
        x[16 + i] = (int)(distance * 508 / period) - 127;
        x[19 + i] = 127 - (int)clamp(phase, 0, 508) / 4;
        if (i > 0) x[21 + i] = phase * 2 < period ? 127 : -127;
    }
    x[20] = touch_eye_signal(state, input, clamp(input->tick_ms, 1, 55));
}

_Static_assert(sizeof(eye_w1[0]) == HIDDEN + 7, "eye readout requires the trained motion width");

static unsigned eye_presentation(const opal_pet_live_t *state, const opal_pet_live_input_t *input)
{
    const unsigned age = state->eye_elapsed_ms;
    const unsigned openness = state->openness;
    if (age >= EYE_PRESENTATION_MS || openness >= 124) return openness;
    int8_t x[HIDDEN + 7];
    for (unsigned i = 0; i < HIDDEN; ++i) x[i] = state->hidden[i];
    x[HIDDEN] = (int)openness - 127;
    x[HIDDEN + 1] = 127 - (int)(age * 254 / EYE_PRESENTATION_MS);
    x[HIDDEN + 2] = input->contact ? 127 : 0;
    x[HIDDEN + 3] = 127 - clamp(state->phase_ms[0], 0, 508) / 4;
    x[HIDDEN + 4] = input->style;
    x[HIDDEN + 5] = clamp(input->accent, 0, 127);
    x[HIDDEN + 6] = clamp(state->eye_held_ms, 0, 300) * 127 / 300;
    int sum = eye_b2[0];
    for (unsigned i = 0; i < sizeof(eye_b1) / sizeof(eye_b1[0]); ++i) {
        int activation = eye_b1[i];
        for (unsigned j = 0; j < sizeof(x); ++j) activation += eye_w1[i][j] * x[j];
        sum += eye_w2[0][i] * clamp(round_shift7(activation), 0, 127);
    }
    const int presented = clamp((int)openness + clamp(round_shift7(sum), 0, 86), 0, 127);
    /* Bound motion added by the readout during the same eyelid transition. */
    const int previous = state->display_openness;
    const int filtered = clamp(presented, previous - 57, previous + 36);
    return filtered < (int)openness ? openness : (unsigned)filtered;
}

void opal_pet_live_reset(opal_pet_live_t *state)
{
    if (state) *state = (opal_pet_live_t){
        .display_openness = 127, .openness = 127, .aperture_feedback = 127, .blink_elapsed_ms = BLINK_MIN_GAP_MS,
        .eye_elapsed_ms = EYE_PRESENTATION_MS, .touch_clear_ms = TOUCH_REFLEX_CLEAR_MS,
    };
}

void opal_pet_live_step(opal_pet_live_t *state, const opal_pet_live_input_t *input)
{
    if (!state || !input) return;
    _Alignas(16) int8_t x[FEATURES + HIDDEN + CHANNELS];
    _Alignas(16) int8_t recurrent[HIDDEN], middle[HIDDEN];
    const int8_t previous[CHANNELS] = {
        state->gaze_x, state->gaze_y, state->head_x, state->head_y,
        state->hair_x, state->hair_velocity, (int)state->aperture_feedback - 127, state->smile,
    };
    features(state, input, x);
    for (unsigned i = 0; i < HIDDEN; ++i) x[FEATURES + i] = state->hidden[i];
    for (unsigned i = 0; i < CHANNELS; ++i) x[FEATURES + HIDDEN + i] = previous[i];

    for (unsigned i = 0; i < HIDDEN; ++i) {
        const int sum = live_b1[i] + dot_q7(x, live_w1[i], sizeof(x));
        recurrent[i] = (int8_t)clamp(round_shift7(sum), -127, 127);
    }
    for (unsigned i = 0; i < HIDDEN; ++i) {
        const int sum = live_b2[i] + dot_q7(recurrent, live_w2[i], HIDDEN);
        middle[i] = (int8_t)clamp(round_shift7(sum), 0, 127);
        state->hidden[i] = recurrent[i];
    }
    int8_t visible[CHANNELS];
    for (unsigned i = 0; i < CHANNELS; ++i) {
        const int sum = live_b3[i] + dot_q7(middle, live_w3[i], HIDDEN);
        const int delta = round_shift7(clamp(round_shift7(sum), -127, 127) * maximum_step[i]);
        const int lo = i == 7 ? 0 : -127;
        const int hi = i == 6 ? 0 : 127;
        visible[i] = (int8_t)clamp(previous[i] + delta, lo, hi);
    }
    state->gaze_x = visible[0];
    state->gaze_y = visible[1];
    state->head_x = visible[2];
    state->head_y = visible[3];
    state->hair_x = visible[4];
    state->hair_velocity = visible[5];
    /* Keep the original aperture feedback and blink scheduler independent of
     * the presentation-only recovery guard. */
    state->aperture_feedback = debounce_aperture(state, (int)visible[6] + 127, clamp(input->tick_ms, 1, 55));
    state->openness = present_aperture(state, state->aperture_feedback);
    state->display_openness = eye_presentation(state, input);
    state->smile = (uint8_t)visible[7];
}

unsigned opal_pet_live_model_size(void)
{
    return sizeof(live_w1) + sizeof(live_b1) + sizeof(live_w2) + sizeof(live_b2) +
           sizeof(live_w3) + sizeof(live_b3) +
           sizeof(eye_w1) + sizeof(eye_b1) + sizeof(eye_w2) + sizeof(eye_b2);
}
