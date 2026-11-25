#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    OPAL_DEVICE_BATTERY_SAMPLES = 288,
    OPAL_DEVICE_BATTERY_BARS = 12,
    OPAL_DEVICE_BATTERY_UNKNOWN = UINT8_MAX,
    OPAL_DEVICE_ALERT_TILT = 1u << 0,
    OPAL_DEVICE_METRONOME_BEAT = 1u << 1,
    OPAL_DEVICE_METRONOME_ACCENT = 1u << 2,
};

typedef enum {
    OPAL_DEVICE_COLOR_MENU,
    OPAL_DEVICE_COLOR_WHITE,
    OPAL_DEVICE_COLOR_RED,
    OPAL_DEVICE_COLOR_GREEN,
    OPAL_DEVICE_COLOR_BLUE,
    OPAL_DEVICE_COLOR_BLACK,
} opal_device_color_t;

typedef enum {
    OPAL_DEVICE_BATTERY_HOUR,
    OPAL_DEVICE_BATTERY_DAY,
    OPAL_DEVICE_SCREEN_WHITE,
    OPAL_DEVICE_SCREEN_RED,
    OPAL_DEVICE_SCREEN_GREEN,
    OPAL_DEVICE_SCREEN_BLUE,
    OPAL_DEVICE_SCREEN_BLACK,
    OPAL_DEVICE_SCREEN_NEXT,
    OPAL_DEVICE_SCREEN_EXIT,
    OPAL_DEVICE_TILT_10,
    OPAL_DEVICE_TILT_20,
    OPAL_DEVICE_TILT_TOGGLE,
    OPAL_DEVICE_METRO_60,
    OPAL_DEVICE_METRO_90,
    OPAL_DEVICE_METRO_120,
    OPAL_DEVICE_METRO_TOGGLE,
} opal_device_action_t;

typedef enum {
    OPAL_DEVICE_VIEW_SCREEN,
    OPAL_DEVICE_VIEW_TILT,
    OPAL_DEVICE_VIEW_METRONOME,
} opal_device_view_id_t;

/* Initialize to zero. Time inputs all use the same monotonic clock. */
typedef struct {
    uint64_t battery_bucket, tilt_since_us, metro_started_us, metro_latched_beat;
    uint8_t battery[OPAL_DEVICE_BATTERY_SAMPLES];
    uint16_t battery_index, tilt_angle;
    int16_t tilt_base_pitch, tilt_base_roll;
    uint8_t screen_color, tilt_threshold, bpm, metronome_beat;
    bool battery_ready, battery_day, tilt_valid, tilt_armed, tilt_pending, tilt_exceeded, metro_running;
} opal_device_apps_t;

typedef struct {
    uint8_t battery_percent[OPAL_DEVICE_BATTERY_BARS], screen_color, tilt_threshold;
    uint16_t tilt_angle, bpm;
    uint8_t metronome_beat;
    bool battery_day, tilt_valid, tilt_armed, tilt_exceeded, metronome_running;
} opal_device_apps_view_t;

void opal_device_battery_sample(opal_device_apps_t *apps, uint64_t now_us, int percent);
unsigned opal_device_tick(opal_device_apps_t *apps, uint64_t now_us,
                          bool angles_valid, int pitch, int roll);
void opal_device_apply(opal_device_apps_t *apps, opal_device_action_t action,
                       bool angles_valid, int pitch, int roll, uint64_t now_us);
void opal_device_leave(opal_device_apps_t *apps, opal_device_view_id_t page);
opal_device_apps_view_t opal_device_snapshot(const opal_device_apps_t *apps);
