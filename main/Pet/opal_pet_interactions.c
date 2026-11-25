#include "opal_pet_interactions.h"

#include "opal_pet.h"
#include "opal_pet_regions.inc"

static unsigned magnitude(int value)
{
    return value < 0 ? 0U - (unsigned)value : (unsigned)value;
}

opal_pet_region_t opal_pet_region_at(int x, int y, bool eye_hit)
{
    if ((unsigned)x >= 320 || (unsigned)y >= 320) return OPAL_REGION_NONE;
    if (eye_hit) return OPAL_REGION_EYE;
    const int cx = x - 160, cy = y - 160;
    const int feature[] = {
        cx * 127 / 160, cy * 127 / 160, cx * cx * 127 / 25600,
        cy * cy * 127 / 25600, cx * cy * 127 / 25600,
    };
    opal_pet_region_t best = OPAL_REGION_NONE;
    int32_t best_score = INT32_MIN, second_score = INT32_MIN;
    for (unsigned region = 0; region < OPAL_REGION_COUNT; ++region) {
        int32_t score = region_bias[region];
        for (unsigned i = 0; i < sizeof(feature) / sizeof(feature[0]); ++i)
            score += region_weights[region][i] * feature[i];
        if (score > best_score) {
            second_score = best_score;
            best_score = score;
            best = region;
        } else if (score > second_score) second_score = score;
    }
    return best_score - second_score >= OPAL_REGION_MARGIN ? best : OPAL_REGION_NONE;
}

opal_pet_interaction_t opal_pet_interaction_select(unsigned gesture, opal_pet_region_t region,
                                                   int dx, int dy, uint32_t path)
{
    static const uint8_t tap[OPAL_REGION_COUNT] = {
        [OPAL_REGION_CROWN] = OPAL_INTERACTION_CROWN_SMILE,
        [OPAL_REGION_EYE] = OPAL_INTERACTION_EYE_AVOID,
        [OPAL_REGION_LEFT_CHEEK] = OPAL_INTERACTION_LEFT_SHY,
        [OPAL_REGION_RIGHT_CHEEK] = OPAL_INTERACTION_RIGHT_PUFF,
        [OPAL_REGION_RIBBON] = OPAL_INTERACTION_RIBBON_LOOK,
        [OPAL_REGION_SIDE_HAIR] = OPAL_INTERACTION_TILT,
        [OPAL_REGION_CHIN] = OPAL_INTERACTION_NOD,
        [OPAL_REGION_SHOULDER] = OPAL_INTERACTION_WAVE,
    };
    static const uint8_t hold[OPAL_REGION_COUNT] = {
        [OPAL_REGION_CROWN] = OPAL_INTERACTION_CLAP,
        [OPAL_REGION_RIBBON] = OPAL_INTERACTION_POINT,
        [OPAL_REGION_CHIN] = OPAL_INTERACTION_HEART,
        [OPAL_REGION_SHOULDER] = OPAL_INTERACTION_FIST,
    };
    if (gesture == OPAL_PET_DOUBLE_TAP) return OPAL_INTERACTION_THUMB;
    if (gesture == OPAL_PET_CIRCLE) return OPAL_INTERACTION_REACH;
    const unsigned horizontal = magnitude(dx), vertical = magnitude(dy);
    const unsigned distance = horizontal + vertical;
    if ((unsigned)region < OPAL_REGION_COUNT && distance <= 18) {
        if (gesture == OPAL_PET_TAP && path <= 27) return tap[region];
        if (gesture == OPAL_PET_HOLD && path <= 19) return hold[region];
    }
    if ((gesture == OPAL_PET_STROKE || gesture == OPAL_PET_FLICK) &&
        vertical >= 50 && vertical / 2 >= horizontal && path - path / 4 <= distance)
        return dy < 0 ? OPAL_INTERACTION_UP : OPAL_INTERACTION_DOWN;
    return OPAL_INTERACTION_NONE;
}
