#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    OPAL_IMU_VIEW_STARTING,
    OPAL_IMU_VIEW_LIVE,
    OPAL_IMU_VIEW_OFFLINE
} opal_imu_view_state_t;

typedef struct {
    opal_imu_view_state_t state;
    /* BMI270 sensor axes, measured in milli-g. */
    int16_t x_mg, y_mg, z_mg;
    /* Gravity-derived tilt, not a gyroscope estimate. */
    int16_t pitch_deg, roll_deg;
    bool angles_valid;
} opal_imu_view_status_t;

/* Foreground application task only. Leave photo mode before entering this
 * view, and leave this view before starting photo mode. */
void opal_imu_view_enter(void);
bool opal_imu_view_tick(int64_t now);
void opal_imu_view_leave(void);
void opal_imu_view_get_status(opal_imu_view_status_t *out);
