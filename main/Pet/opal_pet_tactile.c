#include "opal_pet_tactile.h"

enum { GRID = 8, DIRECT = 14, FEATURES = DIRECT + GRID * GRID, CHANNELS = 10, HIDDEN = 72 };

#include "opal_pet_tactile_weights.inc"

static const uint8_t maximum_step[CHANNELS] = {38, 38, 15, 15, 19, 31, 56, 28, 32, 53};
static const uint8_t convergence[CHANNELS] = {76, 76, 32, 32, 54, 82, 84, 46, 53, 65};

static int limit(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static int round7(int value)
{
    return value < 0 ? -((-value + 64) >> 7) : (value + 64) >> 7;
}

void opal_pet_tactile_reset(opal_pet_tactile_t *state)
{
    if (state) *state = (opal_pet_tactile_t){0};
}

void opal_pet_tactile_step(opal_pet_tactile_t *state, const opal_pet_tactile_input_t *in)
{
    if (!state || !in) return;
    const int contact = in->contact;
    const int vx = limit((int)in->vx, -32, 32);
    const int vy = limit((int)in->vy, -32, 32);
    const int speed = (vx < 0 ? -vx : vx) + (vy < 0 ? -vy : vy);
    const int dx = limit(in->dx, -160, 160);
    const int dy = limit(in->dy, -160, 160);
    const int travel = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
    const int8_t direct[DIRECT] = {
        contact * 127,
        (limit(in->x, 0, 319) - 160) * 127 / 160 * contact,
        (limit(in->y, 0, 319) - 160) * 127 / 160 * contact,
        dx * 127 / 160 * contact,
        dy * 127 / 160 * contact,
        vx * 127 / 32 * contact,
        vy * 127 / 32 * contact,
        limit(in->held_ms, 0, 1100) * 127 / 1100 * contact,
        limit(in->released_ms, 0, 700) * 127 / 700 * !contact,
        (limit(in->tick_ms, 20, 50) - 33) * 6,
        in->style,
        limit(speed, 0, 32) * 127 / 32 * contact,
        limit(travel, 0, 207) * 127 / 207 * contact,
        limit(in->held_ms, 0, 170) * 127 / 170 * contact,
    };
    const int8_t prior_channels[CHANNELS] = {
        state->gaze_x, state->gaze_y, state->head_x, state->head_y,
        state->hair_x, state->hair_velocity, state->close, state->smile, state->brow, state->engagement,
    };
    uint8_t grid_index[4], grid_value[4];
    unsigned grid_count = 0;
    if (contact) {
        const unsigned scaled_x = (unsigned)limit(in->x, 0, 319) * (GRID - 1);
        const unsigned scaled_y = (unsigned)limit(in->y, 0, 319) * (GRID - 1);
        const unsigned col = scaled_x / 319, row = scaled_y / 319;
        const unsigned px = scaled_x % 319, py = scaled_y % 319;
        /* Bilinear membership in the same uniformly spaced 2D grid used in training. */
        const unsigned cols = px ? 2 : 1, rows = py ? 2 : 1;
        for (unsigned i = 0; i < rows; ++i) {
            const unsigned wy = i ? py : 319 - py;
            for (unsigned j = 0; j < cols; ++j) {
                const unsigned wx = j ? px : 319 - px;
                grid_index[grid_count] = DIRECT + (row + i) * GRID + col + j;
                grid_value[grid_count] = wx * wy * 127 / (319 * 319);
                ++grid_count;
            }
        }
    }
    int8_t first[HIDDEN], second[HIDDEN];
    for (unsigned i = 0; i < HIDDEN; ++i) {
        const int8_t *weights = tactile_w1[i];
        int sum = tactile_b1[i];
        for (unsigned j = 0; j < DIRECT; ++j) sum += weights[j] * direct[j];
        /* All other grid entries are zero, including the entire grid after release. */
        for (unsigned j = 0; j < grid_count; ++j) sum += weights[grid_index[j]] * grid_value[j];
        for (unsigned j = 0; j < CHANNELS; ++j) sum += weights[FEATURES + j] * prior_channels[j];
        first[i] = (int8_t)limit(round7(sum), 0, 127);
    }
    for (unsigned i = 0; i < HIDDEN; ++i) {
        int sum = tactile_b2[i];
        for (unsigned j = 0; j < HIDDEN; ++j) sum += tactile_w2[i][j] * first[j];
        second[i] = (int8_t)limit(round7(sum), 0, 127);
    }
    int8_t next[CHANNELS];
    for (unsigned i = 0; i < CHANNELS; ++i) {
        int sum = tactile_b3[i];
        for (unsigned j = 0; j < HIDDEN; ++j) sum += tactile_w3[i][j] * second[j];
        const int lo = i < 6 || i == 8 ? -127 : 0;
        const int prior = prior_channels[i];
        const int target = limit(round7(sum), lo, 127);
        const int step = limit(round7((target - prior) * convergence[i]), -maximum_step[i], maximum_step[i]);
        next[i] = (int8_t)(prior + step);
    }
    *state = (opal_pet_tactile_t){
        .gaze_x = next[0], .gaze_y = next[1], .head_x = next[2], .head_y = next[3],
        .hair_x = next[4], .hair_velocity = next[5], .close = (uint8_t)next[6],
        .smile = (uint8_t)next[7], .brow = next[8], .engagement = (uint8_t)next[9],
    };
}

unsigned opal_pet_tactile_model_size(void)
{
    return sizeof(tactile_w1) + sizeof(tactile_b1) + sizeof(tactile_w2) + sizeof(tactile_b2) +
           sizeof(tactile_w3) + sizeof(tactile_b3);
}
