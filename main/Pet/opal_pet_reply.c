#include "opal_pet_reply.h"

#include <limits.h>

#include "opal_pet.h"
#include "opal_pet_reply_weights.inc"

enum {
    START_TOKEN = 1, FIRST_GLYPH = 2,
    TOKEN_COMMA = 1, TOKEN_TERMINAL = 2, CANDIDATES = 7,
};

typedef struct {
    int32_t score;
    uint16_t token;
} reply_candidate_t;

_Static_assert(sizeof(reply_condition) / sizeof(reply_condition[0]) ==
               OPAL_PET_REPLY_GESTURE_COUNT * OPAL_PET_REPLY_CONTEXT_COUNT, "Invalid conditioning rows");

size_t opal_pet_reply_model_size(void)
{
    return sizeof(reply_token) + sizeof(reply_condition) + sizeof(reply_recur) +
           sizeof(reply_output) + sizeof(reply_bias) + sizeof(reply_glyph) +
           sizeof(reply_kind) + sizeof(reply_tanh) + sizeof(reply_exp);
}

opal_pet_reply_gesture_t opal_pet_reply_gesture(uint8_t action, bool positioned, uint16_t x, uint16_t y,
                                                int8_t dx, int8_t dy)
{
    if ((action == OPAL_PET_STROKE || action == OPAL_PET_FLICK) && positioned) {
        const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        if (ax >= 24 && ax > ay + 4) return dx < 0 ? OPAL_PET_REPLY_SWIPE_LEFT : OPAL_PET_REPLY_SWIPE_RIGHT;
        if (ay >= 24 && ay > ax + 4) return dy < 0 ? OPAL_PET_REPLY_SWIPE_UP : OPAL_PET_REPLY_SWIPE_DOWN;
    }
    if (positioned && action != OPAL_PET_STROKE && action != OPAL_PET_FLICK && action != OPAL_PET_CIRCLE) {
        if (x >= 248 && x <= 293 && y >= 194 && y <= 231) return OPAL_PET_REPLY_EYE;
        if (x >= 298 && x <= 375 && y >= 151 && y <= 221) return OPAL_PET_REPLY_RIBBON;
        if (x >= 128 && x <= 288 && y >= 72 && y <= 166) return OPAL_PET_REPLY_HEAD;
        if (y >= 231 && y <= 278) {
            if (x >= 154 && x <= 220) return OPAL_PET_REPLY_CHEEK_LEFT;
            if (x >= 255 && x <= 301) return OPAL_PET_REPLY_CHEEK_RIGHT;
        }
    }
    if (action == OPAL_PET_HOLD) return OPAL_PET_REPLY_HOLD;
    if (action == OPAL_PET_DOUBLE_TAP) return OPAL_PET_REPLY_DOUBLE;
    return OPAL_PET_REPLY_OTHER;
}

static void step(uint16_t token, unsigned condition, int8_t state[REPLY_HIDDEN])
{
    int8_t next[REPLY_HIDDEN];
    for (unsigned unit = 0; unit < REPLY_HIDDEN; ++unit) {
        int32_t sum = (reply_token[token][unit] + reply_condition[condition][unit]) * REPLY_ACT_SCALE;
        for (unsigned i = 0; i < REPLY_HIDDEN; ++i) sum += reply_recur[unit][i] * state[i];
        const uint32_t magnitude = sum < 0 ? (uint32_t)-sum : (uint32_t)sum;
        const uint32_t index = (magnitude + REPLY_ACT_SCALE / 2) / REPLY_ACT_SCALE;
        const int act = reply_tanh[index < sizeof(reply_tanh) ? index : sizeof(reply_tanh) - 1U];
        next[unit] = (int8_t)(sum < 0 ? -act : act);
    }
    for (unsigned unit = 0; unit < REPLY_HIDDEN; ++unit) state[unit] = next[unit];
}

static uint32_t random_next(uint32_t *state)
{
    uint32_t bits = *state;
    bits ^= bits << 13;
    bits ^= bits >> 17;
    bits ^= bits << 5;
    *state = bits;
    return bits;
}

static bool token_allowed(unsigned token, const uint16_t *line, unsigned n, int comma)
{
    const unsigned remaining = OPAL_PET_REPLY_MAX_CHARS - n;
    if (reply_kind[token] == TOKEN_TERMINAL) return n >= 3U && (comma < 0 || (int)n >= comma + 3);
    if (reply_kind[token] == TOKEN_COMMA) return n >= 3U && remaining >= 4U && comma < 0;
    if (remaining == 1U) return false;
    if (n >= 2 && token == line[n - 1] && token == line[n - 2]) return false;
    return n < 5 || line[n - 1] != line[n - 3] || line[n - 1] != line[n - 5] ||
           token != line[n - 2] || token != line[n - 4];
}

static uint16_t pick(const int8_t state[REPLY_HIDDEN], const uint16_t *line, unsigned n,
                     int comma, uint32_t *seed)
{
    reply_candidate_t top[CANDIDATES] = {0};
    const unsigned count = !*seed ? 1U : n < 2 ? CANDIDATES : 5U;
    for (unsigned i = 0; i < count; ++i) top[i].score = INT32_MIN;
    for (unsigned token = FIRST_GLYPH; token < REPLY_VOCAB; ++token) {
        if (!token_allowed(token, line, n, comma)) continue;
        int32_t score = reply_bias[token];
        for (unsigned i = 0; i < REPLY_HIDDEN; ++i) score += reply_output[token][i] * state[i];
        if (score <= top[count - 1].score) continue;
        unsigned pos = count - 1;
        while (pos && score > top[pos - 1].score) {
            top[pos] = top[pos - 1];
            --pos;
        }
        top[pos] = (reply_candidate_t){.token = token, .score = score};
    }
    if (!*seed) return top[0].token;
    uint16_t weights[CANDIDATES] = {0};
    uint32_t total = 0;
    for (unsigned i = 0; i < count && top[i].token; ++i) {
        const uint32_t gap = (uint32_t)(top[0].score - top[i].score);
        const bool starts = n < 2 || (comma >= 0 && (int)n <= comma + 2);
        const uint32_t bucket = (gap * (starts ? 22U : 34U) + REPLY_LOGIT_SCALE / 2U) / REPLY_LOGIT_SCALE;
        if (bucket <= (starts ? 62U : 49U)) weights[i] = reply_exp[bucket];
        total += weights[i];
    }
    uint32_t choice = random_next(seed) % total;
    for (unsigned i = 0; i < count; ++i) {
        if (choice < weights[i]) return top[i].token;
        choice -= weights[i];
    }
    return top[0].token;
}

size_t opal_pet_reply_generate_context(uint8_t gesture, uint8_t context, uint32_t seed,
                                      char output[OPAL_PET_REPLY_CAPACITY])
{
    if (!output) return 0;
    output[0] = '\0';
    if (gesture >= OPAL_PET_REPLY_GESTURE_COUNT || context >= OPAL_PET_REPLY_CONTEXT_COUNT) return 0;
    if (seed) {
        seed ^= seed >> 16;
        seed *= UINT32_C(0x7feb352d);
        seed ^= seed >> 15;
    }
    int8_t state[REPLY_HIDDEN] = {0};
    uint16_t line[OPAL_PET_REPLY_MAX_CHARS];
    const unsigned condition = gesture * OPAL_PET_REPLY_CONTEXT_COUNT + context;
    uint16_t token = START_TOKEN;
    int comma = -1;
    size_t length = 0;
    for (unsigned n = 0; n < OPAL_PET_REPLY_MAX_CHARS; ++n) {
        step(token, condition, state);
        token = pick(state, line, n, comma, &seed);
        line[n] = token;
        for (unsigned byte = 0; byte < 3U; ++byte) output[length++] = (char)reply_glyph[token][byte];
        if (reply_kind[token] == TOKEN_TERMINAL) break;
        if (reply_kind[token] == TOKEN_COMMA) comma = (int)n;
    }
    output[length] = '\0';
    return length;
}

size_t opal_pet_reply_generate(uint8_t action, uint32_t seed,
                              char output[OPAL_PET_REPLY_CAPACITY])
{
    return opal_pet_reply_generate_context(opal_pet_reply_gesture(action, false, 0, 0, 0, 0),
                                           OPAL_PET_REPLY_ORDINARY, seed, output);
}
