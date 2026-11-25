#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *data;
    size_t size;
    uint16_t width, height, strip_rows, version;
    uint32_t frame_count, fps_num, fps_den;
} opal_animation_t;

typedef struct {
    const uint8_t *cursor, *end;
    uint16_t y;
} opal_frame_t;

typedef struct {
    const uint8_t *data;
    uint32_t size;
    uint16_t y, rows;
    bool raw;
} opal_strip_t;

bool opal_animation_open(opal_animation_t *animation, const uint8_t *data, size_t size);
bool opal_animation_frame(const opal_animation_t *animation, uint32_t index, opal_frame_t *frame);
bool opal_animation_strip(const opal_animation_t *animation, opal_frame_t *frame, opal_strip_t *strip);
bool opal_animation_decode(const opal_animation_t *animation, const opal_strip_t *strip,
                           uint8_t *output, size_t capacity);
/* Decoded byte count; negative LZ4 error, or INT_MIN for invalid arguments. */
int opal_animation_decode_result(const opal_animation_t *animation, const opal_strip_t *strip,
                                 uint8_t *output, size_t capacity);
uint64_t opal_animation_deadline(const opal_animation_t *animation, uint64_t frame);
uint64_t opal_animation_next(const opal_animation_t *animation, uint64_t previous, uint64_t elapsed_us);
uint8_t opal_animation_fade_level(uint64_t elapsed_us, uint64_t duration_us, uint8_t peak);
