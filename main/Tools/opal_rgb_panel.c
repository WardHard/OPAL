#include "opal_rgb_panel.h"

static unsigned cap(unsigned value, unsigned maximum)
{
    return value > maximum ? maximum : value;
}

bool opal_rgb_pixel_valid(const opal_rgb_pixel_t *pixel)
{
    return pixel && pixel->hue < 360 && pixel->saturation <= 100 &&
           pixel->brightness <= 100 && pixel->route <= OPAL_RGB_STATUS;
}

opal_rgb_pixel_t opal_rgb_default(unsigned index)
{
    return (opal_rgb_pixel_t){
        .hue = index ? 130 : 216, .saturation = 85, .brightness = 12,
        .route = index ? OPAL_RGB_STATUS : OPAL_RGB_HEARTBEAT,
    };
}

uint32_t opal_rgb_pack(const opal_rgb_pixel_t *pixel)
{
    if (!opal_rgb_pixel_valid(pixel)) return UINT32_MAX;
    return pixel->hue | ((uint32_t)pixel->saturation << 9) |
           ((uint32_t)pixel->brightness << 16) | ((uint32_t)pixel->route << 23);
}

bool opal_rgb_unpack(uint32_t stored, opal_rgb_pixel_t *pixel)
{
    if (!pixel || stored >> 25) return false;
    const opal_rgb_pixel_t candidate = {
        .hue = stored & 511U, .saturation = (stored >> 9) & 127U,
        .brightness = (stored >> 16) & 127U, .route = (stored >> 23) & 3U,
    };
    if (!opal_rgb_pixel_valid(&candidate)) return false;
    *pixel = candidate;
    return true;
}

opal_rgb_color_t opal_rgb_hsv(unsigned hue, unsigned saturation, unsigned brightness)
{
    const unsigned position = hue % 360U;
    const unsigned sector = position / 60U;
    const unsigned value = (cap(brightness, 100) * 255U + 50U) / 100U;
    const unsigned chroma = (value * cap(saturation, 100) + 50U) / 100U;
    const unsigned ramp = position % 60U;
    const unsigned middle = (chroma * ((sector & 1U) ? 60U - ramp : ramp) + 30U) / 60U;
    const unsigned black = value - chroma;
    switch (sector) {
    case 0: return (opal_rgb_color_t){value, black + middle, black};
    case 1: return (opal_rgb_color_t){black + middle, value, black};
    case 2: return (opal_rgb_color_t){black, value, black + middle};
    case 3: return (opal_rgb_color_t){black, black + middle, value};
    case 4: return (opal_rgb_color_t){black + middle, black, value};
    default: return (opal_rgb_color_t){value, black, black + middle};
    }
}

opal_rgb_color_t opal_rgb_model_color(int gaze, int head, unsigned smile,
                                      unsigned motion, unsigned reply)
{
    /* The learned gaze and head outputs set hue. Motion and the reply envelope
     * brighten the same color, within a subtle output range for autonomous use. */
    const int hue = 216 + gaze / 2 + head / 4 + (int)cap(reply, 127) / 4;
    const unsigned level = 3 + cap(smile, 127) / 24 + cap(motion, 127) / 14 + cap(reply, 127) / 24;
    return opal_rgb_hsv((unsigned)(hue + 360), 83, level);
}

opal_rgb_color_t opal_rgb_resolve(const opal_rgb_pixel_t *pixel, uint8_t beat,
                                 opal_rgb_color_t model, opal_rgb_color_t status, bool sleep)
{
    if (sleep || !opal_rgb_pixel_valid(pixel)) return (opal_rgb_color_t){0};
    switch (pixel->route) {
    case OPAL_RGB_HEARTBEAT: return (opal_rgb_color_t){0, beat * 3U / 4U, beat};
    case OPAL_RGB_MODEL: return model;
    case OPAL_RGB_STATUS: return status;
    default: return opal_rgb_hsv(pixel->hue, pixel->saturation, pixel->brightness);
    }
}
