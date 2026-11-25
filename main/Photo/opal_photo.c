#include "opal_photo.h"

#include <math.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "photo_atlas.h"
#include "photo_imu.h"
#include "photo_tilt.h"

extern const uint8_t atlas_start[] asm("_binary_photo_opj_start");
extern const uint8_t atlas_end[] asm("_binary_photo_opj_end");

enum {
    SAMPLE_PERIOD_US = 10000,
    FRAME_PERIOD_US = 45000,
    INIT_RETRY_US = 2000000,
    DECODE_RETRY_US = 500000,
    NEUTRAL_SAMPLES = 24,
    SENSOR_FAILURE_LIMIT = 6
};
static const char *TAG = "opal_photo";
static photo_atlas_t atlas;
static photo_tilt_t tilt;
static photo_gravity_t neutral_sum;
static uint8_t *frame;
static uint16_t displayed_col, displayed_row;
static unsigned neutral_count, failures;
static int64_t next_sample, next_frame, next_init;
static bool frame_valid, sensor_available, reported_ready;

static void clear_capture(void)
{
    neutral_sum = (photo_gravity_t){0};
    neutral_count = 0;
}

static void capture_sample(photo_gravity_t sample)
{
    const float magnitude_squared = sample.x * sample.x + sample.y * sample.y + sample.z * sample.z;
    if (!isfinite(magnitude_squared) || magnitude_squared < .81f || magnitude_squared > 1.21f) {
        clear_capture();
        return;
    }
    neutral_sum.x += sample.x;
    neutral_sum.y += sample.y;
    neutral_sum.z += sample.z;
    if (++neutral_count != NEUTRAL_SAMPLES) return;
    const photo_gravity_t average = {
        neutral_sum.x / neutral_count,
        neutral_sum.y / neutral_count,
        neutral_sum.z / neutral_count,
    };
    if (photo_tilt_set_neutral(&tilt, average)) ESP_LOGI(TAG, "BMI270 neutral pose captured");
    clear_capture();
}

static bool decode(uint16_t col, uint16_t row)
{
    frame_valid = photo_atlas_decode(&atlas, col, row, frame, PHOTO_FRAME_BYTES);
    if (frame_valid) {
        displayed_col = col;
        displayed_row = row;
    }
    return frame_valid;
}

esp_err_t opal_photo_enter(void)
{
    if (frame) return ESP_OK;
    if (!photo_atlas_open(&atlas, atlas_start, (size_t)(atlas_end - atlas_start)))
        return ESP_ERR_INVALID_SIZE;
    frame = heap_caps_aligned_alloc(16, PHOTO_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame) {
        ESP_LOGE(TAG, "Cannot allocate %u-byte photo frame; free PSRAM: %u",
                 PHOTO_FRAME_BYTES, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return ESP_ERR_NO_MEM;
    }
    if (!decode(atlas.cols / 2, atlas.rows / 2)) {
        opal_photo_leave();
        return ESP_ERR_INVALID_RESPONSE;
    }
    next_sample = next_frame = next_init = 0;
    sensor_available = reported_ready = false;
    failures = 0;
    opal_photo_recenter();
    ESP_LOGI(TAG, "Opened %ux%u JPEG viewpoint atlas (%u bytes)",
             atlas.cols, atlas.rows, (unsigned)atlas.size);
    return ESP_OK;
}

bool opal_photo_tick(int64_t now)
{
    if (!frame) return false;
    if (!sensor_available && now >= next_init) {
        sensor_available = photo_imu_init() == ESP_OK;
        next_init = now + INIT_RETRY_US;
    }
    if (sensor_available && now >= next_sample) {
        next_sample = now + SAMPLE_PERIOD_US;
        photo_gravity_t sample;
        if (photo_imu_read_gravity(&sample) == ESP_OK) {
            failures = 0;
            if (tilt.calibrated) photo_tilt_sample(&tilt, sample);
            else capture_sample(sample);
        } else if (++failures >= SENSOR_FAILURE_LIMIT) {
            ESP_LOGW(TAG, "BMI270 samples interrupted; recentering");
            photo_imu_recover();
            sensor_available = false;
            next_init = now + INIT_RETRY_US;
            opal_photo_recenter();
        }
    }
    const bool ready = opal_photo_ready();
    bool changed = ready != reported_ready;
    reported_ready = ready;
    const uint16_t middle_col = atlas.cols / 2, middle_row = atlas.rows / 2;
    const uint16_t col = ready ? tilt.col : middle_col;
    const uint16_t row = ready ? tilt.row : middle_row;
    if (now >= next_frame && (!frame_valid || col != displayed_col || row != displayed_row)) {
        if (decode(col, row)) {
            changed = true;
            next_frame = now + FRAME_PERIOD_US;
        } else {
            ESP_LOGW(TAG, "JPEG viewpoint (%u,%u) failed; using center", col, row);
            if (col != middle_col || row != middle_row) decode(middle_col, middle_row);
            changed = true;
            next_frame = now + DECODE_RETRY_US;
        }
    }
    return changed;
}

const uint8_t *opal_photo_frame(void)
{
    return frame_valid ? frame : NULL;
}

bool opal_photo_ready(void)
{
    return sensor_available && tilt.calibrated;
}

bool opal_photo_calibrating(void)
{
    return frame && sensor_available && !tilt.calibrated;
}

void opal_photo_recenter(void)
{
    photo_tilt_reset(&tilt, atlas.cols, atlas.rows);
    clear_capture();
    failures = 0;
    next_frame = 0;
}

void opal_photo_leave(void)
{
    photo_imu_idle();
    heap_caps_free(frame);
    frame = NULL;
    frame_valid = sensor_available = reported_ready = false;
}
