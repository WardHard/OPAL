#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHOTO_WIDTH 460U
#define PHOTO_HEIGHT 460U
#define PHOTO_FRAME_BYTES (PHOTO_WIDTH * PHOTO_HEIGHT * 2U)

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t payload;
    uint16_t cols;
    uint16_t rows;
} photo_atlas_t;

/* OPJ1 integers are little-endian. Decoded RGB565 is big-endian. */
bool photo_atlas_open(photo_atlas_t *atlas, const uint8_t *data, size_t size);
bool photo_atlas_decode(const photo_atlas_t *atlas, uint16_t col, uint16_t row,
                       uint8_t *frame, size_t frame_capacity);
