#include "photo_tilt.h"

#include <math.h>

static const float TILT_LIMIT_DEG = 9.0f;
static const float RAD_TO_DEG = 57.2957795f;
static const float TILT_DEADBAND_DEG = 0.75f;
static const float FILTER_ALPHA = 0.22f;

static float dot(photo_gravity_t a, photo_gravity_t b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static photo_gravity_t scale(photo_gravity_t a, float factor)
{
    return (photo_gravity_t){a.x * factor, a.y * factor, a.z * factor};
}

static photo_gravity_t subtract(photo_gravity_t a, photo_gravity_t b)
{
    return (photo_gravity_t){a.x - b.x, a.y - b.y, a.z - b.z};
}

static bool normalize(photo_gravity_t *a, float min, float max)
{
    const float magnitude = sqrtf(dot(*a, *a));
    if (!isfinite(magnitude) || magnitude < min || magnitude > max) return false;
    *a = scale(*a, 1.0f / magnitude);
    return true;
}

static photo_gravity_t project_tangent(photo_gravity_t a, photo_gravity_t normal)
{
    return subtract(a, scale(normal, dot(a, normal)));
}

static float bounded_angle(photo_gravity_t gravity, photo_gravity_t tangent, float forward)
{
    const float degrees = atan2f(dot(gravity, tangent), fmaxf(forward, 0.15f)) * RAD_TO_DEG;
    if (fabsf(degrees) < TILT_DEADBAND_DEG) return 0.0f;
    return fmaxf(-TILT_LIMIT_DEG, fminf(TILT_LIMIT_DEG, degrees));
}

static uint16_t hysteretic_slot(float angle, uint16_t current, uint16_t count)
{
    if (count <= 1) return 0;
    const float step = 2.0f * TILT_LIMIT_DEG / (count - 1);
    const float hysteresis = fminf(0.45f, step * 0.22f);
    const float slot = (angle + TILT_LIMIT_DEG) / step;
    while (current + 1 < count && slot > current + 0.5f + hysteresis / step) ++current;
    while (current > 0 && slot < current - 0.5f - hysteresis / step) --current;
    return current;
}

void photo_tilt_reset(photo_tilt_t *tilt, uint16_t cols, uint16_t rows)
{
    *tilt = (photo_tilt_t){.cols = cols, .rows = rows, .col = cols / 2, .row = rows / 2};
}

bool photo_tilt_set_neutral(photo_tilt_t *tilt, photo_gravity_t gravity)
{
    if (!normalize(&gravity, 0.75f, 1.25f)) return false;
    photo_gravity_t horizontal = project_tangent((photo_gravity_t){1, 0, 0}, gravity);
    if (!normalize(&horizontal, 0.2f, 1.01f)) {
        horizontal = project_tangent((photo_gravity_t){0, 0, 1}, gravity);
        if (!normalize(&horizontal, 0.2f, 1.01f)) return false;
    }
    /* OPAL Fluid maps panel X directly and panel Y with the opposite sign. */
    photo_gravity_t vertical = project_tangent((photo_gravity_t){0, -1, 0}, gravity);
    vertical = project_tangent(vertical, horizontal);
    if (!normalize(&vertical, 0.2f, 1.01f)) {
        vertical = project_tangent((photo_gravity_t){0, 0, 1}, gravity);
        vertical = project_tangent(vertical, horizontal);
        if (!normalize(&vertical, 0.2f, 1.01f)) return false;
    }
    tilt->horizontal = horizontal;
    tilt->vertical = vertical;
    tilt->neutral = tilt->filtered = gravity;
    tilt->col = tilt->cols / 2;
    tilt->row = tilt->rows / 2;
    tilt->yaw_degrees = tilt->pitch_degrees = 0;
    tilt->calibrated = true;
    return true;
}

bool photo_tilt_sample(photo_tilt_t *tilt, photo_gravity_t gravity)
{
    if (!tilt->calibrated || !normalize(&gravity, 0.7f, 1.3f)) return false;
    const photo_gravity_t delta = scale(subtract(gravity, tilt->filtered), FILTER_ALPHA);
    tilt->filtered.x += delta.x;
    tilt->filtered.y += delta.y;
    tilt->filtered.z += delta.z;
    const float forward = dot(tilt->filtered, tilt->neutral);
    if (forward <= 0.15f) {
        tilt->col = tilt->cols / 2;
        tilt->row = tilt->rows / 2;
        tilt->yaw_degrees = tilt->pitch_degrees = 0;
        return true;
    }
    tilt->yaw_degrees = bounded_angle(tilt->filtered, tilt->horizontal, forward);
    tilt->pitch_degrees = bounded_angle(tilt->filtered, tilt->vertical, forward);
    tilt->col = hysteretic_slot(tilt->yaw_degrees, tilt->col, tilt->cols);
    tilt->row = hysteretic_slot(tilt->pitch_degrees, tilt->row, tilt->rows);
    return true;
}
