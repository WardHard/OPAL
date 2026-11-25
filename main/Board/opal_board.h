#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "opal_keys.h"
#include "opal_rgb_panel.h"
#include "opal_board_power.h"

typedef enum {
    OPAL_INDICATOR_IDLE, OPAL_INDICATOR_BUSY, OPAL_INDICATOR_ERROR,
    OPAL_INDICATOR_SLEEP
} opal_indicator_t;

typedef struct {
    bool touch_down;
    bool touch_pressed;
    uint16_t touch_x, touch_y;
    opal_key_event_t user_key;
    opal_key_event_t power_key;
    bool card_present;
} opal_board_input_t;

typedef struct {
    bool touch_ready, pmic_ready, rtc_ready, imu_ready;
    bool battery_present, charging, card_present, usb_present;
    int battery_percent;
    uint16_t battery_mv;
    bool time_valid;
    uint8_t hour, minute, second;
    uint8_t touch_id, imu_id;
} opal_board_status_t;

/* All functions are called by the application task. No background task. */
esp_err_t opal_board_init(void);
void opal_board_poll(opal_board_input_t *input, bool counter_mode);
void opal_board_get_status(opal_board_status_t *status);
void opal_board_feedback(void);
/* Explicit one-shot audition. Same volume (0–100%) and frequency (200–10000 Hz)
 * limits as normal feedback. Plays even when routine feedback is muted. */
void opal_board_feedback_preview(uint8_t volume, uint16_t frequency_hz);
void opal_board_set_sound(bool enabled, uint8_t volume, uint16_t frequency_hz);
/* Set the user's heartbeat brightness ceiling (0–100%). */
void opal_board_set_heartbeat(uint8_t brightness);
/* Continuous model outputs, 0–127. The status pixel is independent. */
void opal_board_set_heartbeat_activity(uint8_t activity, uint8_t reply);
void opal_board_report_heartbeat(void);
void opal_board_set_rgb_pixel(unsigned index, const opal_rgb_pixel_t *pixel);
void opal_board_set_rgb_model(opal_rgb_color_t color);
void opal_board_set_indicator(opal_indicator_t state);
/* Acquire the existing 3.3 V TF supply before initializing the SD host.
 * Release after closing the file system and host. Leaves a pre-enabled shared
 * rail on and preserves its voltage. A failed release can be retried. */
esp_err_t opal_board_set_tf_power(bool enabled);
/* Only explicit caller request powers off. */
esp_err_t opal_board_shutdown(void);
