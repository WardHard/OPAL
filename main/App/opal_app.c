#include "opal_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ScreenDriver.h"
#include "opal_board.h"
#include "opal_imu_view.h"
#include "opal_boot.h"
#include "opal_photo.h"
#include "opal_tools.h"
#include "opal_hw_probe.h"
#include "opal_tf.h"
#include "opal_pet.h"
#include "opal_pet_interactions.h"
#include "opal_pet_action_frames.h"
#include "opal_pet_motion.h"
#include "opal_pet_follow.h"
#include "opal_pet_face.h"
#include "opal_pet_appearance.h"
#include "opal_pet_live.h"
#include "opal_pet_live_brow.h"
#include "opal_pet_tactile.h"
#include "opal_pet_hd_cache.h"
#include "opal_pet_expression.h"
#include "opal_pet_idle.h"
#include "opal_idle_cue.h"
#include "opal_idle_long_head.h"
#include "opal_board_power.h"
#include "opal_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "opal";
static opal_ui_model_t s_ui;
static opal_mini_apps_t s_mini_apps;
static opal_device_apps_t s_device_apps;
static int64_t s_coin_last_us;
static int64_t s_coin_first_frame_us, s_coin_last_frame_us;
static unsigned s_coin_frames;
static bool s_lcd_coin_spinning;
static char s_lcd_coin_clock[5];
static opal_smart_home_t s_smart_home;
static opal_ui_model_t s_lcd_pet;
static bool s_lcd_pet_valid;
static uint8_t s_lcd_yaw_reversal_pose;
static int64_t s_lcd_yaw_reversal_us;
static opal_board_input_t s_animation_input;
static bool s_screen_off;
static bool s_nvs_ready;
static bool s_scan_running;
static int64_t s_save_after;
static int64_t s_last_tap;
static int64_t s_shutdown_deadline;
static uint8_t s_panel_level = SCREEN_NORMAL_BRIGHTNESS;
static bool s_black_redraw;
static bool s_photo_entered;
static bool s_imu_entered;
static bool s_tf_pads_reserved;
static bool s_tf_power_claimed;
static uint32_t s_draw_errors;
static int64_t s_last_activity;
static opal_pet_t s_pet;
static opal_pet_region_t s_interaction_region;
static int64_t s_interaction_eye_us;
static opal_pet_follow_t s_follow;
static int64_t s_follow_next, s_follow_last, s_diag_follow_start;
static bool s_follow_contact, s_follow_active;
static opal_pet_appearance_t s_appearance;
static int64_t s_appearance_next, s_diag_art_start;
static uint8_t s_appearance_action;
static unsigned s_diag_art_shown;
static opal_pet_live_t s_live;
static opal_pet_live_brow_t s_live_brow;
static bool s_ambient_brow_selected;
static opal_pet_tactile_t s_tactile;
static struct {
    int64_t entered, last_contact, last_tick, next, mesh_candidate_since;
    int64_t touch_started, touch_released, sweep_until;
    int16_t touch_x, touch_y, origin_x, origin_y;
    int8_t style, velocity_x, velocity_y, ambient_head_x, ambient_head_y, sweep_head_x, sweep_head_y;
    bool tactile_down;
    uint8_t accent, last_action, mesh_candidate, mesh_pose;
} s_live_clock;
static struct {
    int64_t last_us;
    uint64_t draw_us, idle_span_us;
    uint64_t infer_us;
    uint64_t scan_te_us, scan_dma_us, scan_submit_us, scan_bytes;
    uint32_t scan_strips;
    uint32_t infer_ticks, max_infer_us;
    uint32_t steps, frames, idle_intervals, combined, blinks, max_draw_us, mesh_switches;
    uint32_t half_views, half_to_outer, half_to_front, min_half_us, max_half_us;
    uint32_t shown_blinks, min_blink_gap_ms, min_blink_ms, max_blink_ms;
    uint32_t ambient_brow_frames, home_frames, arm_frames;
    int64_t half_presented_us, blink_start_us;
    int64_t legacy_blink_start_us;
    uint8_t half_pose, ambient_brow_peak;
    uint8_t mesh_seen, mesh_rendered;
    uint8_t legacy_lid, legacy_pose;
    uint8_t legacy_gap_lid, legacy_gap_pose;
    bool closed, blink_presented, blink_needs_reopen;
    bool legacy_closed, legacy_half, legacy_gap_half;
} s_live_perf;
static int64_t s_power_refresh;
static opal_pet_expression_t s_expression;
static const uint16_t arm_hold_ms[] = {42, 49, 58, 0, 58, 52, 48};
static const uint16_t yawn_lower_ms[] = {78, 69, 57};
typedef struct {
    uint8_t first, count, peak;
    uint8_t poses[OPAL_PET_HD_INTERACTION_MAX_CELS];
    uint16_t hold_ms[OPAL_PET_HD_INTERACTION_MAX_CELS];
} action_clip_t;
static const action_clip_t action_clips[OPAL_INTERACTION_DOWN + 1] = OPAL_ACTION_FRAME_ENTRIES;

static unsigned action_clip_pose(const action_clip_t *clip, unsigned frame)
{
    return clip->poses[0] ? clip->poses[frame] : clip->first + frame;
}

static bool action_clip_available(const action_clip_t *clip, unsigned poses)
{
    if (clip->count > OPAL_PET_HD_INTERACTION_MAX_CELS || clip->peak + 1U >= clip->count)
        return false;
    if (!clip->poses[0])
        return clip->count <= OPAL_PET_HD_INTERACTION_CELS && clip->first + clip->count <= poses;
    unsigned previous = 0;
    for (unsigned i = 0; i < clip->count; ++i) {
        const unsigned pose = clip->poses[i];
        if (pose < OPAL_PET_HD_INTERACTION_FIRST || pose >= poses || pose == previous) return false;
        previous = pose;
    }
    return true;
}
static const char *const action_names[OPAL_INTERACTION_COUNT] = {
    [OPAL_INTERACTION_CROWN_SMILE] = "crown-smile",
    [OPAL_INTERACTION_EYE_AVOID] = "eye-avoid",
    [OPAL_INTERACTION_LEFT_SHY] = "left-shy",
    [OPAL_INTERACTION_RIGHT_PUFF] = "right-puff",
    [OPAL_INTERACTION_NOD] = "nod",
    [OPAL_INTERACTION_TILT] = "tilt",
    [OPAL_INTERACTION_RIBBON_LOOK] = "ribbon-look",
    [OPAL_INTERACTION_WAVE] = "wave",
    [OPAL_INTERACTION_HEART] = "finger-heart",
    [OPAL_INTERACTION_FIST] = "fist",
    [OPAL_INTERACTION_POINT] = "point",
    [OPAL_INTERACTION_CLAP] = "clap",
    [OPAL_INTERACTION_UP] = "look-up",
    [OPAL_INTERACTION_DOWN] = "look-down",
    [OPAL_INTERACTION_THUMB] = "thumb",
    [OPAL_INTERACTION_REACH] = "reach",
    [OPAL_INTERACTION_YAWN] = "yawn",
};
enum {
    ARM_FRAMES = sizeof(arm_hold_ms) / sizeof(arm_hold_ms[0]), ARM_PEAK = 3,
    YAWN_PREVIEW_MS = 560, YAWN_COVER_MIN_MS = 350,
    ARM_INTERRUPTED_HOLD_MS = 60, ARM_NEUTRAL_RETRY_US = 550000,
};
_Static_assert(sizeof(yawn_lower_ms) / sizeof(yawn_lower_ms[0]) == ARM_FRAMES - ARM_PEAK - 1,
               "yawn recovery timing must cover every lowering frame");
_Static_assert(OPAL_PET_HD_YAWN_LOWER - OPAL_PET_HD_YAWN_LIFT + 1 == ARM_FRAMES &&
               OPAL_PET_HD_THUMB_LOWER - OPAL_PET_HD_THUMB_LIFT + 1 == ARM_FRAMES &&
               OPAL_PET_HD_REACH_LOWER - OPAL_PET_HD_REACH_LIFT + 1 == ARM_FRAMES,
               "arm clips need consecutive lift, approach, hold and lowering poses");
static struct {
    const action_clip_t *clip;
    int64_t deadline, hold_until;
    uint16_t peak_ms;
    uint8_t first_pose, frame, frame_count, peak_frame;
    bool entering, returning, reverse, interrupted, recovering;
} s_arm;
static int64_t s_arm_resume_us;
static struct {
    int64_t next, anchor, last_cue;
    uint8_t previous;
} s_arm_idle;
static opal_idle_cue_t s_idle_cue;
static struct {
    int64_t deadline;
    uint32_t blinks;
    uint8_t action, visible, frame_change;
} s_idle_demo;
static struct {
    int64_t last_yawn_us, sampled_tick;
    opal_idle_long_t head;
    int8_t previous_gaze;
    uint8_t previous_smile, phase, action, visible, frame_change;
} s_late_idle;
static const unsigned power_channels[OPAL_UI_POWER_RAILS] = {
    OPAL_BOARD_POWER_DCDC3, OPAL_BOARD_POWER_DCDC4,
};
static uint8_t s_pet_demo_next, s_pet_demo_repeat;
static int64_t s_pet_demo_at;
static char s_diag_line[24];
static uint8_t s_diag_length;
static bool s_diag_overflow;
static const struct {
    const char *name;
    int16_t x, y, dx, dy;
    uint16_t hold_ms;
    uint16_t turn_ms, center_ms;
    int8_t bend;
    int16_t final_dx, final_dy;
    uint8_t eye_presses;
} touch_demo_events[] = {
    {"crown", 225, 97, 0, 0, 740, 0, 0, 0, 0, 0, 0},
    {"eye", 269, 215, 0, 0, 150, 0, 0, 0, 0, 0, 0},
    {"left-cheek", 189, 252, 0, 0, 150, 0, 0, 0, 0, 0, 0},
    {"right-cheek", 274, 252, 0, 0, 150, 0, 0, 0, 0, 0, 0},
    {"ribbon", 322, 184, 0, 0, 175, 0, 0, 0, 0, 0, 0},
    {"fast-left", 337, 237, -213, 0, 145, 0, 0, 0, 0, 0, 0},
    {"fast-right", 124, 237, 213, 0, 145, 0, 0, 0, 0, 0, 0},
    {"slow-left", 337, 237, -213, 0, 850, 0, 0, 0, 0, 0, 0},
    {"slow-right", 124, 237, 213, 0, 850, 0, 0, 0, 0, 0, 0},
    {"fast-up", 230, 314, 0, -170, 165, 0, 0, 0, 0, 0, 0},
    {"fast-down", 230, 144, 0, 170, 165, 0, 0, 0, 0, 0, 0},
    {"slow-up", 230, 314, 0, -170, 850, 0, 0, 0, 0, 0, 0},
    {"slow-down", 230, 144, 0, 170, 850, 0, 0, 0, 0, 0, 0},
    {"short-left", 278, 232, -95, 0, 640, 0, 0, 0, 0, 0, 0},
    {"short-right", 182, 232, 95, 0, 640, 0, 0, 0, 0, 0, 0},
    {"center-left", 230, 232, -112, 0, 1170, 400, 800, -19, 0, 0, 0},
    {"center-right", 230, 230, 111, 0, 1180, 385, 808, 20, 0, 0, 0},
    {"center-up", 226, 230, 0, -98, 1190, 411, 806, 18, 0, 0, 0},
    {"center-down", 231, 229, 0, 101, 1180, 392, 803, -17, 0, 0, 0},
    {"reverse-left", 238, 215, 92, 0, 1590, 660, 1240, 15, -112, 0, 0},
    {"reverse-down", 230, 239, 0, -121, 1570, 640, 1190, 17, 0, 105, 0},
    {"rapid-eye", 269, 216, 0, 0, 2760, 0, 0, 0, 0, 0, 9},
    {"held-eye", 269, 216, 0, 0, 2350, 0, 0, 0, 0, 0, 1},
    {"circle-cw", 230, 228, 30, 25, 580, 0, 0, 0, 0, 0, 0},
    {"circle-ccw", 237, 239, 23, 34, 415, 0, 0, 0, 0, 0, 0},
};
enum { TOUCH_DEMO_CIRCLE_CW = sizeof(touch_demo_events) / sizeof(touch_demo_events[0]) - 2 };
static struct {
    int64_t next_us, started_us;
    int64_t last_eye_closure_us;
    uint64_t poses, response_poses;
    uint32_t frames;
    unsigned event, held_ms;
    uint8_t lid_min, smile_max, shift_max, scale_max;
    int8_t brow, gaze_x, gaze_y;
    uint16_t view_ms[20];
    uint16_t eye_lead_ms;
    uint16_t eye_min_gap_ms;
    uint8_t eye_lead_view, eye_lead_mix;
    uint8_t eye_presses, eye_closures;
    uint8_t view_id[20], view_count;
    bool view_overflow;
    bool down, endpoint;
    opal_pet_action_t action;
} s_touch_demo;
static struct {
    int64_t ready_us, started_us;
    uint16_t cels, x, y;
    uint8_t action, passed, gesture, region, selected;
    bool down, neutral, live_seen, live_neutral;
} s_motion_demo;
static struct {
    int64_t first_us, last_us;
    uint32_t frames, draw_us, longest_us, errors;
    opal_pet_action_t action;
} s_pet_perf;

static unsigned pet_rate_tenths(void)
{
    return s_live_perf.idle_span_us ?
           (unsigned)(10000000ULL * s_live_perf.idle_intervals / s_live_perf.idle_span_us) : 0;
}

static void message(const char *operation, esp_err_t result)
{
    snprintf(s_ui.message, sizeof(s_ui.message), "%s: %s", operation, esp_err_to_name(result));
    if (result == ESP_OK) ESP_LOGI(TAG, "%s", s_ui.message);
    else ESP_LOGW(TAG, "%s", s_ui.message);
    opal_board_set_indicator(result == ESP_OK ? OPAL_INDICATOR_IDLE : OPAL_INDICATOR_ERROR);
}

static void settings_load(void)
{
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Settings unavailable: %s (using defaults)", esp_err_to_name(err));
        return;
    }
    s_nvs_ready = true;
    nvs_handle_t handle;
    if (nvs_open("opal", NVS_READONLY, &handle) != ESP_OK) return;
    uint8_t value;
    if (nvs_get_u8(handle, "brightness", &value) == ESP_OK && value >= 8)
        s_ui.brightness = value;
    if (nvs_get_u8(handle, "sound", &value) == ESP_OK) s_ui.sound = value != 0;
    if (nvs_get_u8(handle, "volume", &value) == ESP_OK && value <= 100)
        s_ui.sound_volume = value;
    if (nvs_get_u8(handle, "heartbeat", &value) == ESP_OK && value <= 100)
        s_ui.heartbeat_level = value;
    uint16_t setting;
    if (nvs_get_u16(handle, "beep_hz", &setting) == ESP_OK && setting >= 400 && setting <= 4000)
        s_ui.sound_hz = setting;
    if (nvs_get_u16(handle, "sleep_s", &setting) == ESP_OK &&
        (setting == 0 || setting == 30 || setting == 60 || setting == 120))
        s_ui.auto_sleep_s = setting;
    (void)nvs_get_u16(handle, "pet_visits", &s_ui.pet_interactions);
    uint32_t rgb;
    if (nvs_get_u32(handle, "rgb_1", &rgb) == ESP_OK) (void)opal_rgb_unpack(rgb, &s_ui.rgb_pixels[0]);
    if (nvs_get_u32(handle, "rgb_2", &rgb) == ESP_OK) (void)opal_rgb_unpack(rgb, &s_ui.rgb_pixels[1]);
    nvs_close(handle);
}

static void settings_save(void)
{
    if (!s_save_after || esp_timer_get_time() < s_save_after) return;
    s_save_after = 0;
    if (!s_nvs_ready) return;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("opal", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, "brightness", s_ui.brightness);
        if (err == ESP_OK) err = nvs_set_u8(handle, "sound", s_ui.sound);
        if (err == ESP_OK) err = nvs_set_u8(handle, "volume", s_ui.sound_volume);
        if (err == ESP_OK) err = nvs_set_u8(handle, "heartbeat", s_ui.heartbeat_level);
        if (err == ESP_OK) err = nvs_set_u16(handle, "beep_hz", s_ui.sound_hz);
        if (err == ESP_OK) err = nvs_set_u16(handle, "sleep_s", s_ui.auto_sleep_s);
        if (err == ESP_OK) err = nvs_set_u16(handle, "pet_visits", s_ui.pet_interactions);
        if (err == ESP_OK) err = nvs_set_u32(handle, "rgb_1", opal_rgb_pack(&s_ui.rgb_pixels[0]));
        if (err == ESP_OK) err = nvs_set_u32(handle, "rgb_2", opal_rgb_pack(&s_ui.rgb_pixels[1]));
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "Settings save: %s", esp_err_to_name(err));
}

static void power_model_refresh(void)
{
    const int64_t now = esp_timer_get_time();
    if (now < s_power_refresh) return;
    s_power_refresh = now + 300000;
    const bool ready = opal_board_power_ready();
    uint8_t valid = 0, enabled = s_ui.power_enabled_mask;
    for (unsigned rail = 0; rail < OPAL_UI_POWER_RAILS; ++rail) {
        opal_board_power_t status;
        if (opal_board_power_get(power_channels[rail], &status) != ESP_OK) continue;
        if (ready || status.enabled) valid |= 1U << rail;
        if (status.enabled) enabled |= 1U << rail;
        else enabled &= ~(1U << rail);
        s_ui.power_mv[rail] = status.mv;
    }
    s_ui.power_valid_mask = valid;
    s_ui.power_enabled_mask = enabled;
}

static void uart_model_refresh(void)
{
    opal_uart_status_t uart = {0};
    (void)opal_tools_uart_snapshot(&uart);
    s_ui.uart_open = uart.open;
    s_ui.uart_active_baud = uart.open ? uart.baud : 0U;
    s_ui.uart_faulted = uart.faulted;
    s_ui.uart_rx_total = uart.rx_total;
    s_ui.uart_tx_total = uart.tx_total;
    const uint8_t size = uart.rx_length < OPAL_UI_UART_RX_BYTES ? uart.rx_length : OPAL_UI_UART_RX_BYTES;
    s_ui.uart_rx_length = size;
    memcpy(s_ui.uart_rx, uart.rx + uart.rx_length - size, size);
}

static bool mini_page_active(opal_ui_page_t page)
{
    return page == OPAL_UI_STOPWATCH || page == OPAL_UI_COUNTER ||
           page == OPAL_UI_FOCUS || page == OPAL_UI_COIN;
}

static void model_refresh(void)
{
    opal_tools_status_t tools;
    opal_board_status_t board;
    opal_tools_get_status(&tools);
    opal_board_get_status(&board);
    if (s_ui.page == OPAL_UI_PET_GUIDE) {
        uint32_t mask = 0;
        const unsigned poses = opal_pet_hd_cache_pose_count();
        if (poses > OPAL_PET_HD_YAWN_LOWER) mask |= 1U << OPAL_INTERACTION_YAWN;
        if (poses > OPAL_PET_HD_THUMB_LOWER) mask |= 1U << OPAL_INTERACTION_THUMB;
        if (poses > OPAL_PET_HD_REACH_LOWER) mask |= 1U << OPAL_INTERACTION_REACH;
        if (opal_pet_hd_cache_interactions_ready()) {
            for (unsigned i = OPAL_INTERACTION_CROWN_SMILE; i <= OPAL_INTERACTION_DOWN; ++i)
                if (action_clip_available(&action_clips[i], poses))
                    mask |= 1U << i;
        }
        s_ui.pet_preview_mask = mask;
    }
    if (mini_page_active(s_ui.page))
        s_ui.mini = opal_mini_snapshot(&s_mini_apps, (uint64_t)esp_timer_get_time());
    if (s_ui.page == OPAL_UI_SMART_HOME)
        s_ui.smart = opal_smart_home_view(&s_smart_home, esp_timer_get_time());
#ifdef CONFIG_OPAL_DAP_PROBE
    if (s_ui.page == OPAL_UI_DAP) s_ui.dap_status = opal_tools_dap_status();
#endif
    if (s_ui.page == OPAL_UI_UART || s_ui.page == OPAL_UI_UART_PACKET) uart_model_refresh();
    if (s_ui.page == OPAL_UI_POWER || s_ui.page == OPAL_UI_POWER_CONFIRM || s_ui.power_enabled_mask)
        power_model_refresh();
    s_ui.card_present = tools.card_present;
    s_ui.i2c_ready = tools.i2c_sda != 0 && !tools.i2c_faulted;
    s_ui.active_sda = tools.i2c_sda;
    s_ui.active_scl = tools.i2c_scl;
    s_ui.active_pwm_pin = tools.pwm_pin;
    s_ui.active_pwm_hz = tools.pwm_hz;
    s_ui.active_pwm_requested_hz = tools.pwm_requested_hz;
    s_ui.active_pwm_duty = tools.pwm_duty;
    s_ui.scanning = tools.scanning;
    s_ui.scan_next = tools.scan_next;
    s_ui.gpio_input_mask = 0;
    s_ui.gpio_output_mask = 0;
    s_ui.active_io_count = 0;
    for (unsigned i = 0; i < OPAL_FREE_PIN_COUNT; ++i) {
        const uint8_t owner = tools.owners[i];
        if (owner != OPAL_PIN_FREE || opal_pin_blocked(i + 1, tools.tf_in_use))
            ++s_ui.active_io_count;
        if (owner == OPAL_PIN_INPUT) s_ui.gpio_input_mask |= 1U << i;
        if (owner == OPAL_PIN_OUTPUT) s_ui.gpio_output_mask |= 1U << i;
        s_ui.pin_owner[i] = owner;
    }
    memcpy(s_ui.pin_level, tools.levels, sizeof(s_ui.pin_level));
    memcpy(s_ui.found, tools.found, sizeof(s_ui.found));
    s_ui.found_count = tools.found_count;
    s_ui.touch_ready = board.touch_ready;
    s_ui.pmic_ready = board.pmic_ready;
    s_ui.rtc_ready = board.rtc_ready;
    s_ui.imu_ready = board.imu_ready;
    s_ui.battery_present = board.battery_present;
    s_ui.battery_percent = board.battery_percent;
    opal_device_battery_sample(&s_device_apps, esp_timer_get_time(), board.battery_present ? board.battery_percent : -1);
    s_ui.battery_mv = board.battery_mv;
    s_ui.charging = board.charging;
    s_ui.usb_present = board.usb_present;
    opal_tf_status_t tf;
    opal_tf_get_status(&tf);
    s_ui.tf_enabled = s_tf_pads_reserved;
    s_ui.tf_mounted = tf.mounted;
    s_ui.tf_card_online = tf.card_online;
    s_ui.tf_loading = s_tf_pads_reserved && tools.card_present && !tf.card_online && tf.last_error == ESP_OK;
    s_ui.tf_capacity_bytes = tf.capacity_bytes;
    s_ui.tf_root_entries = tf.root_entries;
    s_ui.tf_root_count_complete = tf.root_count_complete;
    if (s_tf_pads_reserved && tf.last_error != ESP_OK)
        snprintf(s_ui.tf_error, sizeof(s_ui.tf_error), "%s", esp_err_to_name(tf.last_error));
    if (s_ui.page == OPAL_UI_DIAGNOSTICS) {
        screen_stats_t screen;
        screen_get_stats(&screen);
        s_ui.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
        s_ui.draw_errors = s_draw_errors;
        s_ui.psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        s_ui.dma_largest = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        s_ui.pet_rate_tenths = pet_rate_tenths();
        s_ui.pet_infer_us = s_live_perf.infer_ticks ? s_live_perf.infer_us / s_live_perf.infer_ticks : 0;
        s_ui.pet_draw_us = s_live_perf.frames ? s_live_perf.draw_us / s_live_perf.frames : 0;
        s_ui.te_timeouts = screen.te_timeouts;
        s_ui.dma_timeouts = screen.dma_timeouts;
    }
    if (board.time_valid)
        snprintf(s_ui.clock, sizeof(s_ui.clock), "%02u:%02u:%02u", board.hour, board.minute, board.second);
    else snprintf(s_ui.clock, sizeof(s_ui.clock), "RTC time not set");
    if (tools.scanning) {
        snprintf(s_ui.message, sizeof(s_ui.message), "SCAN %02X / 77  FOUND %u", tools.scan_next, tools.found_count);
        opal_board_set_indicator(OPAL_INDICATOR_BUSY);
    } else if (s_scan_running) {
        if (tools.scan_next > 0x77 && s_ui.i2c_ready) {
            snprintf(s_ui.message, sizeof(s_ui.message), "SCAN DONE: %u device(s)", tools.found_count);
            opal_board_set_indicator(OPAL_INDICATOR_IDLE);
        } else if (tools.last_error != ESP_OK) message("SCAN STOP", tools.last_error);
        else {
            snprintf(s_ui.message, sizeof(s_ui.message), "SCAN CANCELLED");
            opal_board_set_indicator(OPAL_INDICATOR_IDLE);
        }
        ESP_LOGI(TAG, "%s", s_ui.message);
        for (unsigned address = 8; address < 0x78; ++address)
            if (tools.found[address / 8] & (1U << (address % 8))) ESP_LOGI(TAG, "I2C device: 0x%02X", address);
    }
    s_scan_running = tools.scanning;
}

static bool visible_model_changed(const opal_ui_model_t *before)
{
    if (before->tf_enabled != s_ui.tf_enabled) return true;
    switch (s_ui.page) {
    case OPAL_UI_HOME:
    case OPAL_UI_IDLE:
        return strncmp(before->clock, s_ui.clock, 5) ||
               before->battery_present != s_ui.battery_present ||
               before->battery_percent != s_ui.battery_percent ||
               before->usb_present != s_ui.usb_present ||
               memcmp(before->pin_owner, s_ui.pin_owner, sizeof(s_ui.pin_owner)) ||
               before->gpio_output_mask != s_ui.gpio_output_mask;
    case OPAL_UI_STOPWATCH:
        return before->mini.stopwatch_ds != s_ui.mini.stopwatch_ds ||
               before->mini.stopwatch_running != s_ui.mini.stopwatch_running;
    case OPAL_UI_PET_GUIDE:
        return before->pet_preview_mask != s_ui.pet_preview_mask ||
               before->pet_guide_tab != s_ui.pet_guide_tab || before->pet_guide_map != s_ui.pet_guide_map ||
               before->pet_map_region != s_ui.pet_map_region || strncmp(before->clock, s_ui.clock, 5);
    case OPAL_UI_COUNTER:
        return before->mini.counter != s_ui.mini.counter;
    case OPAL_UI_FOCUS:
        return before->mini.focus_seconds != s_ui.mini.focus_seconds ||
               before->mini.focus_running != s_ui.mini.focus_running ||
               before->mini.focus_finished != s_ui.mini.focus_finished ||
               before->mini.focus_preset_minutes != s_ui.mini.focus_preset_minutes;
    case OPAL_UI_COIN:
        return before->mini.coin != s_ui.mini.coin ||
               before->mini.coin_heads != s_ui.mini.coin_heads ||
               before->mini.coin_tails != s_ui.mini.coin_tails ||
               before->mini.coin_spinning != s_ui.mini.coin_spinning ||
               before->mini.coin_elapsed_ms != s_ui.mini.coin_elapsed_ms;
    case OPAL_UI_SMART_HOME:
        return before->smart.connected != s_ui.smart.connected ||
               before->smart.light_valid != s_ui.smart.light_valid ||
               before->smart.light_on != s_ui.smart.light_on ||
               before->smart.temp_valid != s_ui.smart.temp_valid ||
               before->smart.temp_deci_c != s_ui.smart.temp_deci_c ||
               before->smart.pending != s_ui.smart.pending ||
               before->smart.failed != s_ui.smart.failed;
    case OPAL_UI_DAP:
        return before->dap_status != s_ui.dap_status;
    case OPAL_UI_APPS:
    case OPAL_UI_APPS_TOOLS:
    case OPAL_UI_APPS_MORE:
        return strncmp(before->clock, s_ui.clock, 5);
    case OPAL_UI_PIN_GUIDE:
        return strncmp(before->clock, s_ui.clock, 5) ||
               memcmp(before->pin_owner, s_ui.pin_owner, sizeof(s_ui.pin_owner)) ||
               memcmp(before->pin_level, s_ui.pin_level, sizeof(s_ui.pin_level));
    case OPAL_UI_STATUS:
    case OPAL_UI_SENSORS:
        return memcmp(before, &s_ui, sizeof(s_ui)) != 0;
    case OPAL_UI_UART:
    case OPAL_UI_UART_PACKET:
        return before->uart_open != s_ui.uart_open || before->uart_faulted != s_ui.uart_faulted ||
               before->uart_active_baud != s_ui.uart_active_baud ||
               before->uart_rx_total != s_ui.uart_rx_total || before->uart_tx_total != s_ui.uart_tx_total ||
               strcmp(before->message, s_ui.message);
    case OPAL_UI_POWER:
    case OPAL_UI_POWER_CONFIRM:
        return before->power_enabled_mask != s_ui.power_enabled_mask || before->power_valid_mask != s_ui.power_valid_mask ||
               memcmp(before->power_mv, s_ui.power_mv, sizeof(s_ui.power_mv));
    case OPAL_UI_TF:
        return before->tf_loading != s_ui.tf_loading ||
               before->tf_card_online != s_ui.tf_card_online ||
               before->tf_mounted != s_ui.tf_mounted ||
               before->tf_capacity_bytes != s_ui.tf_capacity_bytes ||
               before->tf_root_entries != s_ui.tf_root_entries ||
               strcmp(before->tf_error, s_ui.tf_error);
    case OPAL_UI_DIAGNOSTICS:
        return before->uptime_s != s_ui.uptime_s ||
               before->draw_errors != s_ui.draw_errors ||
               before->psram_largest != s_ui.psram_largest || before->dma_largest != s_ui.dma_largest ||
               before->pet_rate_tenths != s_ui.pet_rate_tenths ||
               before->pet_draw_us != s_ui.pet_draw_us || before->pet_infer_us != s_ui.pet_infer_us ||
               before->te_timeouts != s_ui.te_timeouts || before->dma_timeouts != s_ui.dma_timeouts ||
               before->active_io_count != s_ui.active_io_count;
    case OPAL_UI_GPIO:
    case OPAL_UI_GPIO_STATE:
    case OPAL_UI_PWM:
        return before->gpio_output_mask != s_ui.gpio_output_mask ||
               before->gpio_input_mask != s_ui.gpio_input_mask ||
               before->active_pwm_pin != s_ui.active_pwm_pin ||
               before->active_pwm_duty != s_ui.active_pwm_duty ||
               before->active_pwm_hz != s_ui.active_pwm_hz ||
               before->active_pwm_requested_hz != s_ui.active_pwm_requested_hz ||
               memcmp(before->pin_owner, s_ui.pin_owner, sizeof(s_ui.pin_owner)) ||
               memcmp(before->pin_level, s_ui.pin_level, sizeof(s_ui.pin_level)) ||
               strcmp(before->message, s_ui.message);
    case OPAL_UI_I2C:
    case OPAL_UI_I2C_PINS:
    case OPAL_UI_I2C_RESULTS:
    case OPAL_UI_I2C_REGISTER:
        return before->i2c_ready != s_ui.i2c_ready ||
               before->scanning != s_ui.scanning ||
               before->scan_next != s_ui.scan_next ||
               memcmp(before->found, s_ui.found, sizeof(s_ui.found)) ||
               strcmp(before->message, s_ui.message);
    default: return false;
    }
}

static esp_err_t brightness(uint8_t level)
{
    esp_err_t err = screen_wait_vblank(esp_timer_get_time());
    if (err == ESP_OK) err = screen_set_brightness(level);
    if (err == ESP_OK) s_panel_level = level;
    return err;
}

/* Four VBlank updates, with no pixel rewrite during either brightness ramp. */
static esp_err_t ramp(bool up)
{
    const uint8_t peak = up ? s_ui.brightness : s_panel_level;
    for (unsigned step = 1; step <= 4; ++step) {
        const uint8_t level = peak * (up ? step : 4 - step) / 4;
        esp_err_t err = brightness(level);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

static esp_err_t draw(bool transition)
{
    const bool fade_in = transition || s_black_redraw || s_panel_level == 0;
    esp_err_t err = screen_abort_frame();
    /* The animation changes brightness internally. Its old bright GRAM must
     * stay hidden when handing over, even after a cancelled tail fade. */
    if (err == ESP_OK && s_black_redraw) err = brightness(0);
    else if (err == ESP_OK && transition && s_panel_level) err = ramp(false);
    if (err == ESP_OK) {
        if (s_ui.page == OPAL_UI_PHOTO)
            err = opal_ui_render_with_background(&s_ui, opal_photo_frame());
        else if (s_ui.page == OPAL_UI_IDLE)
            err = opal_ui_render_pet_region(&s_ui, !fade_in && s_lcd_pet_valid ? &s_lcd_pet : NULL);
        else if (s_ui.page == OPAL_UI_COIN && !fade_in && s_lcd_coin_spinning &&
                 s_ui.mini.coin_spinning && !memcmp(s_lcd_coin_clock, s_ui.clock, sizeof(s_lcd_coin_clock)))
            err = opal_ui_render_coin_region(&s_ui);
        else err = opal_ui_render(&s_ui);
    }
    if (err == ESP_OK && fade_in) err = ramp(true);
    else if (err == ESP_OK && s_panel_level != s_ui.brightness)
        err = brightness(s_ui.brightness);
    s_lcd_pet_valid = err == ESP_OK && s_ui.page == OPAL_UI_IDLE;
    if (s_lcd_pet_valid) s_lcd_pet = s_ui;
    s_lcd_coin_spinning = err == ESP_OK && s_ui.page == OPAL_UI_COIN && s_ui.mini.coin_spinning;
    if (s_lcd_coin_spinning) {
        memcpy(s_lcd_coin_clock, s_ui.clock, sizeof(s_lcd_coin_clock));
        s_coin_last_frame_us = esp_timer_get_time();
        if (!s_coin_frames++) s_coin_first_frame_us = s_coin_last_frame_us;
    }
    if (err == ESP_OK) s_black_redraw = false;
    return err;
}

static unsigned arm_interaction(unsigned first_pose)
{
    if (first_pose >= OPAL_PET_HD_INTERACTION_FIRST) {
        const unsigned action = OPAL_INTERACTION_CROWN_SMILE +
                                (first_pose - OPAL_PET_HD_INTERACTION_FIRST) / OPAL_PET_HD_INTERACTION_CELS;
        return action <= OPAL_INTERACTION_DOWN ? action : OPAL_INTERACTION_NONE;
    }
    switch (first_pose) {
    case OPAL_PET_HD_YAWN_LIFT: return OPAL_INTERACTION_YAWN;
    case OPAL_PET_HD_THUMB_LIFT: return OPAL_INTERACTION_THUMB;
    case OPAL_PET_HD_REACH_LIFT: return OPAL_INTERACTION_REACH;
    default: return OPAL_INTERACTION_NONE;
    }
}

static const char *arm_name(unsigned first_pose)
{
    const unsigned action = arm_interaction(first_pose);
    return action ? action_names[action] : "interaction";
}

static bool arm_begin(unsigned first_pose, uint16_t peak_ms, int64_t now)
{
    const action_clip_t *clip = NULL;
    const unsigned poses = opal_pet_hd_cache_pose_count();
    if (first_pose >= OPAL_PET_HD_INTERACTION_FIRST) {
        const unsigned action = arm_interaction(first_pose);
        if (!action || !opal_pet_hd_cache_interactions_ready()) return false;
        clip = &action_clips[action];
        if (clip->first != first_pose || !action_clip_available(clip, poses)) return false;
    }
    const unsigned count = clip ? clip->count : ARM_FRAMES;
    if (s_arm.first_pose || s_ui.page != OPAL_UI_IDLE || s_screen_off ||
        s_shutdown_deadline || (!clip && poses < first_pose + count)) return false;
    s_arm.clip = clip;
    s_arm.first_pose = first_pose;
    s_arm.frame_count = count;
    s_arm.peak_frame = clip ? clip->peak : ARM_PEAK;
    s_arm.peak_ms = peak_ms;
    s_arm.deadline = now + 3300000;
    s_arm.entering = true;
    s_arm_resume_us = 0;
    const int64_t quiet_until = now + (first_pose == OPAL_PET_HD_YAWN_LIFT ? 35000000 : 8000000);
    if (s_arm_idle.next < quiet_until) s_arm_idle.next = quiet_until;
    s_live_perf.half_presented_us = 0;
    s_live_clock.sweep_until = 0;
    ESP_LOGI(TAG, "arm clip: %s queued", arm_name(first_pose));
    return true;
}

static bool motion_begin(opal_pet_interaction_t action, int64_t now)
{
    if (action < OPAL_INTERACTION_CROWN_SMILE || action > OPAL_INTERACTION_DOWN) return false;
    const action_clip_t *clip = &action_clips[action];
    if (!clip->count || clip->peak >= OPAL_PET_HD_INTERACTION_MAX_CELS) return false;
    return arm_begin(clip->first, clip->hold_ms[clip->peak], now);
}

static unsigned arm_pose_at(unsigned frame)
{
    return s_arm.clip ? action_clip_pose(s_arm.clip, frame) : s_arm.first_pose + frame;
}

static bool arm_cancel(const char *reason)
{
    if (!s_arm.first_pose) return false;
    ESP_LOGI(TAG, "arm clip: %s %s", arm_name(s_arm.first_pose), reason);
    memset(&s_arm, 0, sizeof(s_arm));
    return true;
}

static bool arm_release_for_touch(int64_t now)
{
    if (!s_arm.first_pose || s_arm.returning || s_arm.reverse) return false;
    const unsigned shown = s_lcd_pet.pet_hd.pose;
    if (!s_lcd_pet_valid || !s_lcd_pet.pet_hd.pixels || s_lcd_pet.pet_hd.halfway)
        return arm_cancel("touch before lift");
    unsigned frame = 0;
    while (frame < s_arm.frame_count && shown != arm_pose_at(frame)) ++frame;
    if (frame == s_arm.frame_count) return arm_cancel("touch before lift");
    if (frame > s_arm.peak_frame) {
        if (s_arm.interrupted || s_arm.first_pose == OPAL_PET_HD_YAWN_LIFT) return false;
        s_arm.interrupted = true;
        const int64_t limit = now + ARM_INTERRUPTED_HOLD_MS * 1000;
        if (s_arm.hold_until > limit) s_arm.hold_until = limit;
        ESP_LOGI(TAG, "arm clip: %s finishing for touch", arm_name(s_arm.first_pose));
        return true;
    }
    s_arm.interrupted = true;
    if (frame == ARM_PEAK && s_arm.frame == ARM_PEAK && s_arm.hold_until &&
        s_arm.first_pose == OPAL_PET_HD_YAWN_LIFT && s_arm.peak_ms >= YAWN_COVER_MIN_MS) {
        const int64_t earliest = s_arm.hold_until - (int64_t)(s_arm.peak_ms - YAWN_COVER_MIN_MS) * 1000;
        if (now < earliest) {
            s_arm.peak_ms = YAWN_COVER_MIN_MS;
            s_arm.hold_until = earliest;
            return true;
        }
    }
    if (frame == s_arm.peak_frame) {
        s_arm.frame = s_arm.peak_frame + 1;
    } else if (frame) {
        s_arm.reverse = true;
        s_arm.frame = frame - 1;
    } else {
        s_arm.returning = true;
    }
    s_arm.hold_until = 0;
    s_arm.deadline = now + 1300000;
    ESP_LOGI(TAG, "arm clip: %s lowering for touch", arm_name(s_arm.first_pose));
    return true;
}

static unsigned arm_requested_pose(int64_t now)
{
    if (!s_arm.first_pose) return 0;
    if (!s_pet.visible || s_ui.page != OPAL_UI_IDLE || s_screen_off || s_shutdown_deadline) {
        arm_cancel("left pet screen");
        return 0;
    }
    if (now >= s_arm.deadline) {
        if (s_arm.recovering) {
            arm_cancel("neutral transfer timeout");
            return 0;
        }
        s_arm.recovering = s_arm.returning = s_arm.interrupted = true;
        s_arm.entering = false;
        s_arm.deadline = now + ARM_NEUTRAL_RETRY_US;
        ESP_LOGW(TAG, "arm clip: %s timed out; requesting neutral", arm_name(s_arm.first_pose));
    }
    if (s_arm.entering) {
        if (!s_lcd_pet_valid || !s_lcd_pet.pet_hd.pixels || s_lcd_pet.pet_hd.halfway ||
            s_lcd_pet.pet_hd.pose != OPAL_PET_HD_NEUTRAL) return OPAL_PET_HD_NEUTRAL;
        s_arm.entering = false;
    }
    if (s_arm.returning) return OPAL_PET_HD_NEUTRAL;
    if (s_arm.hold_until && now >= s_arm.hold_until) {
        s_arm.hold_until = 0;
        if (s_arm.reverse) {
            if (s_arm.frame) --s_arm.frame;
            else s_arm.returning = true;
        } else if (++s_arm.frame == s_arm.frame_count) {
            s_arm.returning = true;
        }
    }
    return s_arm.returning ? OPAL_PET_HD_NEUTRAL : arm_pose_at(s_arm.frame);
}

static unsigned arm_prefetch_pose(void)
{
    if (!s_arm.first_pose || s_arm.returning) return 0;
    if (s_arm.entering) return arm_pose_at(0);
    if (s_arm.reverse) return s_arm.frame ? arm_pose_at(s_arm.frame - 1) : 0;
    return s_arm.frame + 1 < s_arm.frame_count ? arm_pose_at(s_arm.frame + 1) : 0;
}

static void pet_presented(int64_t done)
{
    const opal_pet_hd_view_t *view = &s_ui.pet_hd;
    if (!opal_pet_hd_cache_presented(view)) return;
    if (s_arm.first_pose && s_arm.returning && view->pose == OPAL_PET_HD_NEUTRAL && !view->halfway) {
        const char *name = arm_name(s_arm.first_pose);
        if (s_arm.interrupted) ESP_LOGI(TAG, "arm clip: %s interrupted; neutral transferred", name);
        else ESP_LOGI(TAG, "arm clip: %s complete frames=%u neutral=1", name, s_arm.frame_count);
        memset(&s_arm, 0, sizeof(s_arm));
        s_arm_resume_us = done;
    } else if (s_arm.first_pose && !s_arm.hold_until && s_lcd_pet_valid && !s_lcd_pet.pet_hd.halfway) {
        const unsigned stage = arm_pose_at(s_arm.frame);
        if (s_lcd_pet.pet_hd.pose == stage && s_lcd_pet.pet_pose == stage) {
            uint16_t hold = s_arm.reverse ? 42 :
                            s_arm.clip ? s_arm.clip->hold_ms[s_arm.frame] : arm_hold_ms[s_arm.frame];
            if (!s_arm.reverse && s_arm.first_pose == OPAL_PET_HD_YAWN_LIFT && s_arm.frame > ARM_PEAK)
                hold = yawn_lower_ms[s_arm.frame - ARM_PEAK - 1U];
            if (!hold) hold = s_arm.peak_ms;
            if (s_arm.interrupted && s_arm.first_pose != OPAL_PET_HD_YAWN_LIFT &&
                s_arm.frame > s_arm.peak_frame && hold > ARM_INTERRUPTED_HOLD_MS)
                hold = ARM_INTERRUPTED_HOLD_MS;
            s_arm.hold_until = done + (int64_t)hold * 1000;
            ESP_LOGI(TAG, "arm clip: %s frame=%u stage=%u", arm_name(s_arm.first_pose),
                     s_arm.frame + 1U, stage);
        }
    }
    if (view->halfway) {
        ++s_live_perf.half_views;
        s_live_perf.half_pose = view->pose;
        s_live_perf.half_presented_us = done;
        return;
    }
    if (!s_live_perf.half_presented_us) return;
    if (view->pose == s_live_perf.half_pose || view->pose == OPAL_PET_HD_NEUTRAL) {
        const int64_t elapsed = done - s_live_perf.half_presented_us;
        const uint32_t duration = elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
        if (view->pose == OPAL_PET_HD_NEUTRAL) ++s_live_perf.half_to_front;
        else ++s_live_perf.half_to_outer;
        if (!s_live_perf.min_half_us || duration < s_live_perf.min_half_us) s_live_perf.min_half_us = duration;
        if (duration > s_live_perf.max_half_us) s_live_perf.max_half_us = duration;
    }
    s_live_perf.half_presented_us = 0;
}

/* Poll on complete-frame boundaries. Never draw or change brightness here. */
static bool animation_poll(void *unused)
{
    (void)unused;
    opal_board_input_t input;
    opal_board_poll(&input, false);
    opal_tools_poll(input.card_present);
    if (input.user_key != OPAL_KEY_NONE || input.power_key != OPAL_KEY_NONE) {
        s_animation_input = input;
        return false;
    }
    return true;
}

static esp_err_t animation(uint32_t cycles)
{
    memset(&s_animation_input, 0, sizeof(s_animation_input));
    opal_board_set_heartbeat_activity(0, 0);
    opal_board_set_indicator(OPAL_INDICATOR_BUSY);
    esp_err_t err = opal_boot_play(cycles, animation_poll, NULL);
    s_black_redraw = true;
    opal_board_set_indicator(err == ESP_OK ? OPAL_INDICATOR_IDLE : OPAL_INDICATOR_ERROR);
    return err;
}

static esp_err_t tf_close(void)
{
    if (!s_tf_pads_reserved) return ESP_OK;
    esp_err_t err = opal_tf_disable();
    if (err != ESP_OK) return err;
    if (s_tf_power_claimed) {
        err = opal_board_set_tf_power(false);
        if (err != ESP_OK) return err;
        s_tf_power_claimed = false;
    }
    (void)opal_tools_set_tf_in_use(false);
    s_tf_pads_reserved = false;
    return ESP_OK;
}

static esp_err_t tf_toggle(void)
{
    s_ui.tf_error[0] = '\0';
    if (s_tf_pads_reserved) {
        const esp_err_t err = tf_close();
        if (err != ESP_OK)
            snprintf(s_ui.tf_error, sizeof(s_ui.tf_error), "%s", esp_err_to_name(err));
        return err;
    }
    esp_err_t err = opal_tools_set_tf_in_use(true);
    if (err != ESP_OK) {
        snprintf(s_ui.tf_error, sizeof(s_ui.tf_error), "请释放 FREE6–8");
        return err;
    }
    s_tf_pads_reserved = true;
    /* Mark the attempt before I²C so a partial rail enable can be rolled back. */
    s_tf_power_claimed = true;
    err = opal_board_set_tf_power(true);
    const bool rail_ok = err == ESP_OK;
    if (rail_ok) err = opal_tf_enable();
    if (err != ESP_OK) {
        const esp_err_t cleanup = tf_close();
        if (cleanup != ESP_OK) ESP_LOGW(TAG, "TF cleanup: %s", esp_err_to_name(cleanup));
        if (rail_ok)
            snprintf(s_ui.tf_error, sizeof(s_ui.tf_error), "%s", esp_err_to_name(err));
        else
            snprintf(s_ui.tf_error, sizeof(s_ui.tf_error), "TF 电源不可用");
    }
    return err;
}

static esp_err_t release_all(void)
{
    const esp_err_t tools = opal_tools_release_all();
    const esp_err_t power = opal_board_power_disable_all();
    s_power_refresh = 0;
    if (power == ESP_OK) s_ui.power_enabled_mask = 0;
    return tools != ESP_OK ? tools : power;
}

static bool power_key(opal_key_event_t key)
{
    if (key == OPAL_KEY_NONE) return false;
#ifdef CONFIG_OPAL_DAP_PROBE
    if (key == OPAL_KEY_HOLD || key == OPAL_KEY_SHUTDOWN ||
        (key != OPAL_KEY_DOUBLE && !s_screen_off)) {
        const esp_err_t dap = opal_tools_dap_stop();
        if (dap != ESP_OK) {
            message("DAP STOP", dap);
            return true;
        }
    }
#endif
    if (key == OPAL_KEY_SHUTDOWN) {
        (void)tf_close();
        message("RELEASE", opal_tools_release_all());
        (void)brightness(0);
        esp_err_t err = opal_board_shutdown();
        message("POWER OFF", err);
        /* A successful I2C write is only a shutdown request. Give the PMIC time
         * to cut power without briefly relighting the panel. */
        s_screen_off = err == ESP_OK;
        if (err == ESP_OK) {
            s_shutdown_deadline = esp_timer_get_time() + 1000000;
            opal_board_set_indicator(OPAL_INDICATOR_SLEEP);
        }
        s_ui.page = OPAL_UI_STATUS;
        return true;
    }
    if (key == OPAL_KEY_DOUBLE) {
        s_screen_off = false;
        s_ui.page = OPAL_UI_IDLE;
        opal_board_set_indicator(OPAL_INDICATOR_IDLE);
        return true;
    }
    if (key == OPAL_KEY_HOLD) {
        /* First release is screen-off standby; genuine light sleep is deferred. */
        message("STANDBY / RELEASE", opal_tools_release_all());
        s_screen_off = true;
    } else s_screen_off = !s_screen_off;
    s_last_tap = 0;
    if (s_screen_off) {
        (void)brightness(0);
        opal_board_set_indicator(OPAL_INDICATOR_SLEEP);
    } else opal_board_set_indicator(OPAL_INDICATOR_IDLE);
    return true;
}

static void pet_render_report(void)
{
    if (!s_pet_perf.action) return;
    const uint32_t frames = s_pet_perf.frames;
    const int64_t span = s_pet_perf.last_us - s_pet_perf.first_us;
    const unsigned rate = frames > 1 && span > 0 ?
        (unsigned)(10000000LL * (frames - 1) / span) : 0;
    ESP_LOGI(TAG, "pet render: %s, %lu frames, %u.%u fps, avg=%lu us, max=%lu us, errors=%lu",
             opal_pet_action_name(s_pet_perf.action), (unsigned long)frames, rate / 10, rate % 10,
             (unsigned long)(frames ? s_pet_perf.draw_us / frames : 0),
             (unsigned long)s_pet_perf.longest_us, (unsigned long)s_pet_perf.errors);
    memset(&s_pet_perf, 0, sizeof(s_pet_perf));
}

static bool pet_interaction_begin(opal_pet_interaction_t action, int64_t now);

static void pet_play(opal_pet_action_t action, int64_t now, bool count_visit,
                     opal_pet_interaction_t interaction)
{
    pet_render_report();
    bool arm_started = false;
    const bool motion_test = s_motion_demo.started_us != 0;
    const bool circle_test = s_touch_demo.started_us && s_touch_demo.event >= TOUCH_DEMO_CIRCLE_CW &&
                             action == OPAL_PET_CIRCLE;
    if (count_visit || circle_test || motion_test) {
        s_live_clock.last_action = action;
        s_live_clock.last_contact = now;
        if (action == OPAL_PET_DOUBLE_TAP) arm_started = arm_begin(OPAL_PET_HD_THUMB_LIFT, 276, now);
        else if (action == OPAL_PET_CIRCLE) arm_started = arm_begin(OPAL_PET_HD_REACH_LIFT, 210, now);
        else if ((count_visit || motion_test) && interaction != OPAL_INTERACTION_NONE)
            arm_started = pet_interaction_begin(interaction, now);
    }
    if (arm_started) {
        s_pet.action = OPAL_PET_NONE;
        s_pet.last_visual = (opal_pet_visual_t){0};
        s_pet.captured.valid = false;
    } else {
        opal_pet_play(&s_pet, action, now);
        s_pet_perf.action = action;
    }
    if (count_visit && s_ui.pet_interactions < UINT16_MAX) {
        ++s_ui.pet_interactions;
        if (!s_save_after) s_save_after = now + 30000000;
    }
    ESP_LOGI(TAG, "pet clip: %s (%s)", opal_pet_action_name(action), count_visit ? "touch" : "serial test");
}

static void pet_model_report(void)
{
    const int8_t tap[OPAL_PET_FEATURES] = {15, 0, 2, 1, 2, 0, 3, 4, 34, 0, 0, 0};
    uint32_t total = 0;
    const int64_t start = esp_timer_get_time();
    for (unsigned i = 0; i < 128; ++i) total += opal_pet_infer(tap);
    const unsigned ns = (unsigned)((esp_timer_get_time() - start) * 1000 / 128);
    ESP_LOGI(TAG, "pet model: %u B parameters, %u B runtime state, %u ns/inference, self-test=%s, core=%d",
             (unsigned)opal_pet_model_size(), (unsigned)sizeof(s_pet), ns,
             total == 128U * OPAL_PET_TAP ? "passed" : "FAIL", (int)xPortGetCoreID());
}

static void pet_motion_report(void)
{
    const int64_t start = esp_timer_get_time();
    unsigned active = 0;
    for (unsigned i = 0; i < 128; ++i) {
        const opal_pet_motion_output_t value = opal_pet_motion_infer(OPAL_PET_FLICK, i * 12,
            112, 0, 90, 0, 40);
        active += value.activity;
    }
    const unsigned ns = (unsigned)((esp_timer_get_time() - start) * 1000 / 128);
    const opal_pet_motion_output_t left = opal_pet_motion_infer(OPAL_PET_FLICK, 160, -112, 0, 90, 0, 40);
    const opal_pet_motion_output_t right = opal_pet_motion_infer(OPAL_PET_FLICK, 160, 112, 0, 90, 0, 40);
    ESP_LOGI(TAG, "pet motion: %u B parameters, %u ns/inference, left=%d right=%d, self-test=%s",
             (unsigned)opal_pet_motion_model_size(), ns, left.dx, right.dx,
             active && left.dx < 0 && right.dx > 0 ? "passed" : "FAIL");
}

static const char *diag_pin_label(unsigned pin)
{
    static const char *const labels[] = {"free", "I2C", "in", "out", "PWM", "UART", "DAP"};
    if (opal_pin_blocked(pin, s_ui.tf_enabled)) return "TF";
    const uint8_t owner = s_ui.pin_owner[pin - 1U];
    return owner < sizeof(labels) / sizeof(labels[0]) ? labels[owner] : "?";
}

static void diag_hardware(void)
{
    opal_uart_status_t uart;
    opal_tools_status_t tools;
    opal_tools_get_status(&tools);
    opal_tools_uart_snapshot(&uart);
    bool busy = s_screen_off || s_shutdown_deadline || s_tf_pads_reserved || s_tf_power_claimed ||
                s_ui.power_enabled_mask || tools.tf_in_use || tools.pwm_pin || tools.i2c_sda ||
                tools.scanning || tools.i2c_faulted || uart.open || uart.faulted || uart.pending_tx;
    for (unsigned i = 0; i < OPAL_FREE_PIN_COUNT; ++i)
        busy |= tools.owners[i] != OPAL_PIN_FREE;
    if (busy) {
        ESP_LOGW(TAG, "hardware self-test: skipped while device or tool is busy");
        return;
    }
    opal_hw_probe_report();
}

static void diag_status(void)
{
    screen_stats_t screen;
    screen_get_stats(&screen);
    ESP_LOGI(TAG, "opal diag: QSPI=%lu MHz, DMA free=%u largest=%u, PSRAM free=%u largest=%u, stack low-water=%u, frames=%lu, TE timeout=%lu, DMA timeout=%lu",
             (unsigned long)(screen.actual_clock_hz / 1000000),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
             (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned long)screen.frames_completed,
             (unsigned long)screen.te_timeouts, (unsigned long)screen.dma_timeouts);
    opal_board_report_heartbeat();
    ESP_LOGI(TAG, "IO FREE1..8 owners=%s/%s/%s/%s/%s/%s/%s/%s",
             diag_pin_label(1), diag_pin_label(2), diag_pin_label(3), diag_pin_label(4),
             diag_pin_label(5), diag_pin_label(6), diag_pin_label(7), diag_pin_label(8));
    const opal_smart_home_view_t smart = opal_smart_home_view(&s_smart_home, esp_timer_get_time());
    ESP_LOGI(TAG, "smart home: connected=%u light=%u/%u temp=%d/%u pending=%u failed=%u",
             (unsigned)smart.connected, (unsigned)smart.light_on, (unsigned)smart.light_valid,
             (int)smart.temp_deci_c, (unsigned)smart.temp_valid, (unsigned)smart.pending, (unsigned)smart.failed);
    const unsigned rate = pet_rate_tenths();
    ESP_LOGI(TAG, "pet live: gaze=%d/%d head=%d/%d hair=%d/%d lid=%u smile=%u steps=%lu frames=%lu fps=%u.%u avg=%lu us max=%lu us combined=%lu blinks=%lu",
             s_live.gaze_x, s_live.gaze_y, s_live.head_x, s_live.head_y, s_live.hair_x, s_live.hair_velocity,
             s_live.display_openness, s_live.smile, (unsigned long)s_live_perf.steps, (unsigned long)s_live_perf.frames,
             rate / 10, rate % 10, (unsigned long)(s_live_perf.frames ? s_live_perf.draw_us / s_live_perf.frames : 0),
             (unsigned long)s_live_perf.max_draw_us, (unsigned long)s_live_perf.combined, (unsigned long)s_live_perf.blinks);
    ESP_LOGI(TAG, "pet inference: avg=%lu us peak=%lu us ticks=%lu",
             (unsigned long)(s_live_perf.infer_ticks ? s_live_perf.infer_us / s_live_perf.infer_ticks : 0),
             (unsigned long)s_live_perf.max_infer_us, (unsigned long)s_live_perf.infer_ticks);
    ESP_LOGI(TAG, "pet mesh: views=0x%02x switches=%lu",
             s_live_perf.mesh_seen, (unsigned long)s_live_perf.mesh_switches);
    ESP_LOGI(TAG, "pet halfway: transfers=%lu outer=%lu center=%lu dwell min/max=%lu/%lu us",
             (unsigned long)s_live_perf.half_views, (unsigned long)s_live_perf.half_to_outer,
             (unsigned long)s_live_perf.half_to_front, (unsigned long)s_live_perf.min_half_us,
             (unsigned long)s_live_perf.max_half_us);
    const uint32_t frames = s_live_perf.frames ? s_live_perf.frames : 1;
    ESP_LOGI(TAG, "pet scanout: %lu strips, %lu B/frame, TE=%lu us DMA=%lu us submit=%lu us/frame",
             (unsigned long)s_live_perf.scan_strips, (unsigned long)(s_live_perf.scan_bytes / frames),
             (unsigned long)(s_live_perf.scan_te_us / frames), (unsigned long)(s_live_perf.scan_dma_us / frames),
             (unsigned long)(s_live_perf.scan_submit_us / frames));
    ESP_LOGI(TAG, "pet blinks shown: count=%lu min-gap=%lu ms closure min/max=%lu/%lu ms",
             (unsigned long)s_live_perf.shown_blinks, (unsigned long)s_live_perf.min_blink_gap_ms,
             (unsigned long)s_live_perf.min_blink_ms, (unsigned long)s_live_perf.max_blink_ms);
    ESP_LOGI(TAG, "pet home: transfers=%lu arm=%lu",
             (unsigned long)s_live_perf.home_frames, (unsigned long)s_live_perf.arm_frames);
    ESP_LOGI(TAG, "pet ambient brow: frames=%lu peak=%u/15",
             (unsigned long)s_live_perf.ambient_brow_frames, s_live_perf.ambient_brow_peak);
}

static void diag_touch_report(int64_t now, const char *result)
{
    const char *action = s_touch_demo.action == OPAL_PET_NONE ? "none" :
                        opal_pet_action_name(s_touch_demo.action);
    const unsigned elapsed = (unsigned)((now - s_touch_demo.started_us) / 1000);
    ESP_LOGI(TAG, "opal touch: %s result=%s action=%s held=%u ms window=%u ms frames=%lu "
             "poses=0x%08lx%08lx response_poses=0x%08lx%08lx "
             "lid-min=%u smile-max=%u brow=%d gaze=%d/%d shift=%u scale=%u",
             touch_demo_events[s_touch_demo.event].name, result, action,
             s_touch_demo.down ? elapsed : s_touch_demo.held_ms, elapsed,
             (unsigned long)s_touch_demo.frames, (unsigned long)(s_touch_demo.poses >> 32),
             (unsigned long)(uint32_t)s_touch_demo.poses,
             (unsigned long)(s_touch_demo.response_poses >> 32),
             (unsigned long)(uint32_t)s_touch_demo.response_poses, s_touch_demo.lid_min,
             s_touch_demo.smile_max, s_touch_demo.brow, s_touch_demo.gaze_x,
             s_touch_demo.gaze_y, s_touch_demo.shift_max, s_touch_demo.scale_max);
    if (touch_demo_events[s_touch_demo.event].eye_presses) {
        ESP_LOGI(TAG, "opal touch blink: %s presses=%u near-closed=%u min-gap=%u ms",
                 touch_demo_events[s_touch_demo.event].name, s_touch_demo.eye_presses,
                 s_touch_demo.eye_closures, s_touch_demo.eye_min_gap_ms);
    }
    if (!s_touch_demo.view_count) return;
    static const char symbols[] = "NLRUDlrud";
    char sequence[148];
    size_t used = 0;
    for (unsigned i = 0; i < s_touch_demo.view_count; ++i) {
        used += snprintf(sequence + used, sizeof(sequence) - used, "%s%c%u",
                         i ? "," : "", symbols[s_touch_demo.view_id[i]], (unsigned)s_touch_demo.view_ms[i]);
    }
    const unsigned event = s_touch_demo.event;
    const bool reversal = touch_demo_events[event].final_dx || touch_demo_events[event].final_dy;
    ESP_LOGI(TAG, "opal touch mesh: %s center-at=%u ms eye-lead=%c/%u/%u views=%s%s",
             touch_demo_events[event].name, reversal ? 0U : (unsigned)touch_demo_events[event].center_ms,
             s_touch_demo.eye_lead_ms ? symbols[s_touch_demo.eye_lead_view] : '-',
             (unsigned)s_touch_demo.eye_lead_ms, (unsigned)s_touch_demo.eye_lead_mix,
             sequence, s_touch_demo.view_overflow ? ",..." : "");
}

static bool diag_touch_cancel(int64_t now)
{
    if (!s_touch_demo.next_us) return false;
    if (s_touch_demo.started_us) {
        diag_touch_report(now, "interrupted");
        s_pet.trace = (opal_pet_trace_t){0};
        s_pet.captured.valid = false;
        s_live_clock.tactile_down = false;
        if (s_touch_demo.action != OPAL_PET_NONE) s_pet.action = OPAL_PET_NONE;
    }
    memset(&s_touch_demo, 0, sizeof(s_touch_demo));
    return true;
}

static void diag_touch_coordinates(unsigned event, unsigned elapsed, opal_board_input_t *input)
{
    const unsigned turn = touch_demo_events[event].turn_ms;
    const unsigned center = touch_demo_events[event].center_ms;
    input->touch_x = touch_demo_events[event].x;
    input->touch_y = touch_demo_events[event].y;
    if (event >= TOUCH_DEMO_CIRCLE_CW) {
        static const int8_t ring[][2] = {
            {0,-100}, {50,-87}, {87,-50}, {100,0}, {87,50}, {50,87}, {0,100},
            {-50,87}, {-87,50}, {-100,0}, {-87,-50}, {-50,-87}, {0,-100},
        };
        const unsigned whole = 12U * 256U;
        const unsigned progress = elapsed * whole / touch_demo_events[event].hold_ms;
        const unsigned position = event == TOUCH_DEMO_CIRCLE_CW ? progress : whole - progress;
        const unsigned point = position >= whole ? 11U : position / 256U;
        const unsigned fraction = position - point * 256U;
        const int x = (ring[point][0] * (int)(256 - fraction) + ring[point + 1][0] * (int)fraction) / 256;
        const int y = (ring[point][1] * (int)(256 - fraction) + ring[point + 1][1] * (int)fraction) / 256;
        input->touch_x += touch_demo_events[event].dx * x / 100;
        input->touch_y += touch_demo_events[event].dy * y / 100;
        return;
    }
    if (!center) {
        const int hold = touch_demo_events[event].hold_ms;
        input->touch_x += touch_demo_events[event].dx * (int)elapsed / hold;
        input->touch_y += touch_demo_events[event].dy * (int)elapsed / hold;
        return;
    }
    const int final_x = touch_demo_events[event].final_dx, final_y = touch_demo_events[event].final_dy;
    if (elapsed >= center) {
        input->touch_x += final_x;
        input->touch_y += final_y;
        return;
    }
    const int t = elapsed <= turn ? elapsed * 1024U / turn : (center - elapsed) * 1024U / (center - turn);
    const int progress = t * t / 1024 * (3072 - 2 * t) / 1024;
    int lateral = touch_demo_events[event].bend * (4 * t * (1024 - t) / 1024) / 1024;
    if (elapsed > turn) {
        lateral = -lateral;
        input->touch_x += final_x * (1024 - progress) / 1024;
        input->touch_y += final_y * (1024 - progress) / 1024;
    }
    input->touch_x += touch_demo_events[event].dx * progress / 1024 + (touch_demo_events[event].dy ? lateral : 0);
    input->touch_y += touch_demo_events[event].dy * progress / 1024 + (touch_demo_events[event].dx ? lateral : 0);
}

static bool diag_touch_down(unsigned event, unsigned elapsed, bool endpoint)
{
    const unsigned hold = touch_demo_events[event].hold_ms;
    const unsigned presses = touch_demo_events[event].eye_presses;
    if (presses > 1) {
        enum { PULSE_PERIOD_MS = 245, PULSE_WIDTH_MS = 75 };
        const unsigned sustained = (presses - 1U) * PULSE_PERIOD_MS;
        return elapsed < hold && (elapsed >= sustained || elapsed % PULSE_PERIOD_MS < PULSE_WIDTH_MS);
    }
    return elapsed < hold || !endpoint;
}

static bool diag_touch_input(int64_t now, bool visible, opal_board_input_t *input)
{
    enum { SETTLE_MS = 2400 };
    if (!s_touch_demo.next_us) return false;
    if (!visible || input->touch_down) {
        (void)diag_touch_cancel(now);
        return false;
    }
    if (now < s_touch_demo.next_us) return false;

    if (!s_touch_demo.started_us) {
        s_touch_demo.started_us = now;
        s_touch_demo.lid_min = 127;
    }
    const unsigned event = s_touch_demo.event;
    const unsigned hold = touch_demo_events[event].hold_ms;
    const unsigned elapsed = (unsigned)((now - s_touch_demo.started_us) / 1000);
    if (!s_touch_demo.down && s_touch_demo.endpoint && elapsed >= s_touch_demo.held_ms + SETTLE_MS) {
        diag_touch_report(now, "done");
        memset(&s_touch_demo, 0, sizeof(s_touch_demo));
        if (event + 1U < sizeof(touch_demo_events) / sizeof(touch_demo_events[0])) {
            s_touch_demo.event = event + 1U;
            s_touch_demo.next_us = now + 100000;
        } else ESP_LOGI(TAG, "opal touch: demo complete");
        return false;
    }

    /* Linear paths present their final coordinate before releasing contact. */
    const bool down = diag_touch_down(event, elapsed, s_touch_demo.endpoint);
    diag_touch_coordinates(event, elapsed < hold ? elapsed : hold, input);
    input->touch_pressed = down && !s_touch_demo.down;
    input->touch_down = down;
    if (input->touch_pressed && touch_demo_events[event].eye_presses) ++s_touch_demo.eye_presses;
    if (!down && s_touch_demo.down) s_touch_demo.held_ms = elapsed;
    if (elapsed >= hold && !s_touch_demo.endpoint && !down) s_touch_demo.held_ms = elapsed;
    s_touch_demo.down = down;
    s_touch_demo.endpoint |= elapsed >= hold;
    return true;
}

enum { LID_NEAR_SHUT = 56, LID_EXIT_CLOSURE = 49, LID_REARM = 17 };

static unsigned pet_presented_closure(const opal_ui_model_t *m);

static void diag_touch_drawn(uint32_t transferred, int64_t done)
{
    if (!s_touch_demo.started_us || !s_lcd_pet_valid) return;
    s_touch_demo.frames += transferred;
    if (touch_demo_events[s_touch_demo.event].eye_presses &&
        s_live_perf.blink_start_us >= s_touch_demo.started_us &&
        s_live_perf.blink_start_us != s_touch_demo.last_eye_closure_us) {
        if (s_touch_demo.last_eye_closure_us) {
            const unsigned gap = (s_live_perf.blink_start_us - s_touch_demo.last_eye_closure_us) / 1000;
            if (!s_touch_demo.eye_min_gap_ms || gap < s_touch_demo.eye_min_gap_ms) s_touch_demo.eye_min_gap_ms = gap;
        }
        s_touch_demo.last_eye_closure_us = s_live_perf.blink_start_us;
        ++s_touch_demo.eye_closures;
    }
    const unsigned pose = s_lcd_pet.pet_hd.pixels ? s_lcd_pet.pet_hd.pose :
                          s_lcd_pet.pet_pose == OPAL_PET_HD_CLOSED;
    if (pose < 64U) {
        const uint64_t bit = UINT64_C(1) << pose;
        s_touch_demo.poses |= bit;
        if (s_touch_demo.down || done - s_touch_demo.started_us <= (s_touch_demo.held_ms + 200U) * 1000LL)
            s_touch_demo.response_poses |= bit;
    }
    if (s_lcd_pet.pet_hd.pixels && (pose == OPAL_PET_HD_NEUTRAL ||
        (pose >= OPAL_PET_HD_LOOK_LEFT && pose <= OPAL_PET_HD_LOOK_DOWN))) {
        const unsigned view = pose == OPAL_PET_HD_NEUTRAL ? 0U :
                              pose - OPAL_PET_HD_LOOK_LEFT + (s_lcd_pet.pet_hd.halfway ? 5U : 1U);
        const unsigned index = s_touch_demo.view_count;
        if (!index || s_touch_demo.view_id[index - 1U] != view) {
            if (index < sizeof(s_touch_demo.view_id)) {
                s_touch_demo.view_id[index] = view;
                s_touch_demo.view_ms[index] = (done - s_touch_demo.started_us) / 1000;
                ++s_touch_demo.view_count;
            } else s_touch_demo.view_overflow = true;
        }
        const unsigned event = s_touch_demo.event;
        const int final_x = touch_demo_events[event].final_dx, final_y = touch_demo_events[event].final_dy;
        const unsigned elapsed = (done - s_touch_demo.started_us) / 1000;
        const opal_ui_pet_motion_t eye = s_lcd_pet.pet_motion;
        if (!s_touch_demo.eye_lead_ms && (final_x || final_y) && eye.projected_gaze && eye.gaze_mix >= 3 &&
            elapsed >= touch_demo_events[event].turn_ms && pose >= OPAL_PET_HD_LOOK_LEFT &&
            pet_presented_closure(&s_lcd_pet) < 30) {
            const unsigned target = final_x ? (final_x > 0) : 2U + (final_y > 0);
            const unsigned opposite = target ^ 1U;
            if (pose == OPAL_PET_HD_LOOK_LEFT + opposite &&
                eye.gaze_patch == opal_pet_hd_cross_gaze_slot(pose, s_lcd_pet.pet_hd.halfway, target)) {
                s_touch_demo.eye_lead_view = view;
                s_touch_demo.eye_lead_ms = elapsed;
                s_touch_demo.eye_lead_mix = eye.gaze_mix;
            }
        }
    }
    if (s_live.display_openness < s_touch_demo.lid_min)
        s_touch_demo.lid_min = s_live.display_openness;
    const bool tactile = s_lcd_pet.pet_motion.tactile;
    const uint8_t smile = tactile ? s_tactile.smile : s_live.smile;
    if (smile > s_touch_demo.smile_max) s_touch_demo.smile_max = smile;
    if (tactile && abs(s_tactile.brow) > abs(s_touch_demo.brow)) s_touch_demo.brow = s_tactile.brow;
    const int8_t gaze_x = tactile ? s_tactile.gaze_x : s_live.gaze_x;
    const int8_t gaze_y = tactile ? s_tactile.gaze_y : s_live.gaze_y;
    if (abs(gaze_x) > abs(s_touch_demo.gaze_x)) s_touch_demo.gaze_x = gaze_x;
    if (abs(gaze_y) > abs(s_touch_demo.gaze_y)) s_touch_demo.gaze_y = gaze_y;
    const unsigned shift = abs(s_lcd_pet.pet_dx) + abs(s_lcd_pet.pet_dy);
    const unsigned scale = abs(s_lcd_pet.pet_scale);
    if (shift > s_touch_demo.shift_max) s_touch_demo.shift_max = shift;
    if (scale > s_touch_demo.scale_max) s_touch_demo.scale_max = scale;
}

static int coin_limit(int value, int lower, int upper)
{
    return value < lower ? lower : value > upper ? upper : value;
}

static opal_pet_appearance_input_t coin_features(const opal_ui_contact_t *tap, int held_ms, int gap_ms)
{
    held_ms = coin_limit(held_ms, 0, 2100);
    return (opal_pet_appearance_input_t){
        .action = OPAL_PET_TAP,
        .base_pose = OPAL_PET_HD_NEUTRAL,
        .elapsed_ms = held_ms,
        .effect = coin_limit(tap->travel, 0, 15),
        .activity = coin_limit(held_ms * 127 / 260, 0, 127),
        .contact = true,
        .tracking = tap->travel != 0,
        .gaze_x = coin_limit(((int)tap->first_x - 230) * 127 / 206, -127, 127),
        .gaze_y = coin_limit(((int)tap->first_y - 418) * 127 / 28, -127, 127),
        .head_x = coin_limit(((int)tap->x - tap->first_x) * 7, -127, 127),
        .head_y = coin_limit(((int)tap->y - tap->first_y) * 7, -127, 127),
        .style = coin_limit((gap_ms - 6200) / 42, -127, 127),
        .speed = coin_limit(tap->travel * 7, 0, 127),
    };
}

static bool coin_start(const opal_ui_contact_t *tap, int64_t held_us, int64_t now)
{
    if (s_ui.mini.coin_spinning) return false;
    const int64_t raw_gap = s_coin_last_us ? (now - s_coin_last_us) / 1000 : 6200;
    const int gap_ms = raw_gap > 20000 ? 20000 : (int)raw_gap;
    const int held_ms = held_us >= 2100000 ? 2100 : (int)(held_us / 1000);
    const opal_pet_appearance_input_t features = coin_features(tap, held_ms, gap_ms);
    const opal_pet_coin_decision_t decision = opal_pet_coin_infer(&features);
    const opal_mini_coin_t face = decision.heads ? OPAL_MINI_COIN_HEADS : OPAL_MINI_COIN_TAILS;
    if (!opal_mini_coin_begin(&s_mini_apps, face, now, decision.duration_ms)) return false;
    s_coin_last_us = now;
    s_coin_frames = 0;
    ESP_LOGI(TAG, "coin model: duration=%u ms face=%s held=%d ms",
             (unsigned)decision.duration_ms, decision.heads ? "heads" : "tails", held_ms);
    return true;
}

#include "opal_motion_diag.inc"

static bool launcher_nav(opal_ui_model_t *view, uint16_t x, uint16_t y, opal_ui_page_t dest)
{
    return opal_ui_touch(view, x, y) == OPAL_UI_NAV && view->page == dest;
}

static bool launcher_mini_action(opal_ui_model_t *view, opal_mini_apps_t *apps,
                                 uint16_t x, uint16_t y, uint64_t t, uint32_t rng)
{
    if (opal_ui_touch(view, x, y) != OPAL_UI_MINI_ACTION) return false;
    opal_mini_apply(apps, view->mini_action, t, rng);
    view->mini = opal_mini_snapshot(apps, t);
    return true;
}

/* Run the production touch mapper and timer logic in a local model.
 * No hardware state, output pin, transport or live session is modified. */
static void launcher_diagnostic(void)
{
    opal_ui_model_t check;
    opal_mini_apps_t apps = {0};
    opal_ui_model_init(&check);
    bool ok = check.page == OPAL_UI_IDLE;
    ok &= launcher_nav(&check, 49, 49, OPAL_UI_APPS);
    ok &= launcher_nav(&check, 370, 123, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 90, 194, OPAL_UI_STOPWATCH);
    ok &= launcher_mini_action(&check, &apps, 325, 418, 1000000, 0);
    ok &= launcher_mini_action(&check, &apps, 325, 418, 2350000, 0);
    ok &= check.mini.stopwatch_ds == 13 && !check.mini.stopwatch_running;
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 230, 194, OPAL_UI_COUNTER);
    ok &= opal_ui_touch(&check, 115, 418) == OPAL_UI_NONE;
    ok &= opal_ui_touch(&check, 92, 87) == OPAL_UI_NONE;
    ok &= launcher_mini_action(&check, &apps, 230, 226, 3000000, 0);
    ok &= check.mini.counter == 1;
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 370, 194, OPAL_UI_FOCUS);
    ok &= launcher_mini_action(&check, &apps, 230, 342, 4000000, 0);
    ok &= launcher_mini_action(&check, &apps, 325, 418, 4100000, 0);
    ok &= check.mini.focus_preset_minutes == 5 && check.mini.focus_running;
    ok &= opal_mini_snapshot(&apps, 304100000).focus_finished;
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 90, 280, OPAL_UI_COIN);
    ok &= opal_ui_touch(&check, 230, 418) == OPAL_UI_MINI_ACTION &&
          check.mini_action == OPAL_MINI_COIN_FLIP;
    unsigned coin_results = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const opal_ui_contact_t tap = {.first_x = 80 + i * 42, .first_y = 418,
                                      .x = 80 + i * 42, .y = 418};
        const opal_pet_appearance_input_t features = coin_features(&tap, 62 + i * 91, 3300 + i * 1120);
        const opal_pet_coin_decision_t a = opal_pet_coin_infer(&features);
        const opal_pet_coin_decision_t b = opal_pet_coin_infer(&features);
        ok &= a.duration_ms >= 1000 && a.duration_ms <= 10000 &&
              a.duration_ms == b.duration_ms && a.heads == b.heads;
        coin_results |= a.heads ? 1U : 2U;
        const uint64_t start = 5000000ULL + i * 11000000ULL;
        const uint64_t done = start + 1000ULL * a.duration_ms;
        ok &= opal_mini_coin_begin(&apps, a.heads ? OPAL_MINI_COIN_HEADS : OPAL_MINI_COIN_TAILS,
                                   start, a.duration_ms);
        ok &= opal_mini_snapshot(&apps, done - 1).coin_spinning;
        ok &= !opal_mini_snapshot(&apps, done).coin_spinning;
    }
    ok &= coin_results == 3;
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 230, 280, OPAL_UI_RGB_PANEL);
    ok &= check.rgb_pixels[0].route == OPAL_RGB_HEARTBEAT && check.rgb_pixels[1].route == OPAL_RGB_STATUS;
    ok &= opal_ui_touch(&check, 70, 175) == OPAL_UI_RGB_UPDATE;
    ok &= opal_ui_touch(&check, 212, 237) == OPAL_UI_RGB_UPDATE;
    ok &= check.rgb_pixels[0].hue > 150 && check.rgb_pixels[1].route == OPAL_RGB_STATUS;
    ok &= opal_ui_touch(&check, 410, 394) == OPAL_UI_RGB_UPDATE && check.rgb_pixels[0].brightness > 90;
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 370, 280, OPAL_UI_ENGINEERING_APPS);
    ok &= launcher_nav(&check, 100, 145, OPAL_UI_PIN_GUIDE);
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_ENGINEERING_APPS);
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 90, 370, OPAL_UI_DEVICE_APPS);
    ok &= launcher_nav(&check, 100, 133, OPAL_UI_BATTERY_TREND);
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_DEVICE_APPS);
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS_MORE);
    ok &= launcher_nav(&check, 90, 123, OPAL_UI_APPS);
    ok &= launcher_nav(&check, 90, 194, OPAL_UI_SMART_HOME);
    ok &= opal_ui_touch(&check, 230, 348) == OPAL_UI_NONE;
    ok &= opal_ui_touch(&check, 230, 414) == OPAL_UI_SMART_REFRESH;
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_APPS);
    ok &= launcher_nav(&check, 48, 66, OPAL_UI_IDLE);
    ESP_LOGI(TAG, "launcher mini-test: %s",
             ok ? "PASS stopwatch=13ds counter=1 focus=5m coin=model RGB=manual apps=10 smart=offline" : "FAIL");

    check.pet_preview_mask = (1U << OPAL_INTERACTION_COUNT) - 2U;
    bool map_ok = launcher_nav(&check, 229, 440, OPAL_UI_PET_GUIDE);
    map_ok &= launcher_nav(&check, 399, 43, OPAL_UI_PET_GUIDE) && check.pet_guide_map;
    map_ok &= opal_ui_touch(&check, 125, 408) == OPAL_UI_PREVIEW_INTERACTION &&
              check.pet_preview_action == OPAL_INTERACTION_CROWN_SMILE;
    map_ok &= opal_ui_touch(&check, 332, 408) == OPAL_UI_PREVIEW_INTERACTION &&
              check.pet_preview_action == OPAL_INTERACTION_CLAP;
    map_ok &= launcher_nav(&check, 386, 350, OPAL_UI_PET_GUIDE) && check.pet_map_region == 7U;
    map_ok &= opal_ui_touch(&check, 125, 408) == OPAL_UI_PREVIEW_INTERACTION &&
              check.pet_preview_action == OPAL_INTERACTION_WAVE;
    map_ok &= opal_ui_touch(&check, 332, 408) == OPAL_UI_PREVIEW_INTERACTION &&
              check.pet_preview_action == OPAL_INTERACTION_FIST;
    map_ok &= launcher_nav(&check, 49, 44, OPAL_UI_PET_GUIDE) && !check.pet_guide_map;
    ESP_LOGI(TAG, "pet touch map: %s", map_ok ? "PASS" : "FAIL");
}

static const char *idle_cue_name(unsigned action)
{
    return action == OPAL_PET_IDLE_PEEK ? "peek" : "smile";
}

static void idle_demo_clip(unsigned action, int64_t now)
{
    s_idle_demo.deadline = now + 2000000;
    s_idle_demo.action = action;
    s_idle_demo.visible = 0;
    s_idle_demo.blinks = s_live_perf.shown_blinks;
    opal_idle_cue_start(&s_idle_cue, now, action, 650, s_live_clock.style);
    ESP_LOGI(TAG, "pet idle demo: %s start", idle_cue_name(action));
}

static void idle_demo_presented(int64_t done)
{
    const unsigned action = s_idle_demo.action;
    if (s_idle_cue.action) {
        if (s_idle_demo.frame_change > s_idle_demo.visible) s_idle_demo.visible = s_idle_demo.frame_change;
        return;
    }
    ESP_LOGI(TAG, "pet idle demo: %s visible=%u base=1 blink=%lu", idle_cue_name(action),
             (unsigned)s_idle_demo.visible, (unsigned long)(s_live_perf.shown_blinks - s_idle_demo.blinks));
    s_idle_demo.action = 0;
    if (action == OPAL_PET_IDLE_PEEK) idle_demo_clip(OPAL_PET_IDLE_SMILE, done);
}

static void idle_demo_interrupt(void)
{
    if (!s_idle_demo.action) return;
    s_idle_demo.action = s_idle_cue.action = 0;
    ESP_LOGW(TAG, "pet idle demo: interrupted");
}

static void idle_late_interrupt(void)
{
    if (s_late_idle.action) s_late_idle.action = s_idle_cue.action = 0;
}

static void idle_late_presented(void)
{
    if (s_idle_cue.action) {
        if (s_late_idle.frame_change) s_late_idle.visible = s_late_idle.frame_change;
        return;
    }
    ESP_LOGI(TAG, "pet idle model: late %s visible=%u base=1", idle_cue_name(s_late_idle.action),
             (unsigned)s_late_idle.visible);
    s_late_idle.action = 0;
}

/* The existing USB Serial/JTAG channel is already configured as secondary
 * VFS output. Read its RX FIFO directly without replacing the TX driver. */
static bool diag_poll(int64_t now, bool interrupt_demo, bool touch_only)
{
    bool changed = false;
    if (interrupt_demo) {
        s_pet_demo_next = 0;
        s_diag_follow_start = 0;
        s_diag_art_start = 0;
        changed = touch_only ? arm_release_for_touch(now) : arm_cancel("interrupted by key");
        changed |= diag_touch_cancel(now);
        diag_motion_cancel();
        idle_demo_interrupt();
        idle_late_interrupt();
    }
    uint8_t input[32];
    const unsigned received = usb_serial_jtag_ll_read_rxfifo(input, sizeof(input));
    for (unsigned i = 0; i < received; ++i) {
        const uint8_t c = input[i];
        if (c == '\r') continue;
        if (c != '\n') {
            if (c < 32 || c > 126 || s_diag_length == sizeof(s_diag_line) - 1) s_diag_overflow = true;
            else if (!s_diag_overflow) s_diag_line[s_diag_length++] = (char)c;
            continue;
        }
        s_diag_line[s_diag_length] = '\0';
        if (!s_diag_overflow) {
            unsigned arm = 0;
            if (!strcmp(s_diag_line, "opal yawn-demo")) arm = OPAL_PET_HD_YAWN_LIFT;
            else if (!strcmp(s_diag_line, "opal thumb-demo")) arm = OPAL_PET_HD_THUMB_LIFT;
            else if (!strcmp(s_diag_line, "opal reach-demo")) arm = OPAL_PET_HD_REACH_LIFT;
            (void)opal_smart_home_ingest(&s_smart_home, s_diag_line, now);
            if (arm) {
                const uint16_t peak = arm == OPAL_PET_HD_YAWN_LIFT ? YAWN_PREVIEW_MS :
                                      arm == OPAL_PET_HD_THUMB_LIFT ? 276 : 210;
                if (!interrupt_demo && !s_motion_demo.ready_us && arm_begin(arm, peak, now)) {
                    changed |= diag_touch_cancel(now);
                    s_diag_art_start = s_diag_follow_start = s_pet_demo_next = 0;
                    changed = true;
                } else {
                    ESP_LOGW(TAG, "arm clip: %s unavailable", arm_name(arm));
                }
            } else if (!strcmp(s_diag_line, "opal motion-demo")) {
                changed |= diag_motion_start(now, interrupt_demo);
            } else if (!strcmp(s_diag_line, "opal idle-demo")) {
                if (!interrupt_demo && s_ui.page == OPAL_UI_IDLE && !s_screen_off && !s_shutdown_deadline &&
                    !s_idle_demo.action && (!s_idle_cue.action || s_late_idle.action) && !s_arm.first_pose &&
                    !s_touch_demo.next_us && !s_motion_demo.ready_us && opal_pet_hd_cache_interactions_ready()) {
                    idle_late_interrupt();
                    idle_demo_clip(OPAL_PET_IDLE_PEEK, now);
                } else ESP_LOGW(TAG, "pet idle demo: unavailable");
            } else if (!strcmp(s_diag_line, "opal status")) diag_status();
            else if (!strcmp(s_diag_line, "opal hw-test")) diag_hardware();
            else if (!strcmp(s_diag_line, "opal mini-test")) launcher_diagnostic();
            else if (!s_screen_off && !s_shutdown_deadline && !s_ui.active_io_count &&
                     !s_ui.power_enabled_mask && (!strcmp(s_diag_line, "opal coin-test left") ||
                                                  !strcmp(s_diag_line, "opal coin-test right"))) {
                const bool left = !strcmp(s_diag_line, "opal coin-test left");
                const uint16_t x = left ? 80 : 374;
                const opal_ui_contact_t tap = {.first_x = x, .x = x, .first_y = 418, .y = 418};
                s_ui.page = OPAL_UI_COIN;
                changed |= coin_start(&tap, left ? 62000 : 699000, now);
            }
            else if (!s_screen_off && !s_shutdown_deadline && !s_ui.active_io_count &&
                     !s_ui.power_enabled_mask &&
                     (!strcmp(s_diag_line, "opal apps") || !strcmp(s_diag_line, "opal smart"))) {
                changed |= diag_touch_cancel(now);
                s_diag_art_start = s_diag_follow_start = 0;
                s_pet_demo_next = 0;
                s_ui.page = !strcmp(s_diag_line, "opal smart") ? OPAL_UI_SMART_HOME : OPAL_UI_APPS;
                ESP_LOGI(TAG, "launcher: %s", s_ui.page == OPAL_UI_SMART_HOME ? "smart home" : "apps");
                changed = true;
            }
        }
#ifdef CONFIG_OPAL_DAP_PROBE
        if (!s_diag_overflow) {
            if (!strcmp(s_diag_line, "opal dap arm")) {
                const esp_err_t error = s_screen_off || s_shutdown_deadline ?
                                        ESP_ERR_INVALID_STATE : opal_tools_dap_arm();
                message("DAP ARM", error);
                ESP_LOGI(TAG, "DAP arm: %s", error == ESP_OK ? "queued" : esp_err_to_name(error));
                changed = true;
            } else if (!strcmp(s_diag_line, "opal dap stop")) {
                const esp_err_t error = opal_tools_dap_stop();
                message("DAP STOP", error);
                ESP_LOGI(TAG, "DAP stop: %s", esp_err_to_name(error));
                changed = true;
            } else if (!strcmp(s_diag_line, "opal dap status")) {
                ESP_LOGI(TAG, "DAP: %s", opal_tools_dap_status());
            }
        }
#endif
        if (!s_diag_overflow && !s_screen_off && !s_ui.active_io_count &&
            (s_ui.page == OPAL_UI_HOME || s_ui.page == OPAL_UI_IDLE || s_ui.page == OPAL_UI_PHOTO ||
             s_ui.page == OPAL_UI_APPS || s_ui.page == OPAL_UI_APPS_TOOLS ||
             s_ui.page == OPAL_UI_APPS_MORE || s_ui.page == OPAL_UI_SMART_HOME ||
             s_ui.page == OPAL_UI_COIN)) {
            const bool standard = !strcmp(s_diag_line, "opal pet-demo");
            const bool repeat = !strcmp(s_diag_line, "opal pet-repeat");
            const bool follow_demo = !strcmp(s_diag_line, "opal follow-demo");
            const bool art_demo = !strcmp(s_diag_line, "opal art-demo");
            const bool touch = !strcmp(s_diag_line, "opal touch-demo");
            const bool photo = !strcmp(s_diag_line, "opal photo");
            const bool pet = !strcmp(s_diag_line, "opal pet");
            const bool home = !strcmp(s_diag_line, "opal home");
            if (touch || standard || repeat || follow_demo || art_demo || photo || pet || home) {
                changed |= diag_touch_cancel(now);
                changed |= arm_cancel("interrupted by serial command");
                diag_motion_cancel();
            }
            if (touch && !interrupt_demo && !s_ui.power_enabled_mask) {
                s_ui.page = OPAL_UI_IDLE;
                s_diag_art_start = s_diag_follow_start = 0;
                s_pet_demo_next = 0;
                s_touch_demo.next_us = now + 500000;
                changed = true;
                ESP_LOGI(TAG, "opal touch: demo queued");
            } else if (art_demo) {
                if (opal_pet_hd_cache_pose_count() > 13 || opal_pet_hd_cache_patch_count() > 10) {
                    s_ui.page = OPAL_UI_IDLE;
                    s_pet_demo_next = 0;
                    s_diag_follow_start = 0;
                    s_diag_art_start = now + 350000;
                    s_diag_art_shown = UINT32_MAX;
                    changed = true;
                    ESP_LOGI(TAG, "pet HD: expanded art preview queued");
                } else {
                    ESP_LOGW(TAG, "pet HD: no expanded art atlas");
                }
            } else if (follow_demo) {
                s_diag_art_start = 0;
                s_ui.page = OPAL_UI_IDLE;
                s_pet_demo_next = 0;
                s_diag_follow_start = now + 500000;
                changed = true;
                ESP_LOGI(TAG, "pet follow: directional demo queued");
            } else if (standard || repeat) {
                s_diag_art_start = 0;
                s_diag_follow_start = 0;
                s_ui.page = OPAL_UI_IDLE;
                s_pet_demo_repeat = repeat ? 6 : 0;
                s_pet_demo_next = repeat ? OPAL_PET_DOUBLE_TAP : OPAL_PET_TAP;
                s_pet_demo_at = now + 650000;
                ESP_LOGI(TAG, "opal diag: %s queued", repeat ? "repeat reply demo" : "pet demo");
                changed = true;
            } else if (photo) {
                s_diag_art_start = 0;
                s_pet_demo_next = 0;
                s_diag_follow_start = 0;
                s_ui.photo_back = OPAL_UI_IDLE;
                s_ui.page = OPAL_UI_PHOTO;
                changed = true;
            } else if (pet) {
                s_pet_demo_next = 0;
                s_diag_follow_start = s_diag_art_start = 0;
                s_ui.page = OPAL_UI_IDLE;
                changed = true;
            } else if (home) {
                s_diag_art_start = 0;
                s_pet_demo_next = 0;
                s_diag_follow_start = 0;
                s_ui.page = OPAL_UI_IDLE;
                changed = true;
            }
        }
        s_diag_length = 0;
        s_diag_overflow = false;
    }
    if (s_pet_demo_next && now >= s_pet_demo_at && s_pet.visible) {
        pet_play((opal_pet_action_t)s_pet_demo_next, now, false, OPAL_INTERACTION_NONE);
        s_pet_demo_at = now + 1950000;
        if (s_pet_demo_repeat) {
            if (!--s_pet_demo_repeat) s_pet_demo_next = 0;
        } else if (++s_pet_demo_next >= OPAL_PET_ACTION_COUNT) s_pet_demo_next = 0;
        changed = true;
    }
    return changed;
}

static void update_heartbeat(uint8_t motion)
{
    const int follow = abs(s_follow.head_x) + abs(s_follow.head_y) +
                       (abs(s_follow.gaze_x) + abs(s_follow.gaze_y)) / 2;
    const uint8_t activity = follow > 127 ? 127 : follow > motion ? follow : motion;
    const uint8_t expression = s_pet.visible ? abs(s_expression.amount) : 0;
    opal_board_set_heartbeat_activity(activity, expression);
    if (s_ui.rgb_pixels[0].route == OPAL_RGB_MODEL || s_ui.rgb_pixels[1].route == OPAL_RGB_MODEL) {
        const bool touch = s_tactile.engagement > 20;
        const int gaze = touch ? s_tactile.gaze_x : s_live.gaze_x;
        const int head = touch ? s_tactile.head_y : s_live.head_y;
        const unsigned smile = touch ? s_tactile.smile : s_live.smile;
        opal_board_set_rgb_model(opal_rgb_model_color(gaze, head, smile, activity, expression));
    }
}

static void follow_input(int64_t now, bool visible, const opal_board_input_t *input)
{
    if (!visible) {
        if (s_follow_active || s_follow_contact) {
            opal_pet_follow_reset(&s_follow);
            s_follow_contact = s_follow_active = false;
            s_follow_next = s_follow_last = 0;
        }
        return;
    }
    if (input->touch_pressed) {
        s_follow_contact = opal_ui_pet_touch(input->touch_x, input->touch_y);
        if (s_follow_contact && !s_follow_active) s_follow_next = now;
    }
    if (!input->touch_down) s_follow_contact = false;
    bool down = s_follow_contact;
    uint16_t x = input->touch_x, y = input->touch_y;
    if (s_diag_follow_start && now >= s_diag_follow_start) {
        /* Virtual touch path for USB acceptance. The normal input uses the touch sensor. */
        const uint32_t elapsed = (now - s_diag_follow_start) / 1000;
        const unsigned phase = elapsed / 1050U;
        const unsigned time = elapsed % 1050U;
        if (phase >= 11) s_diag_follow_start = 0;
        else if (phase < 4 && time < 620U) {
            const int travel = (int)(time > 345U ? 345U : time) * 162 / 345;
            x = (uint16_t)(230 + (phase < 2 ? (phase == 0 ? -travel : travel) : 0));
            y = (uint16_t)(230 + (phase >= 2 ? (phase == 2 ? -travel : travel) : 0));
            down = true;
        }
    }
    if ((!down && !s_follow_active) || now < s_follow_next) return;
    const int64_t elapsed_ms = s_follow_last ? (now - s_follow_last) / 1000 : 24;
    const uint16_t delta = (uint16_t)(elapsed_ms >= 36 ? 36 : elapsed_ms <= 16 ? 16 : elapsed_ms);
    opal_pet_follow_step(&s_follow, down, x, y, delta);
    s_follow_next = now + 24000;
    s_follow_last = now;
    s_follow_active = down || s_follow.gaze_x || s_follow.gaze_y || s_follow.head_x ||
                      s_follow.head_y || s_follow.hair_x || s_follow.hair_velocity;
    if (!s_follow_active) s_follow_last = 0;
}

static unsigned follow_look(opal_pet_visual_t *pet, int64_t now)
{
    if (s_diag_follow_start && now >= s_diag_follow_start) {
        const unsigned elapsed = (unsigned)((now - s_diag_follow_start) / 1000);
        const unsigned phase = elapsed / 1050U;
        if (phase >= 4 && phase < 11) {
            static const uint8_t patches[] = {1, 4, 6, 7, 8, 9, 10};
            pet->pose = OPAL_PET_HD_NEUTRAL;
            return elapsed % 1050U < 700U ? patches[phase - 4U] : 0;
        }
    }
    if (!s_follow_active) return 0;
    const int x = s_follow.head_x, y = s_follow.head_y;
    const int gaze_x = s_follow.gaze_x, gaze_y = s_follow.gaze_y;
    unsigned angle = 0;
    if (abs(x) >= abs(y) && abs(x) >= 29) angle = x < 0 ? 9U : 10U;
    else if (abs(y) >= 31) angle = y < 0 ? 11U : 12U;
    if (angle && angle < opal_pet_hd_cache_pose_count() &&
        (s_follow_contact || s_diag_follow_start || pet->action == OPAL_PET_NONE ||
         pet->action == OPAL_PET_STROKE || pet->action == OPAL_PET_FLICK)) {
        pet->pose = angle;
        pet->dx += x / 16;
        pet->dy += y / 19;
    } else if (s_follow_contact && pet->pose == OPAL_PET_HD_CLOSED) pet->pose = OPAL_PET_HD_NEUTRAL;
    if (abs(gaze_x) >= abs(gaze_y) && abs(gaze_x) >= 14) return gaze_x < 0 ? 2U : 3U;
    if (gaze_y < -20) return 5U;
    if (gaze_y > 20) return 4U;
    return 0;
}

static opal_pet_appearance_t expanded_appearance(const opal_pet_visual_t *base, int64_t now,
                                                       unsigned poses, unsigned patches)
{
    if ((poses <= 13 && patches <= 10) || !s_pet.visible || s_diag_follow_start || s_diag_art_start ||
        (!base->action && !s_follow_contact && !s_follow_active)) {
        s_appearance_next = 0;
        return (opal_pet_appearance_t){0};
    }
    if (now < s_appearance_next && base->action == s_appearance_action) return s_appearance;
    const opal_pet_appearance_input_t input = {
        .action = base->action, .base_pose = base->pose, .effect = base->effect,
        .activity = base->activity, .elapsed_ms = base->action ? s_pet.last_tick : 0,
        .contact = s_follow_contact, .tracking = s_follow_active,
        .gaze_x = s_follow.gaze_x, .gaze_y = s_follow.gaze_y,
        .head_x = s_follow.head_x, .head_y = s_follow.head_y, .hair_x = s_follow.hair_x,
        .style = s_pet.variation, .speed = base->action ? s_pet.clip_style.speed : 0,
    };
    s_appearance = opal_pet_appearance_infer(&input);
    s_appearance_action = base->action;
    /* Hold a decoded drawing for a display frame, independent of gesture. */
    s_appearance_next = now + 44000;
    return s_appearance;
}

enum { MESH_PATCH_FIRST = 48U, MESH_PATCH_LAST = 63U, MESH_BROW_FIRST = 64U, MESH_BROW_LAST = 71U, MESH_SWITCH_US = 180000 };

static bool preview_expanded_art(opal_pet_visual_t *pet, unsigned *eye, uint8_t *mouth,
                                 opal_ui_pet_motion_t *motion, unsigned poses, unsigned patches, int64_t now)
{
    if (!s_diag_art_start || now < s_diag_art_start) return false;
    const unsigned full_frames = poses > 13 ? poses - 13 : 0;
    const unsigned overlays = patches > 10 ? patches - 10 : 0;
    const unsigned index = (unsigned)((now - s_diag_art_start) / 650000);
    if (index >= full_frames + overlays) {
        s_diag_art_start = 0;
        ESP_LOGI(TAG, "pet HD: expanded art preview complete");
        return false;
    }
    *pet = (opal_pet_visual_t){0};
    *eye = 0;
    *mouth = 0;
    *motion = (opal_ui_pet_motion_t){0};
    if (index < full_frames) pet->pose = 13 + index;
    else {
        const unsigned overlay = 11 + index - full_frames;
        if (overlay >= MESH_BROW_FIRST && overlay <= MESH_BROW_LAST) {
            pet->pose = OPAL_PET_HD_LOOK_LEFT + (overlay - MESH_BROW_FIRST) / 2U;
            motion->brow_patch = overlay;
            motion->brow_mix = 15;
        } else if (overlay >= MESH_PATCH_FIRST && overlay <= MESH_PATCH_LAST) {
            const unsigned offset = overlay - MESH_PATCH_FIRST;
            pet->pose = OPAL_PET_HD_LOOK_LEFT + offset / 4U;
            if (offset % 4U == 3U) {
                motion->next_mouth = overlay;
                motion->mouth_mix = 15;
            } else if (offset % 4U == 2U) {
                motion->gaze_patch = overlay;
                motion->gaze_mix = 15;
            } else {
                motion->next_eye = overlay;
                motion->eye_mix = 15;
            }
        } else if (overlay < 15 || (overlay >= 32 && overlay <= 39)) {
            *mouth = (uint8_t)overlay;
        } else {
            *eye = overlay;
        }
    }
    if (index != s_diag_art_shown) {
        s_diag_art_shown = index;
        ESP_LOGI(TAG, "pet HD preview: pose=%u eye=%u mouth=%u gaze=%u brow=%u",
                 (unsigned)pet->pose, *eye ? *eye : motion->next_eye,
                 *mouth ? *mouth : motion->next_mouth, motion->gaze_patch, motion->brow_patch);
    }
    return true;
}

static int live_limit(int value, int minimum, int maximum)
{
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

static opal_pet_region_t pet_interaction_region(uint16_t x, uint16_t y)
{
    if (!s_lcd_pet_valid || !s_lcd_pet.pet_hd.pixels) return OPAL_REGION_NONE;
    const unsigned pose = s_lcd_pet.pet_hd.pose;
    if (pose != OPAL_PET_HD_NEUTRAL &&
        (pose < OPAL_PET_HD_LOOK_LEFT || pose > OPAL_PET_HD_LOOK_DOWN))
        return OPAL_REGION_NONE;

    const int width = (int)OPAL_PET_HD_SIZE + live_limit(s_lcd_pet.pet_scale, -20, 12);
    const int left = 230 - width / 2 + live_limit(s_lcd_pet.pet_dx, -24, 24);
    const int top = 214 - width / 2 + live_limit(s_lcd_pet.pet_dy, -24, 24);
    const int dx = x - left, dy = y - top;
    if ((unsigned)dx >= (unsigned)width || (unsigned)dy >= (unsigned)width)
        return OPAL_REGION_NONE;
    const bool eye = opal_ui_pet_eye_hit(&s_lcd_pet, x, y);
    const unsigned step = (OPAL_PET_HD_SIZE << 16) / (unsigned)width;
    const opal_pet_region_t region = opal_pet_region_at((dx * step) >> 16, (dy * step) >> 16, eye);
    if (region == OPAL_REGION_EYE && (!eye || pet_presented_closure(&s_lcd_pet) >= LID_NEAR_SHUT))
        return OPAL_REGION_NONE;
    return region;
}

static bool pet_interaction_begin(opal_pet_interaction_t action, int64_t now)
{
    /* A slower swipe may already have reached its live MoGe view. Let that
     * view recover continuously; a quick swipe can use the full baked clip. */
    if ((action == OPAL_INTERACTION_UP || action == OPAL_INTERACTION_DOWN) &&
        (!s_lcd_pet_valid || s_lcd_pet.pet_hd.pose != OPAL_PET_HD_NEUTRAL || s_lcd_pet.pet_hd.halfway))
        return false;
    if (action != OPAL_INTERACTION_EYE_AVOID) return motion_begin(action, now);
    enum { EYE_CLIP_QUIET_US = 600000 };
    if (!s_lcd_pet_valid || pet_presented_closure(&s_lcd_pet) >= LID_NEAR_SHUT ||
        (s_live_perf.blink_start_us && now - s_live_perf.blink_start_us < EYE_CLIP_QUIET_US) ||
        (s_interaction_eye_us && now - s_interaction_eye_us < EYE_CLIP_QUIET_US) ||
        !motion_begin(action, now)) return false;
    s_interaction_eye_us = now;
    return true;
}

static void tactile_tick(int64_t now, int elapsed, const opal_board_input_t *board)
{
    const bool contact = s_follow_contact;
    if (!contact && !s_live_clock.touch_started) return;
    if (contact) {
        const int width = (s_ui.pet_hd.pixels ? 320 : 315) + live_limit(s_ui.pet_scale, -20, 12);
        const int left = 230 - width / 2 + live_limit(s_ui.pet_dx, -24, 24);
        const int top = 214 - width / 2 + live_limit(s_ui.pet_dy, -24, 24);
        const int x = live_limit(((int)board->touch_x - left) * 320 / width, 0, 319);
        const int y = live_limit(((int)board->touch_y - top) * 320 / width, 0, 319);
        if (!s_live_clock.tactile_down) {
            s_live_clock.mesh_candidate = s_live_clock.mesh_pose;
            s_live_clock.mesh_candidate_since = now;
            s_live_clock.touch_started = now;
            s_live_clock.touch_released = 0;
            s_live_clock.sweep_until = 0;
            s_live_clock.sweep_head_x = s_live_clock.sweep_head_y = 0;
            s_live_clock.touch_x = s_live_clock.origin_x = x;
            s_live_clock.touch_y = s_live_clock.origin_y = y;
            s_live_clock.ambient_head_x = s_live.head_x;
            s_live_clock.ambient_head_y = s_live.head_y;
        }
        const int64_t held = (now - s_live_clock.touch_started) / 1000;
        const opal_pet_tactile_input_t input = {
            .contact = true, .x = x, .y = y, .held_ms = held > 1100 ? 1100 : held,
            .dx = x - s_live_clock.origin_x, .dy = y - s_live_clock.origin_y,
            .vx = (x - s_live_clock.touch_x) * 33 / elapsed,
            .vy = (y - s_live_clock.touch_y) * 33 / elapsed,
            .style = s_live_clock.style, .tick_ms = elapsed,
        };
        opal_pet_tactile_step(&s_tactile, &input);
        const int yaw_sign = input.dx < 0 ? -1 : 1;
        const int pitch_sign = input.dy < 0 ? -1 : 1;
        const bool horizontal_sweep = abs(input.dx) >= 72 && abs(input.dx) >= 2 * abs(input.dy);
        const bool vertical_sweep = abs(input.dy) >= 50 && abs(input.dy) >= 2 * abs(input.dx);
        /* Preserve the learned direction briefly through a drop in engagement. */
        if (!horizontal_sweep || s_live_clock.sweep_head_x * yaw_sign < 0) {
            s_live_clock.sweep_head_x = 0;
        } else if (input.vx * yaw_sign >= 0 && s_tactile.engagement >= 48 &&
                   s_tactile.gaze_x * yaw_sign >= 25 && s_tactile.head_x * yaw_sign >= 9) {
            s_live_clock.sweep_head_x = s_tactile.head_x;
            s_live_clock.sweep_until = now + 180000;
        }
        if (!vertical_sweep || s_live_clock.sweep_head_y * pitch_sign < 0) {
            s_live_clock.sweep_head_y = 0;
        } else if (input.vy * pitch_sign >= 0 && s_tactile.engagement >= 24 &&
                   s_tactile.gaze_y * pitch_sign >= 12 && s_tactile.head_y * pitch_sign >= 2) {
            s_live_clock.sweep_head_y = live_limit(s_tactile.head_y * 3, -18, 18);
            s_live_clock.sweep_until = now + 180000;
        }
        if (!s_live_clock.sweep_head_x && !s_live_clock.sweep_head_y) s_live_clock.sweep_until = 0;
        s_live_clock.velocity_x = live_limit(input.vx * 4, -127, 127);
        s_live_clock.velocity_y = live_limit(input.vy * 4, -127, 127);
        s_live_clock.touch_x = x;
        s_live_clock.touch_y = y;
    } else {
        if (s_live_clock.tactile_down) s_live_clock.touch_released = now;
        const int64_t release = (now - s_live_clock.touch_released) / 1000;
        if (release > 1250) {
            opal_pet_tactile_reset(&s_tactile);
            s_live_clock.touch_started = 0;
        } else {
            const opal_pet_tactile_input_t input = {
                .released_ms = release, .style = s_live_clock.style, .tick_ms = elapsed,
            };
            opal_pet_tactile_step(&s_tactile, &input);
        }
    }
    s_live_clock.tactile_down = contact;
}

static bool live_brow_ambient(int64_t now)
{
    if (s_follow_contact || s_live_clock.tactile_down || s_pet.action ||
        s_arm.first_pose || s_diag_art_start || s_diag_follow_start || s_pet_demo_next || s_touch_demo.next_us)
        return false;
    if (!s_live_clock.touch_started && !s_live_clock.touch_released) return true;
    /* The pose anchor can outlast the tactile expression. Base the brow
     * handoff on the last real interaction and leave head/gaze anchoring alone. */
    const int64_t last_touch = s_live_clock.touch_released > s_live_clock.last_contact ?
                               s_live_clock.touch_released : s_live_clock.last_contact;
    return now - last_touch >= 1800000;
}

static void arm_idle_propose(int64_t now, bool cue_ready)
{
    if (now < s_arm_idle.next || s_pet.trace.deadline_us ||
        !s_lcd_pet_valid || s_lcd_pet.pet_hd.pose != OPAL_PET_HD_NEUTRAL ||
        s_live.display_openness < 101 ||
        opal_pet_hd_cache_pose_count() <= OPAL_PET_HD_YAWN_LOWER) return;
    const int64_t inactive_ms = (now - s_live_clock.last_contact) / 1000;
    if (inactive_ms < 8000) return;
    const int64_t anchor = s_arm_idle.anchor > s_live_clock.last_contact ?
                           s_arm_idle.anchor : s_live_clock.last_contact;
    const int64_t waited_ms = (now - anchor) / 1000;
    const int64_t page_seconds = (now - s_live_clock.entered) / 1000000;
    const opal_pet_idle_input_t input = {
        .waited_ms = waited_ms > 16000 ? 16000 : waited_ms,
        .inactive_ms = inactive_ms > 30000 ? 30000 : inactive_ms,
        .page_seconds = page_seconds > 60 ? 60 : page_seconds,
        .last_human = s_live_clock.last_action,
        .last_idle = s_arm_idle.previous,
        .style = s_live_clock.style,
        .accent = (int)s_live_clock.accent * 2 - 127,
        .first = !s_arm_idle.anchor,
    };
    const opal_pet_idle_output_t choice = opal_pet_idle_infer(&input);
    s_arm_idle.anchor = now;
    s_arm_idle.previous = choice.action;
    s_arm_idle.next = now + (int64_t)choice.interval_ms * 1000;
    if (choice.action == OPAL_PET_IDLE_DROWSY) {
        const uint16_t peak = 460U + choice.dwell_ms / 5U;
        if (arm_begin(OPAL_PET_HD_YAWN_LIFT, peak, now)) {
            s_late_idle.last_yawn_us = now;
            ESP_LOGI(TAG, "pet idle model: yawn after %lu ms quiet", (unsigned long)inactive_ms);
        }
    } else if (cue_ready && (choice.action == OPAL_PET_IDLE_PEEK || choice.action == OPAL_PET_IDLE_SMILE) &&
               (!s_arm_idle.last_cue || (s_arm_idle.last_cue < s_live_clock.last_contact &&
                now - s_arm_idle.last_cue >= OPAL_IDLE_CUE_REFRACTORY_US))) {
        idle_late_interrupt();
        opal_idle_cue_start(&s_idle_cue, now, choice.action, choice.dwell_ms, s_live_clock.style);
        s_arm_idle.last_cue = now;
        ESP_LOGI(TAG, "pet idle model: %s after %lu ms quiet", idle_cue_name(choice.action), (unsigned long)inactive_ms);
    }
}

static void idle_late_step(int64_t now, bool ready)
{
    if (!s_live_clock.last_tick || s_late_idle.sampled_tick == s_live_clock.last_tick) return;
    s_late_idle.sampled_tick = s_live_clock.last_tick;
    if (s_late_idle.phase++ & 3U) return;

    int8_t features[OPAL_IDLE_LONG_FEATURES];
    memcpy(features, s_live.hidden, sizeof(s_live.hidden));
    const int gaze = s_live.gaze_x;
    const int direction = gaze < 0 ? -1 : 1;
    const int gaze_delta = gaze - s_late_idle.previous_gaze;
    features[48] = live_limit(gaze * 4, -127, 127);
    features[49] = live_limit(s_live.gaze_y * 4, -127, 127);
    features[50] = live_limit(s_live.head_x * 6, -127, 127);
    features[51] = live_limit(s_live.head_y * 6, -127, 127);
    features[52] = live_limit(s_live.smile * 4, 0, 127);
    features[53] = (int)s_live.display_openness - 127;
    features[54] = live_limit(gaze_delta * 8, -127, 127);
    features[55] = live_limit(((int)s_live.smile - s_late_idle.previous_smile) * 16, -127, 127);
    features[56] = s_live_clock.style;
    features[57] = (int)s_live_clock.accent * 2 - 127;
    features[58] = live_limit(abs(gaze) * 5, 0, 127);
    features[59] = live_limit((abs(gaze) - abs(s_live.gaze_y)) * 5, -127, 127);
    features[60] = live_limit(direction * s_live.head_x * 7, -127, 127);
    features[61] = live_limit(direction * gaze_delta * 10, -127, 127);
    features[62] = live_limit(direction * s_late_idle.previous_gaze * 5, -127, 127);
    features[63] = live_limit(s_expression.amount * 2, -127, 127);
    s_late_idle.previous_gaze = gaze;
    s_late_idle.previous_smile = s_live.smile;

    const unsigned pose = s_lcd_pet.pet_hd.pose;
    const bool along_gaze = pose == OPAL_PET_HD_NEUTRAL ||
                            pose == (gaze < 0 ? OPAL_PET_HD_LOOK_LEFT : OPAL_PET_HD_LOOK_RIGHT);
    const unsigned eligible = (along_gaze && abs(gaze) >= 5 && abs(gaze) <= 21 ? 1U : 0U) |
                              (s_expression.amount <= 44 ? 2U : 0U);
    const int64_t quiet_us = now - s_live_clock.last_contact;
    const bool enabled = ready && s_lcd_pet_valid && !s_idle_demo.action && !s_idle_cue.action &&
                         !s_late_idle.action && !s_pet.trace.deadline_us && s_live.display_openness >= 101 &&
                         quiet_us >= 24000000 && s_late_idle.last_yawn_us &&
                         now - s_late_idle.last_yawn_us >= 3000000 && s_arm_idle.next - now >= 1800000 &&
                         (!s_arm_idle.last_cue || now - s_arm_idle.last_cue >= OPAL_IDLE_CUE_REFRACTORY_US);
    const unsigned action = opal_idle_long_step(&s_late_idle.head, (uint32_t)(now / 1000), features, eligible, enabled);
    if (!action) return;
    s_late_idle.action = action;
    s_late_idle.visible = 0;
    opal_idle_cue_start(&s_idle_cue, now, action, 500, direction);
    ESP_LOGI(TAG, "pet idle model: late %s after %lu ms quiet", idle_cue_name(action),
             (unsigned long)(quiet_us / 1000));
}

static bool live_tick(int64_t now, const opal_board_input_t *board)
{
    if (!s_pet.visible) {
        memset(&s_live_clock, 0, sizeof(s_live_clock));
        memset(&s_arm_idle, 0, sizeof(s_arm_idle));
        idle_late_interrupt();
        if (s_late_idle.sampled_tick) memset(&s_late_idle, 0, sizeof(s_late_idle));
        s_arm_resume_us = 0;
        return false;
    }
    if (!s_live_clock.entered) {
        const uint32_t seed = ((uint32_t)now ^ ((uint32_t)now >> 11)) * UINT32_C(0x7feb352d);
        s_live_clock.entered = s_live_clock.last_contact = now;
        s_live_clock.next = now;
        s_live_clock.style = (int)(seed % 255U) - 127;
        s_live_clock.accent = (seed >> 17) & 127U;
        opal_pet_live_reset(&s_live);
        s_live_brow = (opal_pet_live_brow_t){0};
        s_expression = (opal_pet_expression_t){0};
        opal_pet_tactile_reset(&s_tactile);
        memset(&s_live_perf, 0, sizeof(s_live_perf));
    }
    if (s_follow_contact) s_live_clock.last_contact = now;
    if (now < s_live_clock.next && s_follow_contact == s_live_clock.tactile_down) return true;
    if (now < s_live_clock.next) s_live_clock.next = now;
    s_live_clock.next += 33000;
    if (s_live_clock.next <= now) s_live_clock.next = now + 33000;
    const int64_t elapsed = s_live_clock.last_tick ? (now - s_live_clock.last_tick) / 1000 : 33;
    s_live_clock.last_tick = now;
    const uint8_t tick = elapsed < 16 ? 16 : elapsed > 55 ? 55 : elapsed;
    const int64_t inference_start = esp_timer_get_time();
    tactile_tick(now, tick, board);
    const int64_t idle = (now - s_live_clock.last_contact) / 1000;
    const int64_t age = (now - s_live_clock.entered) / 1000000;
    const opal_pet_live_input_t input = {
        .contact = s_follow_contact,
        .eye_contact = s_follow_contact && s_lcd_pet_valid &&
                       (s_live.touch_was_down || pet_presented_closure(&s_lcd_pet) < LID_NEAR_SHUT) &&
                       opal_ui_pet_eye_hit(&s_lcd_pet, board->touch_x, board->touch_y),
        .action = s_pet.action ? s_pet.action : idle < 1500 ? s_live_clock.last_action : 0,
        .target_x = live_limit(((int)board->touch_x - 230) * 127 / 230, -127, 127),
        .target_y = live_limit(((int)board->touch_y - 230) * 127 / 230, -127, 127),
        .velocity_x = s_live_clock.velocity_x, .velocity_y = s_live_clock.velocity_y,
        .style = s_live_clock.style, .accent = s_live_clock.accent,
        .idle_ms = idle > UINT16_MAX ? UINT16_MAX : idle,
        .page_seconds = age > UINT16_MAX ? UINT16_MAX : age,
        .tick_ms = tick,
    };
    opal_pet_live_step(&s_live, &input);
    opal_pet_live_brow_step(&s_live_brow, &s_live, tick, live_brow_ambient(now));
    opal_pet_expression_step(&s_expression, tick, s_live.smile, s_tactile.smile, s_tactile.brow,
                             s_tactile.engagement, s_pet.last_visual.activity, s_follow_contact);
    const uint32_t inference_us = esp_timer_get_time() - inference_start;
    ++s_live_perf.infer_ticks;
    s_live_perf.infer_us += inference_us;
    if (inference_us > s_live_perf.max_infer_us) s_live_perf.max_infer_us = inference_us;
    if (!s_arm.first_pose && !s_follow_contact && !s_pet.action &&
        !s_diag_art_start && !s_diag_follow_start && !s_pet_demo_next) {
        ++s_live_perf.steps;
        const bool closed = s_live.openness < 24;
        if (closed && !s_live_perf.closed) ++s_live_perf.blinks;
        s_live_perf.closed = closed;
        if ((abs(s_live.gaze_x) + abs(s_live.gaze_y) > 6) &&
            (abs(s_live.head_x) + abs(s_live.head_y) > 4) && abs(s_live.hair_x) > 5 &&
            (s_live.smile > 10 || s_live.openness < 105))
            ++s_live_perf.combined;
    }
    return true;
}

static unsigned live_gaze_id(int x, int y)
{
    const int ax = abs(x), ay = abs(y);
    if (ax >= 5 && ay >= 5 && ax * 2 >= ay && ay * 2 >= ax)
        return (y < 0 ? 44 : 46) + (x > 0);
    if (ax >= ay) return x < 0 ? 40 : 41;
    return y < 0 ? 42 : 43;
}

static uint8_t live_blend(const uint8_t *ids, unsigned count, unsigned amount, uint8_t *next, uint8_t *mix)
{
    const unsigned index = amount / 15U;
    if (index >= count - 1U) return ids[count - 1U];
    *mix = amount % 15U;
    *next = *mix ? ids[index + 1U] : 0;
    return ids[index];
}

/* Compare the aperture across the front and the outer/half-angle atlases.
 * Front has four equal 15-unit blend segments. The angle atlas has two. */
static unsigned pet_presented_closure(const opal_ui_model_t *m)
{
    if (m->pet_pose == OPAL_PET_HD_CLOSED || m->pet_patch == OPAL_PET_HD_PATCH_BLINK)
        return 60;
    const unsigned pose = m->pet_hd.pose;
    const unsigned patch = m->pet_patch, mix = m->pet_motion.eye_mix;
    const unsigned next = m->pet_motion.next_eye;
    if (pose == OPAL_PET_HD_NEUTRAL) {
        const unsigned level = patch >= 24U && patch <= 27U ? (patch - 23U) * 15U : 0U;
        return level + (next >= 24U && next <= 27U ? mix : 0U);
    }
    if (pose < OPAL_PET_HD_LOOK_LEFT || pose > OPAL_PET_HD_LOOK_DOWN) return 0;
    const unsigned closed = MESH_PATCH_FIRST + (pose - OPAL_PET_HD_LOOK_LEFT) * 4U;
    if (patch == closed) return 60;
    return (patch == closed + 1U ? 30U : 0U) +
           (next == closed || next == closed + 1U ? mix * 2U : 0U);
}

static void pet_legacy_recross(const opal_ui_model_t *m, int64_t now, unsigned closure)
{
    const unsigned pose = m->pet_hd.pose;
    const bool angled = pose >= OPAL_PET_HD_LOOK_LEFT && pose <= OPAL_PET_HD_LOOK_DOWN;
    const bool closed = s_live.aperture_feedback <= (angled ? 13U : 6U);
    if (closed && !s_live_perf.legacy_closed) {
        const int64_t gap = now - s_live_perf.legacy_blink_start_us;
        if (s_live_perf.legacy_blink_start_us && gap <= 200000) {
            ESP_LOGI(TAG, "pet lid recross: legacy-gap=%lu ms source=%u/%u/%u pose=%u/%u %u/%u %u/%u shown=%u closure=%u/60",
                     (unsigned long)(gap / 1000), s_live_perf.legacy_lid, s_live_perf.legacy_gap_lid,
                     s_live.aperture_feedback, s_live_perf.legacy_pose, s_live_perf.legacy_half,
                     s_live_perf.legacy_gap_pose, s_live_perf.legacy_gap_half, pose, m->pet_hd.halfway,
                     s_live.openness, closure);
        }
        s_live_perf.legacy_blink_start_us = now;
        s_live_perf.legacy_pose = pose;
        s_live_perf.legacy_half = m->pet_hd.halfway;
        s_live_perf.legacy_lid = s_live.aperture_feedback;
    } else if (!closed && s_live_perf.legacy_closed) {
        s_live_perf.legacy_gap_pose = pose;
        s_live_perf.legacy_gap_half = m->pet_hd.halfway;
        s_live_perf.legacy_gap_lid = s_live.aperture_feedback;
    }
    s_live_perf.legacy_closed = closed;
}

static void pet_lids_presented(int64_t now)
{
    const unsigned closure = pet_presented_closure(&s_lcd_pet);
    pet_legacy_recross(&s_lcd_pet, now, closure);
    if (closure <= LID_REARM) s_live_perf.blink_needs_reopen = false;
    const bool closed = s_live_perf.blink_presented;
    if (closed ? closure > LID_EXIT_CLOSURE :
        (s_live_perf.blink_needs_reopen || closure < LID_NEAR_SHUT)) return;
    s_live_perf.blink_presented = !closed;
    const uint32_t elapsed_ms = s_live_perf.blink_start_us ?
        (uint32_t)((now - s_live_perf.blink_start_us) / 1000) : 0;
    if (!closed) {
        s_live_perf.blink_needs_reopen = true;
        ++s_live_perf.shown_blinks;
        if (elapsed_ms && (!s_live_perf.min_blink_gap_ms || elapsed_ms < s_live_perf.min_blink_gap_ms))
            s_live_perf.min_blink_gap_ms = elapsed_ms;
        s_live_perf.blink_start_us = now;
    } else {
        if (!s_live_perf.min_blink_ms || elapsed_ms < s_live_perf.min_blink_ms)
            s_live_perf.min_blink_ms = elapsed_ms;
        if (elapsed_ms > s_live_perf.max_blink_ms) s_live_perf.max_blink_ms = elapsed_ms;
    }
}

static int tactile_sweep_yaw(int64_t now)
{
    return now < s_live_clock.sweep_until ? s_live_clock.sweep_head_x : 0;
}

static int tactile_sweep_pitch(int64_t now)
{
    return now < s_live_clock.sweep_until ? s_live_clock.sweep_head_y : 0;
}

/* Record the gaze cue only after a completed panel transfer. */
static void note_presented_yaw_reversal(int64_t done)
{
    const unsigned pose = s_lcd_pet.pet_hd.pose;
    const opal_ui_pet_motion_t *eye = &s_lcd_pet.pet_motion;
    s_lcd_yaw_reversal_pose = OPAL_PET_HD_NEUTRAL;
    if (!s_lcd_pet_valid || (pose != OPAL_PET_HD_LOOK_LEFT && pose != OPAL_PET_HD_LOOK_RIGHT) ||
        !eye->projected_gaze || eye->gaze_mix < 4 || pet_presented_closure(&s_lcd_pet) >= 30) return;
    const unsigned opposite = (pose - OPAL_PET_HD_LOOK_LEFT) ^ 1U;
    if (eye->gaze_patch == opal_pet_hd_cross_gaze_slot(pose, s_lcd_pet.pet_hd.halfway, opposite)) {
        s_lcd_yaw_reversal_pose = pose;
        s_lcd_yaw_reversal_us = done;
    }
}

/* Pose order and patch blocks belong to the mesh-derived OPH3 atlas. */
static unsigned live_mesh_pose(int64_t now, bool ready, int x, int y)
{
    if (!ready) {
        s_live_clock.mesh_pose = OPAL_PET_HD_NEUTRAL;
        s_live_clock.mesh_candidate = OPAL_PET_HD_NEUTRAL;
        s_live_clock.mesh_candidate_since = now;
        return OPAL_PET_HD_NEUTRAL;
    }

    const unsigned sx = abs(x) * 6;
    const unsigned sy = abs(y) * 9;
    unsigned candidate = OPAL_PET_HD_NEUTRAL;
    if (sx >= 54 && sx >= sy) candidate = x < 0 ? OPAL_PET_HD_LOOK_LEFT : OPAL_PET_HD_LOOK_RIGHT;
    else if (sy >= 54) candidate = y < 0 ? OPAL_PET_HD_LOOK_UP : OPAL_PET_HD_LOOK_DOWN;

    const unsigned current = s_live_clock.mesh_pose;
    const int directional[] = {-x * 6, x * 6, -y * 9, y * 9};
    if (current >= OPAL_PET_HD_LOOK_LEFT && current <= OPAL_PET_HD_LOOK_DOWN) {
        const int strength = directional[current - OPAL_PET_HD_LOOK_LEFT];
        if (strength >= 30 && (int)(sx > sy ? sx : sy) <= strength + 24) candidate = current;
        if (candidate != current) candidate = OPAL_PET_HD_NEUTRAL;
    }

    const bool recent_release = s_live_clock.touch_released && now - s_live_clock.touch_released <= 230000;
    const bool confident_swipe = tactile_sweep_yaw(now) ||
                                 ((s_follow_contact || recent_release) &&
                                  s_tactile.engagement >= 74 && abs(s_tactile.head_x) >= 20);
    int dwell_us = tactile_sweep_pitch(now) ? (candidate == OPAL_PET_HD_NEUTRAL ? 48000 : 54000) :
                        confident_swipe ? (candidate == OPAL_PET_HD_NEUTRAL ? 66000 : 90000) : MESH_SWITCH_US;
    /* A retreat from a lateral pose can reach neutral while the new pose still waits for head evidence. */
    if (dwell_us == MESH_SWITCH_US && candidate == OPAL_PET_HD_NEUTRAL && s_follow_contact &&
        (current == OPAL_PET_HD_LOOK_LEFT || current == OPAL_PET_HD_LOOK_RIGHT)) {
        const int retreat = current == OPAL_PET_HD_LOOK_LEFT ? 1 : -1;
        const int travel = s_live_clock.velocity_x * retreat;
        const int gaze = s_tactile.gaze_x * retreat;
        const int head = s_tactile.head_x * retreat;
        const bool shown_reversal = s_lcd_pet_valid && s_lcd_yaw_reversal_pose == current &&
            s_lcd_yaw_reversal_us >= s_live_clock.touch_started && now - s_lcd_yaw_reversal_us <= 100000;
        if (shown_reversal && head >= -3 && travel >= 2 * abs(s_live_clock.velocity_y)) {
            const int gaze_confidence = live_limit((gaze - 16) * 6, 0, 127);
            const int travel_confidence = live_limit((travel - 12) * 4, 0, 127);
            const int presence_confidence = live_limit((s_tactile.engagement - 45) * 6, 0, 127);
            int confidence = gaze_confidence < travel_confidence ? gaze_confidence : travel_confidence;
            if (presence_confidence < confidence) confidence = presence_confidence;
            dwell_us -= (MESH_SWITCH_US - 66000) * confidence / 127;
        }
    }
    if (candidate != s_live_clock.mesh_candidate) {
        s_live_clock.mesh_candidate = candidate;
        s_live_clock.mesh_candidate_since = now;
    } else if (now - s_live_clock.mesh_candidate_since >= dwell_us) {
        s_live_clock.mesh_pose = candidate;
    }
    return s_live_clock.mesh_pose;
}

static unsigned live_target_pose(unsigned poses, unsigned patches, int64_t now, bool tactile, int peek)
{
    const int presence = tactile ? s_tactile.engagement : 0;
    const int rest = 127 - presence;
    const int returning = tactile && s_live_clock.touch_released ?
                          live_limit((now - s_live_clock.touch_released) / 4000, 0, 127) : 0;
    /* Let the touch model take over from the entry angle during a sustained contact. */
    const int64_t touch_end = s_live_clock.touch_released ? s_live_clock.touch_released : now;
    const int64_t touch_age = s_live_clock.touch_started ? touch_end - s_live_clock.touch_started : 0;
    const int takeover = touch_age >= 635000 ? 127 : (int)(touch_age / 5000);
    const int captured = (127 - returning) * (127 - takeover) / 127;
    const int ambient_x = (s_live_clock.ambient_head_x * captured + s_live.head_x * returning) / 127;
    const int ambient_y = (s_live_clock.ambient_head_y * captured + s_live.head_y * returning) / 127;
    int head_x = tactile ? (ambient_x * rest + s_tactile.head_x * presence) / 127 : s_live.head_x;
    int head_y = tactile ? (ambient_y * rest + s_tactile.head_y * presence) / 127 : s_live.head_y;
    if (!tactile) head_x += peek * 13 / 127;
    const int sweep_yaw = tactile ? tactile_sweep_yaw(now) : 0;
    if (sweep_yaw) {
        head_x = sweep_yaw;
        head_y /= 2;
    }
    const int sweep_pitch = tactile ? tactile_sweep_pitch(now) : 0;
    if (sweep_pitch) {
        head_x /= 2;
        head_y = sweep_pitch;
    }
    const unsigned minimum_patches = tactile ? MESH_BROW_LAST : MESH_PATCH_LAST;
    return live_mesh_pose(now, poses > OPAL_PET_HD_LOOK_DOWN && patches >= minimum_patches, head_x, head_y);
}

static void live_face(opal_pet_visual_t *pet, unsigned *eye, uint8_t *mouth,
                      opal_ui_pet_motion_t *motion, unsigned patches, bool tactile, bool ambient_brow,
                      unsigned gain, opal_idle_cue_layers_t cue)
{
    const int presence = tactile ? s_tactile.engagement : 0;
    const int rest = 127 - presence;
    motion->tactile = tactile;
    unsigned close = 100U - live_limit(s_live.display_openness, 0, 100);
    const int gaze_x = tactile ? s_tactile.gaze_x : cue.peek * 24 / 127;
    const int gx = (s_live.gaze_x * rest / 127 + gaze_x) * (int)gain / 127;
    const int gy = (s_live.gaze_y * rest / 127 + (tactile ? s_tactile.gaze_y : 0)) * (int)gain / 127;
    /* Tactile lids contribute a squint. The temporal model alone controls blinks. */
    const unsigned squint = tactile ? s_tactile.close * 28U / 127U : 0U;
    if (squint > close) close = squint;
    close = close * gain / 127;
    if (patches < 47U) {
        *eye = close >= 63 ? OPAL_PET_HD_PATCH_BLINK : 0;
        if (!patches && *eye) pet->pose = OPAL_PET_HD_CLOSED;
        *mouth = 0;
        return;
    }

    const int brow = (ambient_brow ? s_live_brow.mix * 2 + (abs(cue.peek) + cue.smile) / 9 :
                      tactile ? s_tactile.brow : 0) *
                     (int)gain / 127;
    if (brow && (pet->pose == OPAL_PET_HD_NEUTRAL ||
                 (pet->pose >= OPAL_PET_HD_LOOK_LEFT && pet->pose <= OPAL_PET_HD_LOOK_DOWN))) {
        const unsigned id = pet->pose == OPAL_PET_HD_NEUTRAL ? 30U + (brow > 0) :
                            MESH_BROW_FIRST + (pet->pose - OPAL_PET_HD_LOOK_LEFT) * 2U + (brow > 0);
        if (id <= patches) {
            motion->brow_mix = ambient_brow ? live_limit(abs(brow), 0, 15) : live_limit(abs(brow), 0, 75) * 15 / 75;
            motion->brow_patch = motion->brow_mix ? id : 0;
        }
    }
    const int angle_index = pet->pose == OPAL_PET_HD_NEUTRAL ? -1 :
                            (int)pet->pose - OPAL_PET_HD_LOOK_LEFT;
    const unsigned mouth_patches = s_ui.pet_hd.atlas ? opal_pet_hd_patch_count(s_ui.pet_hd.atlas) : patches;
    opal_pet_expression_t expression = s_expression;
    if (!tactile && expression.amount < 54)
        expression.amount += (54 - expression.amount) * cue.smile / 127;
    expression.amount = expression.amount * (int)gain / 127;
    const opal_pet_expression_layers_t lips = opal_pet_expression_patch(&expression, angle_index, mouth_patches);
    *mouth = lips.patch;
    motion->next_mouth = lips.next;
    motion->mouth_mix = lips.mix;
    if (pet->pose == OPAL_PET_HD_NEUTRAL) {
        static const uint8_t lids[] = {0, 24, 25, 26, 27};
        const int magnitude = live_limit((abs(gx) + abs(gy)) / 2, 0, 27);
        motion->gaze_mix = magnitude * 15 / 27;
        motion->gaze_patch = motion->gaze_mix ? live_gaze_id(gx, gy) : 0;
        *eye = live_blend(lids, sizeof(lids), close * 60U / 100U, &motion->next_eye, &motion->eye_mix);
        return;
    }

    const unsigned angle = pet->pose - OPAL_PET_HD_LOOK_LEFT;
    const unsigned first = MESH_PATCH_FIRST + angle * 4U;
    const uint8_t lids[] = {0, first + 1U, first};
    const int directional[] = {-gx, gx, -gy, gy};
    const unsigned look = abs(gx) >= abs(gy) ? (gx > 0) : 2U + (gy > 0);
    const int forward = directional[angle] > 0 ? directional[angle] : 0;
    const int cross = directional[look] - forward;
    const bool engaged = tactile && (s_follow_contact || s_tactile.engagement >= 24);
    if (engaged && s_ui.pet_hd.gaze_atlas && look != angle && cross > 3) {
        /* Let the closing lid cover the iris completely as it passes halfway. */
        const unsigned visibility = 50 - live_limit(close, 35, 50);
        motion->gaze_mix = live_limit(cross, 0, 27) * visibility / 27;
        if (motion->gaze_mix) {
            motion->gaze_patch = opal_pet_hd_cross_gaze_slot(pet->pose, s_ui.pet_hd.halfway, look);
            motion->projected_gaze = true;
        }
    } else {
        motion->gaze_mix = live_limit(forward, 0, 27) * 15 / 27;
        motion->gaze_patch = motion->gaze_mix ? first + 2U : 0;
    }
    *eye = live_blend(lids, sizeof(lids), close * 30U / 100U, &motion->next_eye, &motion->eye_mix);
}

static unsigned idle_cue_face_change(unsigned action, opal_pet_visual_t pet, unsigned patches, bool ambient_brow,
                                     unsigned gain, uint8_t mouth, const opal_ui_pet_motion_t *motion)
{
    unsigned base_eye;
    uint8_t base_mouth;
    opal_ui_pet_motion_t base = {0};
    live_face(&pet, &base_eye, &base_mouth, &base, patches, false, ambient_brow,
              gain, (opal_idle_cue_layers_t){0});
    if (action == OPAL_PET_IDLE_PEEK)
        return motion->gaze_patch != base.gaze_patch ? motion->gaze_mix + base.gaze_mix :
               abs((int)motion->gaze_mix - base.gaze_mix);
    if (mouth != base_mouth || motion->next_mouth != base.next_mouth)
        return 15;
    return abs((int)motion->mouth_mix - base.mouth_mix);
}

static uint8_t alternate_pose(unsigned pose, unsigned count, int8_t style)
{
    static const uint8_t alternate[32] = {
        [OPAL_PET_HD_WAVE_UP] = 34, [OPAL_PET_HD_CLAP_SETTLE] = 38,
        [OPAL_PET_HD_PEEK_LEAN] = 33, [OPAL_PET_HD_PEEK_FINGER] = 35,
        [OPAL_PET_HD_PEEK_THUMBS_UP] = 32, [OPAL_PET_HD_PEEK_SETTLE] = 41,
        [OPAL_PET_HD_DROWSY_REST] = 40, [OPAL_PET_HD_DROWSY_AWAKE] = 36,
        [OPAL_PET_HD_GLINT_POINT] = 39, [OPAL_PET_HD_GLINT_SETTLE] = 37,
    };
    const unsigned second = pose < sizeof(alternate) ? alternate[pose] : 0;
    return style >= 12 && second && second < count ? second : pose;
}

static void follow_report(void)
{
    int values[4];
    for (unsigned direction = 0; direction < 4; ++direction) {
        opal_pet_follow_t probe = {0};
        const int dx = direction == 0 ? -9 : direction == 1 ? 9 : 0;
        const int dy = direction == 2 ? -9 : direction == 3 ? 9 : 0;
        for (int i = 0; i < 16; ++i)
            opal_pet_follow_step(&probe, true, 230 + dx * i, 230 + dy * i, 24);
        values[direction] = direction < 2 ? probe.head_x : probe.head_y;
    }
    ESP_LOGI(TAG, "pet follow: %u B, head left/right/up/down=%d/%d/%d/%d, self-test=%s",
             (unsigned)opal_pet_follow_model_size(), values[0], values[1], values[2], values[3],
             values[0] < 0 && values[1] > 0 && values[2] < 0 && values[3] > 0 ? "passed" : "FAIL");
}

static bool update_view(int64_t now, const opal_board_input_t *input)
{
    bool dirty = false;
    const bool photo_visible = !s_screen_off && s_ui.page == OPAL_UI_PHOTO;
    const bool tilt_visible = !s_screen_off && s_ui.page == OPAL_UI_TILT_ALARM;
    const bool imu_visible = !s_screen_off && (s_ui.page == OPAL_UI_IMU || tilt_visible);
    /* The two screens share a single BMI270 driver. Release the old view
     * before starting the other one, regardless of navigation direction. */
    if (!photo_visible && s_photo_entered) {
        opal_photo_leave();
        s_photo_entered = false;
        s_ui.photo_ready = false;
    }
    if (!imu_visible && s_imu_entered) {
        opal_imu_view_leave();
        s_imu_entered = false;
        s_ui.imu_live = s_ui.imu_valid = s_ui.imu_angles_valid = false;
    }
    if (imu_visible && !s_imu_entered) {
        opal_imu_view_enter();
        s_imu_entered = true;
        dirty = true;
    }
    if (imu_visible) {
        dirty |= opal_imu_view_tick(now);
        opal_imu_view_status_t imu;
        opal_imu_view_get_status(&imu);
        s_ui.imu_live = imu.state != OPAL_IMU_VIEW_OFFLINE;
        s_ui.imu_valid = imu.state == OPAL_IMU_VIEW_LIVE;
        s_ui.imu_angles_valid = imu.angles_valid && s_ui.imu_valid;
        s_ui.accel_mg[0] = imu.x_mg;
        s_ui.accel_mg[1] = imu.y_mg;
        s_ui.accel_mg[2] = imu.z_mg;
        s_ui.pitch_deg = imu.pitch_deg;
        s_ui.roll_deg = imu.roll_deg;
        if (tilt_visible && s_ui.imu_valid && !s_ui.imu_angles_valid) {
            const int64_t lateral = (int64_t)imu.y_mg * imu.y_mg + (int64_t)imu.z_mg * imu.z_mg;
            if (abs(imu.x_mg) >= 750 && abs(imu.x_mg) <= 1250 && lateral < 10000) {
                s_ui.imu_angles_valid = true;
                s_ui.pitch_deg = imu.x_mg > 0 ? -90 : 90;
                s_ui.roll_deg = 0;
            }
        }
    }
    if (!s_screen_off && (tilt_visible || s_ui.page == OPAL_UI_METRONOME)) {
        const unsigned alerts = opal_device_tick(&s_device_apps, now,
            tilt_visible && s_ui.imu_angles_valid, s_ui.pitch_deg, s_ui.roll_deg);
        if (alerts && s_ui.sound) {
            const int hz = (alerts & OPAL_DEVICE_ALERT_TILT) ? 3200 :
                           (alerts & OPAL_DEVICE_METRONOME_ACCENT) ? 2400 : 1500;
            opal_board_feedback_preview(s_ui.sound_volume, hz);
        }
    }
    if (s_ui.page == OPAL_UI_BATTERY_TREND || s_ui.page == OPAL_UI_SCREEN_TEST ||
        s_ui.page == OPAL_UI_TILT_ALARM || s_ui.page == OPAL_UI_METRONOME) {
        const opal_device_apps_view_t next = opal_device_snapshot(&s_device_apps);
        const opal_device_apps_view_t *prev = &s_ui.devices;
        dirty |= next.battery_day != prev->battery_day || next.screen_color != prev->screen_color ||
                 next.tilt_valid != prev->tilt_valid || next.tilt_angle != prev->tilt_angle ||
                 next.tilt_armed != prev->tilt_armed || next.tilt_exceeded != prev->tilt_exceeded ||
                 next.tilt_threshold != prev->tilt_threshold || next.metronome_running != prev->metronome_running ||
                 next.metronome_beat != prev->metronome_beat || next.bpm != prev->bpm ||
                 memcmp(next.battery_percent, prev->battery_percent, sizeof(next.battery_percent)) != 0;
        s_ui.devices = next;
    }
    const unsigned poses = opal_pet_hd_cache_pose_count();
    const unsigned patches = opal_pet_hd_cache_patch_count();
    const bool continuous = live_tick(now, input);
    const bool ambient = continuous && !s_pet.action && !s_follow_contact &&
                         !s_diag_follow_start && !s_diag_art_start && !s_pet_demo_next;
    const bool idle_ready = ambient && !s_arm.first_pose && !s_touch_demo.next_us && !s_motion_demo.ready_us;
    const bool cue_ready = idle_ready && !input->touch_down && !s_screen_off && !s_shutdown_deadline &&
                           patches >= MESH_BROW_LAST;
    if (idle_ready) arm_idle_propose(now, cue_ready && !s_idle_demo.action);
    const unsigned arm_pose = arm_requested_pose(now);
    const bool arm_playing = s_arm.first_pose != 0;
    if (s_idle_demo.action && (!cue_ready || arm_playing || now >= s_idle_demo.deadline)) idle_demo_interrupt();
    const bool cue_allowed = cue_ready && !arm_playing;
    const bool late_allowed = cue_allowed && s_ui.page == OPAL_UI_IDLE;
    if (s_late_idle.action && (!late_allowed || now - s_idle_cue.began_us >= 2000000)) idle_late_interrupt();
    if (continuous) idle_late_step(now, late_allowed);
    const unsigned cue = opal_idle_cue_sample(&s_idle_cue, now, cue_allowed);
    const opal_idle_cue_layers_t idle_cue = {
        .peek = s_idle_cue.action == OPAL_PET_IDLE_PEEK ? (int)cue * s_idle_cue.direction : 0,
        .smile = s_idle_cue.action == OPAL_PET_IDLE_SMILE ? cue : 0,
    };
    s_idle_demo.frame_change = 0;
    s_late_idle.frame_change = 0;
    const bool idle = ambient && !arm_playing;
    const unsigned resume_gain = s_arm_resume_us ? live_limit((now - s_arm_resume_us) / 1250, 0, 127) : 127;
    if (resume_gain == 127) s_arm_resume_us = 0;
    opal_pet_visual_t pet = opal_pet_visual(&s_pet, now);
    const opal_pet_appearance_t extra = expanded_appearance(&pet, now, poses, patches);
    unsigned patch = s_pet.visible ? follow_look(&pet, now) : 0;
    uint8_t mouth = 0;
    opal_ui_pet_motion_t live_motion = {0};
    if (s_pet.visible && !s_diag_follow_start && (pet.action || s_follow_contact) &&
        pet.pose <= OPAL_PET_HD_CLOSED) {
        mouth = opal_pet_face_infer(pet.action, pet.pose, pet.effect, s_follow_contact,
                                   s_follow.gaze_x, s_follow.gaze_y, s_follow.hair_x, s_pet.variation);
        if (mouth > patches) mouth = 0;
    }
    if (extra.pose && extra.pose < poses) {
        pet.pose = extra.pose;
        patch = 0;
        mouth = 0;
    } else if (pet.pose <= OPAL_PET_HD_CLOSED) {
        if (extra.eye && extra.eye <= patches) patch = extra.eye;
        if (extra.mouth && extra.mouth <= patches) mouth = extra.mouth;
    }
    if (pet.action && !s_diag_art_start && !s_diag_follow_start) {
        const uint8_t alternative = alternate_pose(pet.pose, poses, s_pet.variation);
        if (alternative != pet.pose) {
            pet.pose = alternative;
            patch = mouth = 0;
        }
    }
    const bool anchored_touch = continuous && !arm_playing &&
                                (s_follow_contact || pet.action || s_live_clock.touch_started) &&
                                !s_diag_follow_start && !s_diag_art_start;
    if (arm_playing) {
        pet = (opal_pet_visual_t){.pose = arm_pose};
        patch = mouth = 0;
        (void)live_mesh_pose(now, false, 0, 0);
    } else if (idle || anchored_touch) {
        if (anchored_touch) pet.dx = pet.dy = pet.scale = 0;
        /* A late cue stays on the face layers, preserving mesh and yawn timing. */
        pet.pose = live_target_pose(poses, patches, now, anchored_touch, s_late_idle.action ? 0 : idle_cue.peek);
    } else {
        (void)live_mesh_pose(now, false, 0, 0);
    }
    const bool preview = !arm_playing && s_pet.visible &&
                         preview_expanded_art(&pet, &patch, &mouth, &live_motion, poses, patches, now);
    const bool progressive = ((idle || anchored_touch) && !preview) || s_arm.entering;
    const bool ambient_brow = progressive && live_brow_ambient(now);
    /* Hold an existing half-angle while a new contact is still being sampled. */
    const bool hold_halfway = anchored_touch && s_follow_contact &&
                              now - s_live_clock.touch_started < 132000 &&
                              !tactile_sweep_yaw(now) && !tactile_sweep_pitch(now);
    dirty |= opal_pet_hd_cache_poll(s_pet.visible, pet.pose, progressive, hold_halfway, arm_prefetch_pose());
    s_ui.pet_hd = opal_pet_hd_cache_view();
    if (arm_playing && s_ui.pet_hd.pixels) pet.pose = s_ui.pet_hd.pose;
    if (progressive) {
        const unsigned shown = s_ui.pet_hd.pose;
        if (s_ui.pet_hd.pixels && (shown == OPAL_PET_HD_NEUTRAL ||
            (shown >= OPAL_PET_HD_LOOK_LEFT && shown <= OPAL_PET_HD_LOOK_DOWN))) {
            pet.pose = shown;
        }
        live_face(&pet, &patch, &mouth, &live_motion, patches, anchored_touch, ambient_brow, resume_gain, idle_cue);
        if (s_idle_demo.action && cue)
            s_idle_demo.frame_change = idle_cue_face_change(s_idle_demo.action, pet, patches, ambient_brow,
                                                            resume_gain, mouth, &live_motion);
        if (s_late_idle.action && cue && !s_late_idle.visible)
            s_late_idle.frame_change = idle_cue_face_change(s_late_idle.action, pet, patches, ambient_brow,
                                                            resume_gain, mouth, &live_motion);
    }
    s_ambient_brow_selected = ambient_brow && live_motion.brow_mix != 0;
    const int hair_limit = 13 * OPAL_UI_PET_HAIR_UNITS;
    const int touch_hair = s_live.hair_x * (127 - s_tactile.engagement) / 127 + s_tactile.hair_x;
    const int target_hair = preview || arm_playing ? 0 : anchored_touch ? live_limit(touch_hair, -hair_limit, hair_limit) :
                            idle ? live_limit(s_live.hair_x, -hair_limit, hair_limit) :
                            s_pet.visible ? s_follow.hair_x * OPAL_UI_PET_HAIR_UNITS / 7 : 0;
    const int hair = target_hair * (int)resume_gain / 127;
    dirty |= s_ui.pet_patch != patch || s_ui.pet_hair != hair || s_ui.pet_mouth != mouth ||
             memcmp(&s_ui.pet_motion, &live_motion, sizeof(live_motion)) != 0;
    s_ui.pet_patch = (uint8_t)patch;
    s_ui.pet_hair = (int8_t)hair;
    s_ui.pet_mouth = mouth;
    s_ui.pet_motion = live_motion;
    const bool mesh_pose = pet.pose == OPAL_PET_HD_NEUTRAL ||
                           (pet.pose >= OPAL_PET_HD_LOOK_LEFT && pet.pose <= OPAL_PET_HD_LOOK_DOWN);
    if (progressive && mesh_pose && patches >= MESH_PATCH_LAST && s_ui.pet_hd.pixels &&
        s_ui.pet_hd.pose == pet.pose) {
        const unsigned bit = pet.pose >= OPAL_PET_HD_LOOK_LEFT ? pet.pose - OPAL_PET_HD_LOOK_LEFT + 1U : 0U;
        if (s_live_perf.mesh_seen && s_live_perf.mesh_rendered != pet.pose) ++s_live_perf.mesh_switches;
        s_live_perf.mesh_seen |= 1U << bit;
        s_live_perf.mesh_rendered = pet.pose;
    }
    if (photo_visible && !s_photo_entered && opal_pet_hd_cache_drained()) {
        s_photo_entered = true;
        const esp_err_t err = opal_photo_enter();
        if (err != ESP_OK) ESP_LOGW(TAG, "Photo entry: %s", esp_err_to_name(err));
        else ESP_LOGI(TAG, "3D photo opened");
        dirty = true;
    }
    if (photo_visible && s_photo_entered) {
        dirty |= opal_photo_tick(now);
        const bool ready = opal_photo_ready();
        dirty |= ready != s_ui.photo_ready;
        s_ui.photo_ready = ready;
    }
    const bool photo_loading = photo_visible && (!s_photo_entered || opal_photo_calibrating());
    dirty |= s_ui.photo_loading != photo_loading;
    s_ui.photo_loading = photo_loading;
    if ((s_ui.page == OPAL_UI_I2C_RESULTS && s_ui.scanning) ||
        (s_ui.page == OPAL_UI_TF && s_ui.tf_loading) || photo_loading) {
        const unsigned phase = (now / 82000U) % 15U;
        dirty |= phase != s_ui.loading_phase;
        s_ui.loading_phase = phase;
    }
    const unsigned clip_for_ui = arm_interaction(s_arm.first_pose);
    dirty |= clip_for_ui != s_ui.pet_clip;
    s_ui.pet_clip = clip_for_ui;
    dirty |= pet.pose != s_ui.pet_pose || pet.action != s_ui.pet_action ||
             pet.effect != s_ui.pet_effect || pet.dx != s_ui.pet_dx ||
             pet.dy != s_ui.pet_dy || pet.scale != s_ui.pet_scale;
    s_ui.pet_pose = pet.pose;
    s_ui.pet_action = pet.action;
    s_ui.pet_effect = pet.effect;
    s_ui.pet_dx = pet.dx;
    s_ui.pet_dy = pet.dy;
    s_ui.pet_scale = pet.scale;
    if (pet.action == OPAL_PET_NONE) pet_render_report();
    const unsigned idle_energy = idle ? abs(s_live.head_x) + abs(s_live.head_y) + abs(s_live.hair_velocity) / 2 : 0;
    if (!s_motion_demo.ready_us)
        update_heartbeat((uint8_t)live_limit(idle_energy > pet.activity ? idle_energy : pet.activity, 0, 127));
    return dirty;
}

static esp_err_t action(opal_ui_action_t command)
{
    esp_err_t err = ESP_OK;
    const char *name = NULL;
    switch (command) {
    case OPAL_UI_MINI_ACTION:
        opal_mini_apply(&s_mini_apps, s_ui.mini_action, (uint64_t)esp_timer_get_time(),
                        0);
        break;
    case OPAL_UI_RGB_UPDATE:
        opal_board_set_rgb_pixel(s_ui.rgb_selected, &s_ui.rgb_pixels[s_ui.rgb_selected]);
        s_save_after = esp_timer_get_time() + 1200000;
        break;
    case OPAL_UI_DEVICE_ACTION:
        opal_device_apply(&s_device_apps, s_ui.device_action, s_ui.imu_angles_valid,
                          s_ui.pitch_deg, s_ui.roll_deg, esp_timer_get_time());
        break;
    case OPAL_UI_SMART_TOGGLE:
    case OPAL_UI_SMART_REFRESH: {
        uint16_t id;
        uint8_t set;
        if (opal_smart_home_request(&s_smart_home, command == OPAL_UI_SMART_TOGGLE,
                                    esp_timer_get_time(), &id, &set))
            ESP_LOGI("opal_smart", "request id=%u set=%u", (unsigned)id, (unsigned)set);
        break;
    }
    case OPAL_UI_I2C_APPLY:
    case OPAL_UI_I2C_START:
        name = "I2C APPLY";
        err = opal_tools_i2c_open(s_ui.sda_pin, s_ui.scl_pin, s_ui.fast_i2c ? 400000 : 100000);
        if (err == ESP_OK && command == OPAL_UI_I2C_START) {
            name = "I2C SCAN";
            err = opal_tools_i2c_scan_start();
        }
        break;
    case OPAL_UI_I2C_SCAN: name = "I2C SCAN"; err = opal_tools_i2c_scan_start(); break;
    case OPAL_UI_I2C_CANCEL:
        opal_tools_i2c_scan_cancel();
        break;
    case OPAL_UI_I2C_READ:
        err = opal_tools_i2c_read(s_ui.address, s_ui.reg, &s_ui.value);
        s_ui.register_valid = err == ESP_OK;
        if (err == ESP_OK) {
            snprintf(s_ui.message, sizeof(s_ui.message), "%02X[%02X] -> %02X", s_ui.address, s_ui.reg, s_ui.value);
            ESP_LOGI(TAG, "%s", s_ui.message);
        } else name = "I2C READ";
        break;
    case OPAL_UI_I2C_WRITE:
        name = "I2C WRITE";
        err = opal_tools_i2c_write(s_ui.address, s_ui.reg, s_ui.value);
        s_ui.register_valid = false;
        break;
    case OPAL_UI_GPIO_INPUT: name = "INPUT"; err = opal_tools_gpio_input(s_ui.pin); break;
    case OPAL_UI_GPIO_LOW: name = "OUTPUT LOW"; err = opal_tools_gpio_output(s_ui.pin, false); break;
    case OPAL_UI_GPIO_HIGH: name = "OUTPUT HIGH"; err = opal_tools_gpio_output(s_ui.pin, true); break;
    case OPAL_UI_GPIO_TOGGLE: name = "TOGGLE"; err = opal_tools_gpio_toggle(s_ui.pin); break;
    case OPAL_UI_PWM_APPLY: {
        name = "PWM";
        err = opal_tools_pwm(s_ui.pin, s_ui.pwm_hz, s_ui.duty);
        if (err == ESP_OK) {
            opal_tools_status_t tools;
            opal_tools_get_status(&tools);
            ESP_LOGI(TAG, "PWM rate: requested=%lu actual=%lu Hz",
                     (unsigned long)s_ui.pwm_hz, (unsigned long)tools.pwm_hz);
        }
        break;
    }
    case OPAL_UI_PWM_RELEASE: name = "PWM"; err = opal_tools_pwm_release(); break;
    case OPAL_UI_RELEASE: name = "RELEASE ALL"; err = release_all(); break;
    case OPAL_UI_RELEASE_PIN: name = "RELEASE PIN"; err = opal_tools_release(s_ui.pin); break;
    case OPAL_UI_PHOTO_RECENTER: opal_photo_recenter(); break;
    case OPAL_UI_TF_TOGGLE:
        name = "MANUAL TF";
        if (!s_tf_pads_reserved && s_ui.card_present) {
            s_ui.tf_loading = true;
            (void)draw(false);
        }
        err = tf_toggle();
        s_ui.tf_loading = false;
        break;
    case OPAL_UI_UART_OPEN:
        name = "uart term open";
        err = opal_tools_uart_open(opal_ui_uart_baud(&s_ui));
        if (err == ESP_OK) {
            uart_model_refresh();
            ESP_LOGI(TAG, "uart term rate: requested=%lu actual=%lu baud",
                     (unsigned long)s_ui.uart_baud, (unsigned long)s_ui.uart_active_baud);
        }
        break;
    case OPAL_UI_UART_CLOSE:
        name = "uart term close";
        err = opal_tools_uart_close();
        break;
    case OPAL_UI_UART_SEND: {
        static const uint8_t preset[][4] = {{0x00}, {0x55}, {'A', 'T', '\r', '\n'}};
        static const uint8_t lengths[] = {1, 1, 4};
        const unsigned index = s_ui.uart_preset;
        name = "uart term send";
        err = index < sizeof(lengths) ? opal_tools_uart_send(preset[index], lengths[index]) : ESP_ERR_INVALID_ARG;
        break;
    }
    case OPAL_UI_UART_SEND_PACKET:
        name = "uart term send packet";
        err = s_ui.uart_tx_length && s_ui.uart_tx_length <= OPAL_UI_UART_TX_BYTES ?
            opal_tools_uart_send(s_ui.uart_tx_bytes, s_ui.uart_tx_length) : ESP_ERR_INVALID_ARG;
        break;
    case OPAL_UI_POWER_ENABLE:
    case OPAL_UI_POWER_DISABLE: {
        const bool on = command == OPAL_UI_POWER_ENABLE;
        name = on ? "prog power on" : "prog power off";
        if (s_ui.power_rail >= OPAL_UI_POWER_RAILS) { err = ESP_ERR_INVALID_ARG; break; }
        err = opal_board_power_set(power_channels[s_ui.power_rail], opal_ui_power_target_mv(&s_ui), on);
        s_power_refresh = 0;
        power_model_refresh();
        break;
    }
    case OPAL_UI_BRIGHTNESS:
        s_save_after = esp_timer_get_time() + 1200000;
        break;
    case OPAL_UI_SOUND:
    case OPAL_UI_FEEDBACK_CONFIG:
        opal_board_set_sound(s_ui.sound, s_ui.sound_volume, s_ui.sound_hz);
        opal_board_set_heartbeat(s_ui.heartbeat_level);
        s_save_after = esp_timer_get_time() + 1200000;
        break;
    case OPAL_UI_FEEDBACK_TEST:
        opal_board_feedback_preview(s_ui.sound_volume, s_ui.sound_hz);
        break;
    case OPAL_UI_MASCOT:
        s_ui.page = OPAL_UI_IDLE;
        break;
    case OPAL_UI_PREVIEW_THUMB:
    case OPAL_UI_PREVIEW_REACH:
    case OPAL_UI_PREVIEW_YAWN: {
        static const uint8_t poses[] = {OPAL_PET_HD_THUMB_LIFT, OPAL_PET_HD_REACH_LIFT, OPAL_PET_HD_YAWN_LIFT};
        static const uint16_t holds[] = {276, 210, YAWN_PREVIEW_MS};
        const unsigned item = command - OPAL_UI_PREVIEW_THUMB;
        s_ui.page = OPAL_UI_IDLE;
        if (!arm_begin(poses[item], holds[item], esp_timer_get_time())) s_ui.page = OPAL_UI_PET_GUIDE;
        break;
    }
    case OPAL_UI_PREVIEW_INTERACTION: {
        const unsigned chosen = s_ui.pet_preview_action;
        if (chosen < OPAL_INTERACTION_COUNT && (s_ui.pet_preview_mask & (1U << chosen))) {
            s_ui.page = OPAL_UI_IDLE;
            if (!motion_begin((opal_pet_interaction_t)chosen, esp_timer_get_time()))
                s_ui.page = OPAL_UI_PET_GUIDE;
        }
        break;
    }
    case OPAL_UI_REPLAY:
        /* Leaving external clocks/buses running during a blocking clip is unsafe
         * for hot-plug handling. Inputs are released before entering the player. */
        err = opal_tools_release_all();
        if (err != ESP_OK) { name = "RELEASE"; break; }
        err = animation(1);
        if (err != ESP_OK) name = "ANIMATION";
        if (s_animation_input.user_key == OPAL_KEY_HOLD) s_ui.page = OPAL_UI_IDLE;
        (void)power_key(s_animation_input.power_key);
        break;
    default: break;
    }
    if (name) message(name, err);
    return err;
}

void opal_app_run(void)
{
    opal_ui_model_init(&s_ui);
    settings_load();
    for (unsigned i = 0; i < 2; ++i) opal_board_set_rgb_pixel(i, &s_ui.rgb_pixels[i]);
    ESP_ERROR_CHECK(screen_init());
    esp_err_t err = opal_board_init();
    if (err != ESP_OK) ESP_LOGW(TAG, "Board partially available: %s", esp_err_to_name(err));
    opal_board_set_sound(s_ui.sound, s_ui.sound_volume, s_ui.sound_hz);
    opal_board_set_heartbeat(s_ui.heartbeat_level);
    opal_board_status_t board;
    opal_board_get_status(&board);
    opal_tools_init(board.card_present);
    pet_model_report();
    pet_motion_report();
    follow_report();
    ESP_LOGI(TAG, "pet face: %u B expression parameters", (unsigned)opal_pet_face_model_size());
    ESP_LOGI(TAG, "pet appearance: %u B expanded drawing parameters", (unsigned)opal_pet_appearance_model_size());
    ESP_LOGI(TAG, "pet live: %u B recurrent parameters, %u B state",
             opal_pet_live_model_size(), (unsigned)sizeof(s_live));
    ESP_LOGI(TAG, "pet tactile: %u B parameters, screen position, travel and duration", opal_pet_tactile_model_size());
    (void)opal_pet_hd_cache_init();
    err = animation(1);
    if (err != ESP_OK) message("BOOT", err);
    else snprintf(s_ui.message, sizeof(s_ui.message), "READY / OPAL V0.1");
    (void)power_key(s_animation_input.power_key);
    model_refresh();
    ESP_LOGI(TAG, "Blue UI ready; heartbeat active; largest PSRAM block: %u bytes",
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    bool dirty = true;
    bool transition = true;
    opal_ui_contact_t contact = {0};
    bool first_draw = true;
    s_last_activity = esp_timer_get_time();
    int64_t next_model = 0, coin_pressed_us = 0;
    for (;;) {
        opal_board_input_t input;
        opal_board_poll(&input, s_ui.page == OPAL_UI_COUNTER);
        opal_tools_poll(input.card_present);
        if (s_shutdown_deadline) {
            if (esp_timer_get_time() < s_shutdown_deadline) {
                vTaskDelay(pdMS_TO_TICKS(10) ? pdMS_TO_TICKS(10) : 1);
                continue;
            }
            s_shutdown_deadline = 0;
            s_screen_off = false;
            message("POWER OFF NOT CONFIRMED", ESP_FAIL);
            dirty = transition = true;
        }
        const opal_ui_page_t previous_page = s_ui.page;
        if (power_key(input.power_key)) dirty = true;
        if (s_shutdown_deadline) continue;
        if (input.user_key != OPAL_KEY_NONE) {
            const bool was_asleep = s_screen_off;
            if (was_asleep) {
                s_screen_off = false;
                s_last_tap = 0;
                opal_board_set_indicator(OPAL_INDICATOR_IDLE);
                dirty = true;
            }
            if (input.user_key == OPAL_KEY_HOLD) {
                ESP_LOGI(TAG, "BOOT: hold, returning from page %u", (unsigned)s_ui.page);
                s_ui.page = OPAL_UI_IDLE;
            } else if (input.user_key == OPAL_KEY_CLICK && s_ui.page == OPAL_UI_COUNTER) {
                s_ui.mini_action = OPAL_MINI_COUNTER_INC;
                (void)action(OPAL_UI_MINI_ACTION);
                ESP_LOGI(TAG, "BOOT: counter %u", opal_mini_snapshot(&s_mini_apps, esp_timer_get_time()).counter);
                opal_board_feedback();
                dirty = true;
            } else if (input.user_key == OPAL_KEY_DOUBLE && !was_asleep) {
                (void)action(OPAL_UI_REPLAY);
                transition = dirty = true;
            }
        }
        if (s_screen_off || previous_page != s_ui.page || input.user_key != OPAL_KEY_NONE ||
            input.power_key != OPAL_KEY_NONE) {
            contact.active = false;
            s_ui.drag = 0;
            if (s_screen_off && input.touch_pressed) {
                const int64_t now = esp_timer_get_time();
                if (s_last_tap && now - s_last_tap <= 450000) {
                    s_screen_off = false;
                    s_last_tap = 0;
                    dirty = true;
                    opal_board_set_indicator(OPAL_INDICATOR_IDLE);
                } else s_last_tap = now;
            }
        } else {
            if (s_ui.page == OPAL_UI_COIN && input.touch_pressed)
                coin_pressed_us = esp_timer_get_time();
            const opal_ui_action_t command = opal_ui_contact(&s_ui, &contact, input.touch_pressed,
                input.touch_down, input.touch_x, input.touch_y);
            if (command != OPAL_UI_NONE) {
                if ((!input.touch_down || input.touch_pressed) && command != OPAL_UI_FEEDBACK_TEST &&
                    (command != OPAL_UI_DEVICE_ACTION || s_ui.page != OPAL_UI_METRONOME))
                    opal_board_feedback();
                if (command == OPAL_UI_MINI_ACTION && s_ui.mini_action == OPAL_MINI_COIN_FLIP) {
                    const int64_t stamp = esp_timer_get_time();
                    (void)coin_start(&contact, coin_pressed_us ? stamp - coin_pressed_us : 0, stamp);
                } else (void)action(command);
                if (command == OPAL_UI_REPLAY || command == OPAL_UI_MASCOT) transition = true;
                dirty = true;
            }
        }
        const int64_t now = esp_timer_get_time();
        const bool key_event = input.user_key != OPAL_KEY_NONE || input.power_key != OPAL_KEY_NONE;
        if (diag_poll(now, input.touch_pressed || key_event, input.touch_pressed && !key_event)) {
            dirty = true;
            s_last_activity = now;
        }
        if (previous_page != s_ui.page || s_screen_off) {
            if (previous_page == OPAL_UI_SCREEN_TEST) opal_device_leave(&s_device_apps, OPAL_DEVICE_VIEW_SCREEN);
            if (previous_page == OPAL_UI_TILT_ALARM) opal_device_leave(&s_device_apps, OPAL_DEVICE_VIEW_TILT);
            if (previous_page == OPAL_UI_METRONOME) opal_device_leave(&s_device_apps, OPAL_DEVICE_VIEW_METRONOME);
        }
        if (previous_page != s_ui.page) {
            s_ui.engineering.editing = OPAL_ENG_EDIT_NONE;
            if (previous_page == OPAL_UI_COUNTER)
                opal_mini_apply(&s_mini_apps, OPAL_MINI_COUNTER_RESET, now, 0);
            if (previous_page == OPAL_UI_COIN) {
                opal_mini_coin_cancel(&s_mini_apps, now);
                coin_pressed_us = 0;
            }
            transition = dirty = true;
            contact.active = false;
        }
        const bool pet_visible = !s_screen_off && s_ui.page == OPAL_UI_IDLE;
        const bool motion_demo = diag_motion_input(now, pet_visible, &input);
        const bool demo = diag_touch_input(now, pet_visible, &input);
        if (input.touch_down || input.touch_pressed ||
            input.user_key != OPAL_KEY_NONE || input.power_key != OPAL_KEY_NONE)
            s_last_activity = now;
        opal_pet_set_visible(&s_pet, pet_visible, now);
        follow_input(now, pet_visible, &input);
        if (pet_visible && previous_page == OPAL_UI_IDLE) {
            const bool pressed_in_actor = input.touch_pressed && opal_ui_pet_touch(input.touch_x, input.touch_y);
            /* A released tap may complete on the same tick a new contact begins. */
            const opal_pet_trace_t previous = s_pet.trace;
            const opal_pet_region_t previous_region = s_interaction_region;
            const opal_pet_action_t gesture = opal_pet_sample(&s_pet, now, input.touch_down,
                pressed_in_actor, input.touch_x, input.touch_y);
            if (pressed_in_actor && s_pet.trace.strokes == 1 && s_pet.trace.started_us == now)
                s_interaction_region = demo ? OPAL_REGION_NONE :
                    pet_interaction_region(input.touch_x, input.touch_y);
            if (gesture != OPAL_PET_NONE) {
                if (demo) s_touch_demo.action = gesture;
                opal_pet_interaction_t interaction = OPAL_INTERACTION_NONE;
                if (!demo && previous.strokes == 1 && (gesture == OPAL_PET_HOLD ||
                    (!input.touch_down && (gesture == OPAL_PET_TAP || gesture == OPAL_PET_STROKE ||
                                          gesture == OPAL_PET_FLICK)))) {
                    interaction = opal_pet_interaction_select(gesture, previous_region,
                        previous.last_x - previous.first_x, previous.last_y - previous.first_y, previous.path);
                }
                if (motion_demo) {
                    s_motion_demo.gesture = gesture;
                    s_motion_demo.region = previous_region;
                    s_motion_demo.selected = interaction;
                }
                pet_play(gesture, now, !demo && !motion_demo, interaction);
                dirty = true;
            }
        } else s_interaction_region = OPAL_REGION_NONE;
        if (s_tf_pads_reserved && opal_tf_poll(now) && s_ui.page == OPAL_UI_TF) dirty = true;
        if (now >= next_model || (dirty && !s_screen_off)) {
            opal_ui_model_t before = s_ui;
            model_refresh();
            dirty |= visible_model_changed(&before);
            if (s_ui.page == OPAL_UI_COIN && before.mini.coin_spinning && !s_ui.mini.coin_spinning) {
                const int64_t elapsed = s_coin_last_frame_us - s_coin_first_frame_us;
                const unsigned fps = s_coin_frames > 1 && elapsed > 0 ?
                    (unsigned)((s_coin_frames - 1) * 1000000ULL / elapsed) : 0;
                ESP_LOGI(TAG, "coin landed: %s, %u frames at %u fps",
                         s_ui.mini.coin == OPAL_MINI_COIN_HEADS ? "heads" : "tails", s_coin_frames, fps);
            }
            const bool spinning = s_ui.page == OPAL_UI_COIN && s_ui.mini.coin_spinning;
            next_model = now + (spinning ? 50000 : s_ui.page == OPAL_UI_STOPWATCH ? 100000 : 200000);
        }
        if (!s_screen_off && s_ui.auto_sleep_s && !s_ui.active_io_count && !s_ui.power_enabled_mask &&
            (s_ui.page == OPAL_UI_HOME || s_ui.page == OPAL_UI_IDLE) &&
            now - s_last_activity >= (int64_t)s_ui.auto_sleep_s * 1000000) {
            if (brightness(0) == ESP_OK) {
                s_screen_off = true;
                s_last_tap = 0;
                opal_pet_set_visible(&s_pet, false, now);
                opal_board_set_indicator(OPAL_INDICATOR_SLEEP);
                dirty = true;
                ESP_LOGI(TAG, "Auto screen-off");
            } else s_last_activity = now;
        }
        dirty |= update_view(now, &input);
        const bool measure_idle = pet_visible && !transition && s_ui.pet_hd.pixels &&
                                  !demo && !s_arm.first_pose && !s_follow_contact && !s_pet.action &&
                                  !s_diag_follow_start && !s_diag_art_start && !s_pet_demo_next;
        if (!measure_idle) s_live_perf.last_us = 0;
        if (dirty && !s_screen_off && !s_shutdown_deadline) {
            const bool measure_clip = s_pet_perf.action && s_ui.page == OPAL_UI_IDLE;
            const bool track_pose = s_ui.page == OPAL_UI_IDLE && s_ui.pet_hd.pixels;
            const bool measure_pet = measure_idle || measure_clip || demo || track_pose;
            screen_stats_t screen, before;
            uint32_t transferred = 0;
            if (measure_pet) screen_get_stats(&before);
            const int64_t draw_start = esp_timer_get_time();
            err = draw(transition);
            const int64_t done = measure_pet ? esp_timer_get_time() : draw_start;
            if (measure_pet && err == ESP_OK) {
                screen_get_stats(&screen);
                transferred = screen.frames_completed - before.frames_completed;
            }
            if (measure_clip) {
                if (err != ESP_OK) ++s_pet_perf.errors;
                else if (transferred) {
                    const uint32_t draw_us = (uint32_t)(done - draw_start);
                    if (!s_pet_perf.frames) s_pet_perf.first_us = done;
                    s_pet_perf.last_us = done;
                    s_pet_perf.frames += transferred;
                    s_pet_perf.draw_us += draw_us;
                    if (draw_us > s_pet_perf.longest_us) s_pet_perf.longest_us = draw_us;
                }
            }
            if (err != ESP_OK) {
                ++s_draw_errors;
                ESP_LOGE(TAG, "UI draw: %s", esp_err_to_name(err));
                vTaskDelay(pdMS_TO_TICKS(100));
            } else {
                if (track_pose && transferred) {
                    s_live_perf.home_frames += transferred;
                    if (s_arm.first_pose) s_live_perf.arm_frames += transferred;
                    note_presented_yaw_reversal(done);
                    pet_presented(done);
                    if (!s_arm.first_pose && !s_diag_art_start && !s_diag_follow_start)
                        pet_lids_presented(done);
                    if (s_idle_demo.action) idle_demo_presented(done);
                    if (s_late_idle.action) idle_late_presented();
                    if (motion_demo) diag_motion_presented(done);
                    if (s_ambient_brow_selected) {
                        s_live_perf.ambient_brow_frames += transferred;
                        if (s_lcd_pet.pet_motion.brow_mix > s_live_perf.ambient_brow_peak)
                            s_live_perf.ambient_brow_peak = s_lcd_pet.pet_motion.brow_mix;
                    }
                }
                if (demo && transferred) diag_touch_drawn(transferred, done);
                if (measure_idle && transferred) {
                    const uint32_t duration = (uint32_t)(done - draw_start);
                    if (s_live_perf.last_us) {
                        s_live_perf.idle_span_us += done - s_live_perf.last_us;
                        ++s_live_perf.idle_intervals;
                    }
                    s_live_perf.last_us = done;
                    s_live_perf.frames += transferred;
                    s_live_perf.draw_us += duration;
                    s_live_perf.scan_strips += screen.strips_completed - before.strips_completed;
                    s_live_perf.scan_bytes += screen.bytes_completed - before.bytes_completed;
                    s_live_perf.scan_te_us += screen.te_wait_us - before.te_wait_us;
                    s_live_perf.scan_dma_us += screen.dma_wait_us - before.dma_wait_us;
                    s_live_perf.scan_submit_us += screen.submit_us - before.submit_us;
                    if (duration > s_live_perf.max_draw_us) s_live_perf.max_draw_us = duration;
                }
                dirty = transition = false;
                if (first_draw) {
                    ESP_LOGI(TAG, "First Blue UI frame transferred to display");
                    ESP_LOGI(TAG, "launcher boot: %s", s_ui.page == OPAL_UI_IDLE ? "Rem" : "alternate");
                    first_draw = false;
                }
            }
        }
        settings_save();
        TickType_t delay = pdMS_TO_TICKS(pet_visible || s_follow_active ? 2 : 10);
        vTaskDelay(delay ? delay : 1);
    }
}
