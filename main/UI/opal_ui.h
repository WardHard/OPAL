#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "opal_pet_hd_cache.h"
#include "opal_mini_apps.h"
#include "opal_rgb_panel.h"
#include "opal_engineering.h"
#include "opal_device_apps.h"
#include "opal_smart_home.h"

typedef enum {
    OPAL_UI_HOME,
    OPAL_UI_TOOLS,
    OPAL_UI_I2C,
    OPAL_UI_I2C_PINS,
    OPAL_UI_I2C_RESULTS,
    OPAL_UI_I2C_REGISTER,
    OPAL_UI_I2C_EDIT,
    OPAL_UI_I2C_CONFIRM,
    OPAL_UI_GPIO,
    OPAL_UI_GPIO_PICK,
    OPAL_UI_GPIO_LEVEL,
    OPAL_UI_GPIO_CONFIRM,
    OPAL_UI_GPIO_STATE,
    OPAL_UI_PWM,
    OPAL_UI_PWM_CONFIRM,
    OPAL_UI_STATUS,
    OPAL_UI_SENSORS,
    OPAL_UI_DIAGNOSTICS,
    OPAL_UI_SETTINGS,
    OPAL_UI_TF,
    OPAL_UI_FEEDBACK,
    OPAL_UI_SHORTCUTS,
    OPAL_UI_LAB,
    OPAL_UI_LAB_MORE,
    OPAL_UI_IMU,
    OPAL_UI_IDLE,
    OPAL_UI_PHOTO,
    OPAL_UI_UART,
    OPAL_UI_POWER,
    OPAL_UI_POWER_CONFIRM,
    OPAL_UI_UART_PACKET,
    OPAL_UI_DISPLAY,
    OPAL_UI_QUICK,
    OPAL_UI_APPS,
    OPAL_UI_APPS_TOOLS,
    OPAL_UI_APPS_MORE,
    OPAL_UI_STOPWATCH,
    OPAL_UI_COUNTER,
    OPAL_UI_FOCUS,
    OPAL_UI_COIN,
    OPAL_UI_SMART_HOME,
    OPAL_UI_DAP,
    OPAL_UI_STLINK,
    OPAL_UI_WCHLINK,
    OPAL_UI_RGB_PANEL,
    OPAL_UI_RATE_EDIT,
    OPAL_UI_FREQCALC,
    OPAL_UI_FREQCALC_EDIT,
    OPAL_UI_ENGINEERING_APPS,
    OPAL_UI_PIN_GUIDE,
    OPAL_UI_UNITS,
    OPAL_UI_BASES,
    OPAL_UI_RESISTOR,
    OPAL_UI_OHM,
    OPAL_UI_DEVICE_APPS,
    OPAL_UI_BATTERY_TREND,
    OPAL_UI_SCREEN_TEST,
    OPAL_UI_TILT_ALARM,
    OPAL_UI_METRONOME,
    OPAL_UI_PET_GUIDE
} opal_ui_page_t;

typedef enum {
    OPAL_UI_NONE,
    OPAL_UI_NAV,
    OPAL_UI_I2C_APPLY,
    OPAL_UI_I2C_START,
    OPAL_UI_I2C_SCAN,
    OPAL_UI_I2C_CANCEL,
    OPAL_UI_I2C_READ,
    OPAL_UI_I2C_WRITE,
    OPAL_UI_GPIO_INPUT,
    OPAL_UI_GPIO_LOW,
    OPAL_UI_GPIO_HIGH,
    OPAL_UI_GPIO_TOGGLE,
    OPAL_UI_PWM_APPLY,
    OPAL_UI_RELEASE,
    OPAL_UI_RELEASE_PIN,
    OPAL_UI_BRIGHTNESS,
    OPAL_UI_SOUND,
    OPAL_UI_FEEDBACK_CONFIG,
    OPAL_UI_FEEDBACK_TEST,
    OPAL_UI_REPLAY,
    OPAL_UI_MASCOT,
    OPAL_UI_TF_TOGGLE,
    OPAL_UI_PHOTO_RECENTER,
    OPAL_UI_UART_OPEN,
    OPAL_UI_UART_CLOSE,
    OPAL_UI_UART_SEND,
    OPAL_UI_POWER_ENABLE,
    OPAL_UI_POWER_DISABLE,
    OPAL_UI_UART_SEND_PACKET,
    OPAL_UI_MINI_ACTION,
    OPAL_UI_SMART_TOGGLE,
    OPAL_UI_SMART_REFRESH,
    OPAL_UI_RGB_UPDATE,
    OPAL_UI_DEVICE_ACTION,
    OPAL_UI_PWM_RELEASE,
    OPAL_UI_PREVIEW_THUMB,
    OPAL_UI_PREVIEW_REACH,
    OPAL_UI_PREVIEW_YAWN,
    OPAL_UI_PREVIEW_INTERACTION
} opal_ui_action_t;

enum { OPAL_UI_UART_RX_BYTES = 12, OPAL_UI_UART_TX_BYTES = 16, OPAL_UI_POWER_RAILS = 2 };
enum { OPAL_UI_PET_HAIR_UNITS = 5 };

typedef struct {
    uint8_t gaze_patch, gaze_mix;
    uint8_t next_eye, eye_mix, next_mouth, mouth_mix;
    uint8_t brow_patch, brow_mix;
    bool tactile, projected_gaze;
} opal_ui_pet_motion_t;

typedef struct {
    opal_ui_page_t page;
    uint8_t brightness, sound_volume, heartbeat_level;
    uint16_t sound_hz, auto_sleep_s;
    bool sound;
    bool card_present, i2c_ready, scanning, register_valid;
    bool tf_enabled, tf_card_online, tf_mounted, tf_root_count_complete;
    bool tf_loading, photo_loading;
    uint8_t loading_phase;
    uint64_t tf_capacity_bytes;
    uint32_t tf_root_entries;
    char tf_error[44];
    opal_ui_page_t tf_back;
    uint8_t sda_pin, scl_pin, address, reg, value, scan_next;
    uint8_t active_sda, active_scl;
    bool fast_i2c;
    uint8_t found[16], found_count;
    uint8_t pin, pin_owner[8], pin_level[8], gpio_output_mask, gpio_input_mask;
    uint32_t pwm_hz, active_pwm_hz, active_pwm_requested_hz;
    uint8_t duty, active_pwm_pin, active_pwm_duty;
    bool touch_ready, pmic_ready, rtc_ready, imu_ready, battery_present, charging, usb_present;
    bool imu_live, imu_valid, imu_angles_valid;
    int16_t accel_mg[3], pitch_deg, roll_deg;
    uint32_t uptime_s, draw_errors, psram_largest, dma_largest;
    uint32_t pet_rate_tenths, pet_draw_us, pet_infer_us, te_timeouts, dma_timeouts;
    uint8_t active_io_count;
    int battery_percent;
    uint16_t battery_mv;
    char clock[22], message[72];
    bool idle_blink_closed, photo_ready;
    uint8_t pet_pose, pet_action, pet_effect;
    uint8_t pet_clip;
    int8_t pet_dx, pet_dy, pet_scale;
    int8_t pet_hair; /* OPAL_UI_PET_HAIR_UNITS per source pixel. */
    uint8_t pet_patch, pet_mouth;
    opal_ui_pet_motion_t pet_motion;
    uint16_t pet_interactions;
    uint32_t pet_preview_mask;
    uint8_t pet_guide_tab, pet_preview_action;
    uint8_t pet_map_region;
    bool pet_guide_map;
    opal_pet_hd_view_t pet_hd;
    uint8_t found_page, edit_field, edit_value, edit_digits;
    bool pick_scl, output_high;
    uint8_t drag;
    opal_ui_page_t imu_back, photo_back, feedback_back, uart_back;
    opal_ui_page_t settings_back, status_back, quick_back;
    uint32_t uart_baud, uart_active_baud, rate_edit_value;
    uint8_t uart_preset;
    bool rate_edit_uart, rate_edit_replace;
    uint64_t freqcalc_hz_n, freqcalc_hz_d;
    char freqcalc_entry[11];
    uint8_t freqcalc_freq_unit, freqcalc_time_unit;
    bool freqcalc_period, freqcalc_replace;
    bool uart_open, uart_faulted;
    uint32_t uart_rx_total, uart_tx_total;
    uint8_t uart_rx_length, uart_rx[OPAL_UI_UART_RX_BYTES];
    uint8_t uart_tx_length, uart_tx_bytes[OPAL_UI_UART_TX_BYTES], uart_tx_nibble;
    bool uart_tx_half;
    uint8_t power_rail, power_select[OPAL_UI_POWER_RAILS];
    uint8_t power_valid_mask, power_enabled_mask;
    uint16_t power_mv[OPAL_UI_POWER_RAILS];
    opal_ui_page_t tools_back, tool_app_back, power_back;
    opal_mini_action_t mini_action;
    opal_mini_view_t mini;
    opal_rgb_pixel_t rgb_pixels[2];
    uint8_t rgb_selected;
    opal_engineering_view_t engineering;
    opal_device_apps_view_t devices;
    opal_device_action_t device_action;
    opal_smart_home_view_t smart;
    const char *dap_status;
} opal_ui_model_t;

typedef struct {
    opal_ui_page_t page;
    uint16_t first_x, first_y, x, y, travel;
    bool active, slider;
} opal_ui_contact_t;

void opal_ui_model_init(opal_ui_model_t *model);
uint32_t opal_ui_uart_baud(const opal_ui_model_t *model);
uint16_t opal_ui_power_target_mv(const opal_ui_model_t *model);
/* The first sample of a gesture must begin in this area of the pet page. */
bool opal_ui_pet_touch(uint16_t x, uint16_t y);
bool opal_ui_pet_eye_hit(const opal_ui_model_t *presented, uint16_t x, uint16_t y);
opal_ui_action_t opal_ui_touch(opal_ui_model_t *model, uint16_t x, uint16_t y);
/* Call only for continued samples of the same touch, after opal_ui_touch. */
opal_ui_action_t opal_ui_drag(opal_ui_model_t *model, uint16_t x, uint16_t y);
/* Navigation and buttons commit on release. Sliders stream from the first sample. */
opal_ui_action_t opal_ui_contact(opal_ui_model_t *model, opal_ui_contact_t *contact,
                                bool pressed, bool down, uint16_t x, uint16_t y);
esp_err_t opal_ui_render(const opal_ui_model_t *model);
/* previous is the last successfully presented model, or NULL after an
 * interruption. Pet refreshes may use a full-width subset of panel rows.
 */
esp_err_t opal_ui_render_pet_region(const opal_ui_model_t *model, const opal_ui_model_t *previous);
/* Use between two spinning coin frames with unchanged clock and controls. */
esp_err_t opal_ui_render_coin_region(const opal_ui_model_t *model);
/* The photo frame is already composed at LCD size in high-byte-first RGB565. */
esp_err_t opal_ui_render_with_background(const opal_ui_model_t *model, const uint8_t *rgb565_be_frame);
