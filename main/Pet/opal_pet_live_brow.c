#include "opal_pet_live_brow.h"

enum { LATENT = 48, INPUTS = 53, HIDDEN = 8, Q8 = 256, FILTER_MS = 280 };

#include "opal_pet_live_brow_weights.inc"

static int constrain(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static int round_q7(int value)
{
    return value < 0 ? -((-value + 64) >> 7) : (value + 64) >> 7;
}

int opal_pet_live_brow_predict(const opal_pet_live_t *live)
{
    _Static_assert(LATENT == sizeof(live->hidden), "brow weights require the frozen 48-state latent");
    const int context[] = {
        constrain(live->gaze_x * 5, -127, 127), constrain(live->gaze_y * 6, -127, 127),
        constrain(live->head_x * 6, -127, 127), constrain(live->head_y * 8, -127, 127),
        constrain(live->smile * 4, -127, 127),
    };
    int result = brow_b2[0];
    for (unsigned i = 0; i < HIDDEN; ++i) {
        int sum = brow_b1[i];
        for (unsigned j = 0; j < LATENT; ++j) sum += brow_w1[i][j] * live->hidden[j];
        for (unsigned j = 0; j < INPUTS - LATENT; ++j) sum += brow_w1[i][LATENT + j] * context[j];
        result += brow_w2[0][i] * constrain(round_q7(sum), 0, 127);
    }
    return constrain(round_q7(result), -22, 22);
}

void opal_pet_live_brow_step(opal_pet_live_brow_t *brow, const opal_pet_live_t *live,
                             unsigned elapsed_ms, bool idle)
{
    const int target = idle ? opal_pet_live_brow_predict(live) * Q8 : 0;
    const int dt = elapsed_ms > 55U ? 55 : elapsed_ms ? (int)elapsed_ms : 1;
    brow->filtered_q8 += (target - brow->filtered_q8) * dt / FILTER_MS;
    if (idle && live->blink_in_progress) return;

    /* Keep ordinary gaze drift neutral and hold the brow through blinks.
     * Hysteresis limits the visible result to one blend step per tick. */
    const int quiet = 8 * Q8;
    const int restrained = brow->filtered_q8 >= 0 ? constrain(brow->filtered_q8 - quiet, 0, 22 * Q8) :
                                                   constrain(brow->filtered_q8 + quiet, -22 * Q8, 0);
    const int delta = restrained - brow->mix * (4 * Q8);
    const int hysteresis = 15 * Q8 / 4;
    if (delta > hysteresis && brow->mix < 3) ++brow->mix;
    if (delta < -hysteresis && brow->mix > -3) --brow->mix;
}

unsigned opal_pet_live_brow_model_size(void)
{
    return sizeof(brow_w1) + sizeof(brow_b1) + sizeof(brow_w2) + sizeof(brow_b2);
}
