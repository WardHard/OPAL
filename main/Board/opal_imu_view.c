#include "opal_imu_view.h"

#include <math.h>
#include <stdlib.h>
#include "esp_log.h"
#include "photo_imu.h"

enum { SAMPLE_PERIOD_US = 80000, RETRY_PERIOD_US = 2000000, MAX_FAILURES = 3 };
static const char *TAG = "opal_imu_view";
static opal_imu_view_status_t status;
static photo_gravity_t filtered;
static int64_t next_sample, retry_at;
static unsigned failures;
static bool active, imu_available, filter_valid;

static bool publish(opal_imu_view_status_t sample)
{
    const bool changed =
        sample.state != status.state || sample.angles_valid != status.angles_valid ||
        (sample.angles_valid &&
         (sample.pitch_deg != status.pitch_deg || sample.roll_deg != status.roll_deg)) ||
        abs(sample.x_mg - status.x_mg) >= 5 || abs(sample.y_mg - status.y_mg) >= 5 ||
        abs(sample.z_mg - status.z_mg) >= 5;
    if (changed) status = sample;
    return changed;
}

static bool sample_valid(photo_gravity_t sample)
{
    /* The configured accelerometer range is ±2 g on each axis. */
    return fabsf(sample.x) <= 2.0f && fabsf(sample.y) <= 2.0f && fabsf(sample.z) <= 2.0f;
}

static void update_angles(photo_gravity_t sample, opal_imu_view_status_t *out)
{
    const float magnitude_squared = sample.x * sample.x + sample.y * sample.y + sample.z * sample.z;
    /* Derive tilt only when total acceleration is consistent with gravity. */
    if (magnitude_squared < 0.75f * 0.75f || magnitude_squared > 1.25f * 1.25f) {
        filter_valid = false;
        return;
    }
    if (!filter_valid) {
        filtered = sample;
        filter_valid = true;
    } else {
        const float alpha = 0.25f;
        filtered.x += alpha * (sample.x - filtered.x);
        filtered.y += alpha * (sample.y - filtered.y);
        filtered.z += alpha * (sample.z - filtered.z);
    }
    const float transverse_squared = filtered.y * filtered.y + filtered.z * filtered.z;
    /* Roll around the sensor X axis is undefined when X aligns with gravity. */
    if (transverse_squared < 0.01f) return;
    const float radians_to_degrees = 57.2957795f;
    out->pitch_deg = (int16_t)lroundf(atan2f(-filtered.x, sqrtf(transverse_squared)) * radians_to_degrees);
    out->roll_deg = (int16_t)lroundf(atan2f(filtered.y, filtered.z) * radians_to_degrees);
    out->angles_valid = true;
}

void opal_imu_view_enter(void)
{
    if (active) return;
    status = (opal_imu_view_status_t){.state = OPAL_IMU_VIEW_STARTING};
    next_sample = retry_at = 0;
    failures = 0;
    imu_available = filter_valid = false;
    active = true;
}

bool opal_imu_view_tick(int64_t now)
{
    if (!active) return false;
    if (!imu_available) {
        if (now < retry_at) return false;
        const esp_err_t err = photo_imu_init();
        if (err != ESP_OK) {
            retry_at = now + RETRY_PERIOD_US;
            if (status.state != OPAL_IMU_VIEW_OFFLINE)
                ESP_LOGW(TAG, "BMI270 telemetry unavailable: %s", esp_err_to_name(err));
            return publish((opal_imu_view_status_t){.state = OPAL_IMU_VIEW_OFFLINE});
        }
        imu_available = true;
        next_sample = now;
        failures = 0;
    }
    if (now < next_sample) return false;
    next_sample = now + SAMPLE_PERIOD_US;

    photo_gravity_t raw;
    if (photo_imu_read_gravity(&raw) != ESP_OK || !sample_valid(raw)) {
        if (++failures < MAX_FAILURES) return false;
        ESP_LOGW(TAG, "BMI270 telemetry interrupted");
        photo_imu_recover();
        imu_available = filter_valid = false;
        retry_at = now + RETRY_PERIOD_US;
        return publish((opal_imu_view_status_t){.state = OPAL_IMU_VIEW_OFFLINE});
    }

    failures = 0;
    opal_imu_view_status_t measured = {
        .state = OPAL_IMU_VIEW_LIVE,
        .x_mg = (int16_t)lroundf(raw.x * 1000.0f),
        .y_mg = (int16_t)lroundf(raw.y * 1000.0f),
        .z_mg = (int16_t)lroundf(raw.z * 1000.0f),
    };
    update_angles(raw, &measured);
    if (status.state != OPAL_IMU_VIEW_LIVE) ESP_LOGI(TAG, "BMI270 telemetry live");
    return publish(measured);
}

void opal_imu_view_leave(void)
{
    if (!active) return;
    photo_imu_idle();
    active = false;
}

void opal_imu_view_get_status(opal_imu_view_status_t *out)
{
    if (out) *out = status;
}
