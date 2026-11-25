#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    OPAL_RGB_MANUAL, OPAL_RGB_HEARTBEAT, OPAL_RGB_MODEL, OPAL_RGB_STATUS
} opal_rgb_route_t;

typedef struct {
    uint16_t hue;
    uint8_t saturation;
    uint8_t brightness;
    uint8_t route;
} opal_rgb_pixel_t;

typedef struct {
    uint8_t r, g, b;
} opal_rgb_color_t;

bool opal_rgb_pixel_valid(const opal_rgb_pixel_t *pixel);
opal_rgb_pixel_t opal_rgb_default(unsigned index);
uint32_t opal_rgb_pack(const opal_rgb_pixel_t *pixel);
bool opal_rgb_unpack(uint32_t stored, opal_rgb_pixel_t *pixel);
opal_rgb_color_t opal_rgb_hsv(unsigned hue, unsigned saturation, unsigned brightness);

opal_rgb_color_t opal_rgb_model_color(int gaze, int head, unsigned smile,
                                      unsigned motion, unsigned reply);
opal_rgb_color_t opal_rgb_resolve(const opal_rgb_pixel_t *pixel, uint8_t beat,
                                 opal_rgb_color_t model, opal_rgb_color_t status, bool sleep);
