#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float x, y, z;
} photo_gravity_t;

typedef struct {
    photo_gravity_t filtered;
    photo_gravity_t neutral;
    photo_gravity_t horizontal;
    photo_gravity_t vertical;
    float yaw_degrees;
    float pitch_degrees;
    uint16_t col, row;
    uint16_t cols, rows;
    bool calibrated;
} photo_tilt_t;

void photo_tilt_reset(photo_tilt_t *tilt, uint16_t cols, uint16_t rows);
bool photo_tilt_set_neutral(photo_tilt_t *tilt, photo_gravity_t gravity);
bool photo_tilt_sample(photo_tilt_t *tilt, photo_gravity_t gravity);
