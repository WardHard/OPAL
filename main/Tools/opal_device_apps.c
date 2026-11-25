#include "opal_device_apps.h"

#include <math.h>
#include <string.h>

enum {
    BATTERY_BUCKET_US = 300000000,
    TILT_DWELL_US = 250000,
    METRO_MINUTE_US = 60000000,
    TILT_DEFAULT = 10,
    BPM_DEFAULT = 90,
};

void opal_device_battery_sample(opal_device_apps_t *apps, uint64_t now_us, int percent)
{
    const uint64_t bucket = now_us / BATTERY_BUCKET_US;
    if (!apps->battery_ready) {
        memset(apps->battery, OPAL_DEVICE_BATTERY_UNKNOWN, sizeof(apps->battery));
        apps->battery_ready = true;
        apps->battery_bucket = bucket;
    } else if (bucket > apps->battery_bucket) {
        const uint64_t gap = bucket - apps->battery_bucket;
        unsigned index = apps->battery_index;
        if (gap >= OPAL_DEVICE_BATTERY_SAMPLES) {
            memset(apps->battery, OPAL_DEVICE_BATTERY_UNKNOWN, sizeof(apps->battery));
            index = 0;
        } else {
            for (unsigned skipped = 0; skipped < gap; ++skipped) {
                if (++index == OPAL_DEVICE_BATTERY_SAMPLES) index = 0;
                apps->battery[index] = OPAL_DEVICE_BATTERY_UNKNOWN;
            }
        }
        apps->battery_index = index;
        apps->battery_bucket = bucket;
    } else if (bucket < apps->battery_bucket) return;
    if (percent >= 0 && percent <= 100) apps->battery[apps->battery_index] = (uint8_t)percent;
}

static bool valid_angles(bool valid, int pitch, int roll)
{
    return valid && pitch >= -90 && pitch <= 90 && roll >= -180 && roll <= 180;
}

/* Pitch and roll describe a gravity vector. Their dot product gives inclination
 * relative to the armed orientation, including wraparound past +/-180 degrees. */
static float tilt_angle(int pitch, int roll, int base_pitch, int base_roll)
{
    const float rad = 0.01745329252f;
    const float a = pitch * rad, b = base_pitch * rad;
    float cosine = sinf(a) * sinf(b) + cosf(a) * cosf(b) * cosf((roll - base_roll) * rad);
    if (cosine > 1.0f) cosine = 1.0f;
    else if (cosine < -1.0f) cosine = -1.0f;
    return acosf(cosine) / rad;
}

static unsigned tilt_tick(opal_device_apps_t *apps, uint64_t now_us, bool valid, int pitch, int roll)
{
    apps->tilt_valid = valid_angles(valid, pitch, roll);
    if (!apps->tilt_valid) {
        apps->tilt_pending = false;
        apps->tilt_angle = 0;
        return 0;
    }
    const float angle = tilt_angle(pitch, roll, apps->tilt_armed ? apps->tilt_base_pitch : 0,
                                   apps->tilt_armed ? apps->tilt_base_roll : 0);
    apps->tilt_angle = (uint16_t)(angle + 0.5f);
    const unsigned threshold = apps->tilt_threshold ? apps->tilt_threshold : TILT_DEFAULT;
    if (!apps->tilt_armed || apps->tilt_exceeded || apps->tilt_angle < threshold) {
        apps->tilt_pending = false;
        return 0;
    }
    if (!apps->tilt_pending) {
        apps->tilt_pending = true;
        apps->tilt_since_us = now_us;
    }
    if (now_us < apps->tilt_since_us || now_us - apps->tilt_since_us < TILT_DWELL_US) return 0;
    apps->tilt_exceeded = true;
    return OPAL_DEVICE_ALERT_TILT;
}

unsigned opal_device_tick(opal_device_apps_t *apps, uint64_t now_us,
                          bool angles_valid, int pitch, int roll)
{
    unsigned events = tilt_tick(apps, now_us, angles_valid, pitch, roll);
    if (!apps->metro_running || now_us < apps->metro_started_us) return events;
    const uint32_t period = METRO_MINUTE_US / (apps->bpm ? apps->bpm : BPM_DEFAULT);
    const uint64_t beat = (now_us - apps->metro_started_us) / period;
    if (apps->metro_latched_beat != UINT64_MAX && beat <= apps->metro_latched_beat) return events;
    apps->metro_latched_beat = beat;
    apps->metronome_beat = (uint8_t)(beat % 4);
    events |= OPAL_DEVICE_METRONOME_BEAT;
    if (!apps->metronome_beat) events |= OPAL_DEVICE_METRONOME_ACCENT;
    return events;
}

static void metro_restart(opal_device_apps_t *apps, uint64_t now_us)
{
    apps->metro_started_us = now_us;
    apps->metro_latched_beat = UINT64_MAX;
    apps->metronome_beat = 0;
}

void opal_device_leave(opal_device_apps_t *apps, opal_device_view_id_t page)
{
    switch (page) {
    case OPAL_DEVICE_VIEW_SCREEN: apps->screen_color = OPAL_DEVICE_COLOR_MENU; break;
    case OPAL_DEVICE_VIEW_TILT:
        apps->tilt_armed = apps->tilt_pending = apps->tilt_exceeded = false;
        break;
    case OPAL_DEVICE_VIEW_METRONOME:
        apps->metro_running = false;
        apps->metronome_beat = 0;
        break;
    }
}

void opal_device_apply(opal_device_apps_t *apps, opal_device_action_t action,
                       bool angles_valid, int pitch, int roll, uint64_t now_us)
{
    switch (action) {
    case OPAL_DEVICE_BATTERY_HOUR:
    case OPAL_DEVICE_BATTERY_DAY:
        apps->battery_day = action == OPAL_DEVICE_BATTERY_DAY;
        break;
    case OPAL_DEVICE_SCREEN_WHITE:
    case OPAL_DEVICE_SCREEN_RED:
    case OPAL_DEVICE_SCREEN_GREEN:
    case OPAL_DEVICE_SCREEN_BLUE:
    case OPAL_DEVICE_SCREEN_BLACK:
        apps->screen_color = OPAL_DEVICE_COLOR_WHITE + (action - OPAL_DEVICE_SCREEN_WHITE);
        break;
    case OPAL_DEVICE_SCREEN_NEXT:
        apps->screen_color = apps->screen_color < OPAL_DEVICE_COLOR_BLACK ?
                             apps->screen_color + 1u : OPAL_DEVICE_COLOR_WHITE;
        break;
    case OPAL_DEVICE_SCREEN_EXIT:
        opal_device_leave(apps, OPAL_DEVICE_VIEW_SCREEN);
        break;
    case OPAL_DEVICE_TILT_10:
    case OPAL_DEVICE_TILT_20:
        if (!apps->tilt_armed) apps->tilt_threshold = action == OPAL_DEVICE_TILT_10 ? 10 : 20;
        break;
    case OPAL_DEVICE_TILT_TOGGLE:
        if (apps->tilt_armed) opal_device_leave(apps, OPAL_DEVICE_VIEW_TILT);
        else if (valid_angles(angles_valid, pitch, roll)) {
            apps->tilt_base_pitch = pitch;
            apps->tilt_base_roll = roll;
            apps->tilt_pending = false;
            apps->tilt_armed = true;
            apps->tilt_exceeded = false;
            apps->tilt_valid = true;
            apps->tilt_angle = 0;
        }
        break;
    case OPAL_DEVICE_METRO_60:
    case OPAL_DEVICE_METRO_90:
    case OPAL_DEVICE_METRO_120: {
        const uint8_t bpm = 60 + 30 * (action - OPAL_DEVICE_METRO_60);
        if ((apps->bpm ? apps->bpm : BPM_DEFAULT) != bpm) {
            apps->bpm = bpm;
            if (apps->metro_running) metro_restart(apps, now_us);
        }
        break;
    }
    case OPAL_DEVICE_METRO_TOGGLE:
        if (apps->metro_running) opal_device_leave(apps, OPAL_DEVICE_VIEW_METRONOME);
        else {
            apps->metro_running = true;
            metro_restart(apps, now_us);
        }
        break;
    }
}

opal_device_apps_view_t opal_device_snapshot(const opal_device_apps_t *apps)
{
    opal_device_apps_view_t view = {
        .screen_color = apps->screen_color,
        .tilt_threshold = apps->tilt_threshold ? apps->tilt_threshold : TILT_DEFAULT,
        .tilt_angle = apps->tilt_angle,
        .bpm = apps->bpm ? apps->bpm : BPM_DEFAULT,
        .metronome_beat = apps->metronome_beat,
        .battery_day = apps->battery_day,
        .tilt_valid = apps->tilt_valid,
        .tilt_armed = apps->tilt_armed,
        .tilt_exceeded = apps->tilt_exceeded,
        .metronome_running = apps->metro_running,
    };
    memset(view.battery_percent, OPAL_DEVICE_BATTERY_UNKNOWN, sizeof(view.battery_percent));
    if (!apps->battery_ready) return view;
    const unsigned bins = apps->battery_day ? OPAL_DEVICE_BATTERY_SAMPLES / OPAL_DEVICE_BATTERY_BARS : 1;
    unsigned sample = apps->battery_index;
    for (unsigned remaining = OPAL_DEVICE_BATTERY_BARS; remaining > 0; --remaining) {
        uint8_t recent = OPAL_DEVICE_BATTERY_UNKNOWN;
        for (unsigned i = 0; i < bins; ++i) {
            if (recent == OPAL_DEVICE_BATTERY_UNKNOWN) recent = apps->battery[sample];
            sample = sample ? sample - 1u : OPAL_DEVICE_BATTERY_SAMPLES - 1u;
        }
        view.battery_percent[remaining - 1u] = recent;
    }
    return view;
}
