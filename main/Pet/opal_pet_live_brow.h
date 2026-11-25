#pragma once

#include "opal_pet_live.h"

typedef struct {
    int16_t filtered_q8;
    int8_t mix; /* Signed mix from -3 to 3. Negative focuses and positive raises. */
} opal_pet_live_brow_t;

int opal_pet_live_brow_predict(const opal_pet_live_t *live);
void opal_pet_live_brow_step(opal_pet_live_brow_t *brow, const opal_pet_live_t *live,
                             unsigned elapsed_ms, bool idle);
unsigned opal_pet_live_brow_model_size(void);
