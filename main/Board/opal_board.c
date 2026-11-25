#include "opal_board.h"
#include <string.h>
#include "pin_map.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "opal_board_imu.h"
#include "opal_board_pmic.h"
#include "driver/ledc.h"
#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Register definitions checked against the vendored CST820 driver and the
 * adjacent XPowersAXP2101 implementation. Do not call its begin(): that changes
 * NTC protection. Keep charger and internal regulator settings intact. */
#define PMIC_ADDR 0x34
#define AXP2101_ID_REG 0x03
#define AXP2101_ID 0x4A
#define AXP2101_LDO_ENABLE 0x90
#define AXP2101_ALDO3_VOLTAGE 0x94
#define AXP2101_ALDO3_ENABLE (1U << 2U)
#define AXP2101_ALDO3_VOLTAGE_MASK 0x1FU
#define AXP2101_ALDO3_3300_MV 28U
#define TOUCH_ADDR 0x15
#define RTC_ADDR 0x51
#define PEK_RISE 0x01
#define PEK_FALL 0x02
#define PEK_SHORT 0x08
#define HEARTBEAT_PEAK_MAX 28U
#define BUZZER_FEEDBACK_US 25000
#define BUZZER_PREVIEW_US 80000

static const char *TAG = "opal_board";
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t pmic, touch, rtc, imu;

i2c_master_dev_handle_t opal_board_imu_device(void)
{
    return imu;
}
static opal_board_status_t status;
static rmt_channel_handle_t rgb;
static rmt_encoder_handle_t rgb_encoder;
static rmt_symbol_word_t rgb_symbols[49];
static volatile bool rgb_busy;
static volatile bool touch_irq, pmic_irq;
static bool initialized, buzzer_ready, buzzer_preview_active, sound_enabled = true;
static bool tf_rail_in_use, tf_rail_restore_off;
static bool card_raw, card_stable;
static opal_key_state_t user_key;
static bool touch_down, power_down, power_long_sent;
static uint8_t power_clicks;
static int64_t card_change, next_card_log, power_start, power_click_deadline;
static int64_t next_touch, next_pmic, next_status, next_rgb, buzzer_off;
static uint16_t touch_x, touch_y, sound_hz = 2400;
static uint8_t sound_volume = 20;
static uint8_t heartbeat_peak = HEARTBEAT_PEAK_MAX / 2;
static uint8_t heartbeat_activity, heartbeat_reply;
static uint16_t heartbeat_phase;
static int32_t heartbeat_energy_q8;
static unsigned heartbeat_period_ms = 2000;
static int64_t heartbeat_last_us;
static uint8_t rgb_last[6], heartbeat_last_level;
static opal_rgb_pixel_t rgb_pixel[2] = {
    {.hue = 216, .saturation = 85, .brightness = 12, .route = OPAL_RGB_HEARTBEAT},
    {.hue = 130, .saturation = 85, .brightness = 12, .route = OPAL_RGB_STATUS},
};
static opal_rgb_color_t rgb_model;
static uint32_t rgb_updates;
static uint8_t touch_failures, power_failures;
static opal_indicator_t indicator;

static void IRAM_ATTR input_irq(void *arg)
{
    if (arg == (void *)1) touch_irq = true;
    else pmic_irq = true;
}

static bool IRAM_ATTR rgb_done(rmt_channel_handle_t channel,
                              const rmt_tx_done_event_data_t *event, void *arg)
{
    (void)channel; (void)event; (void)arg;
    rgb_busy = false;
    return false;
}

static esp_err_t read_reg(i2c_master_dev_handle_t dev, uint8_t reg,
                          uint8_t *data, size_t len)
{
    if (!dev) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit_receive(dev, &reg, 1, data, len, 5);
}

static esp_err_t write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return dev ? i2c_master_transmit(dev, data, sizeof(data), 5) : ESP_ERR_INVALID_STATE;
}

esp_err_t opal_board_pmic_read(uint8_t reg, uint8_t *value)
{
    return read_reg(pmic, reg, value, 1);
}

esp_err_t opal_board_pmic_write(uint8_t reg, uint8_t value)
{
    return write_reg(pmic, reg, value);
}

static esp_err_t update_reg(i2c_master_dev_handle_t dev, uint8_t reg,
                            uint8_t clear, uint8_t set)
{
    uint8_t value;
    esp_err_t err = read_reg(dev, reg, &value, 1);
    return err == ESP_OK ? write_reg(dev, reg, (value & ~clear) | set) : err;
}

static i2c_master_dev_handle_t add_device(uint8_t address)
{
    if (i2c_master_probe(bus, address, 5) != ESP_OK) return NULL;
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address,
        .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return NULL;
    return dev;
}

static void install_input_irq(gpio_num_t pin, void *arg)
{
    gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);
    esp_err_t err = gpio_isr_handler_add(pin, input_irq, arg);
    if (err != ESP_OK) ESP_LOGW(TAG, "IRQ pin %d: %s; polling fallback", pin, esp_err_to_name(err));
}

static void init_rgb(void)
{
    rmt_tx_channel_config_t cfg = {
        .gpio_num = RGB_PWM, .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000, .mem_block_symbols = 64,
        .trans_queue_depth = 1,
    };
    esp_err_t err = rmt_new_tx_channel(&cfg, &rgb);
    if (err != ESP_OK) goto fail;
    rmt_copy_encoder_config_t enc = {};
    err = rmt_new_copy_encoder(&enc, &rgb_encoder);
    if (err != ESP_OK) goto fail;
    rmt_tx_event_callbacks_t cb = {.on_trans_done = rgb_done};
    err = rmt_tx_register_event_callbacks(rgb, &cb, NULL);
    if (err != ESP_OK) goto fail;
    err = rmt_enable(rgb);
    if (err == ESP_OK) return;
fail:
    ESP_LOGW(TAG, "RGB unavailable: %s", esp_err_to_name(err));
    if (rgb_encoder) { rmt_del_encoder(rgb_encoder); rgb_encoder = NULL; }
    if (rgb) { rmt_del_channel(rgb); rgb = NULL; }
}

static void init_buzzer(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_10_BIT, .freq_hz = sound_hz,
        .clk_cfg = LEDC_USE_APB_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err != ESP_OK) return;
    ledc_channel_config_t channel = {
        .gpio_num = BUZZER_CTRL_PWM, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0, .duty = 0,
    };
    buzzer_ready = ledc_channel_config(&channel) == ESP_OK;
}

static bool bcd(uint8_t value, unsigned max, uint8_t *out)
{
    if ((value & 15) > 9 || (value >> 4) > 9) return false;
    unsigned v = (value >> 4) * 10 + (value & 15);
    if (v > max) return false;
    *out = v;
    return true;
}

static void poll_status(void)
{
    if (pmic) {
        uint8_t s[2], v[2], percent;
        uint8_t id;
        const bool recovered = !status.pmic_ready;
        if (read_reg(pmic, AXP2101_ID_REG, &id, 1) == ESP_OK && id == AXP2101_ID &&
            read_reg(pmic, 0, s, sizeof(s)) == ESP_OK) {
            status.pmic_ready = true;
            if (recovered) {
                /* A recovered PMIC may have reset IRQ masks. Re-enable only
                 * the application's key bits; preserve every other source. */
                if (update_reg(pmic, 0x41, 0, PEK_RISE | PEK_FALL | PEK_SHORT) != ESP_OK)
                    status.pmic_ready = false;
            }
            status.battery_present = (s[0] & 8) != 0;
            status.usb_present = (s[0] & 0x20) != 0 && !(s[1] & 8);
            status.charging = (s[1] >> 5) == 1;
            status.battery_percent = -1;
            status.battery_mv = 0;
            if (status.battery_present) {
                if (read_reg(pmic, 0xA4, &percent, 1) == ESP_OK && percent <= 100)
                    status.battery_percent = percent;
                if (read_reg(pmic, 0x34, v, 2) == ESP_OK)
                    status.battery_mv = ((v[0] & 0x1F) << 8) | v[1];
            }
        } else {
            status.pmic_ready = false;
            status.battery_present = status.charging = status.usb_present = false;
            status.battery_percent = -1;
            status.battery_mv = 0;
            power_down = false;
            power_clicks = 0;
        }
    }
    if (rtc) {
        uint8_t ctrl, t[3];
        status.time_valid = false;
        /* NXP PCF85063A: 0x04 seconds OS flag, then minute/hour BCD.
         * Read only; never overwrite the clock with compilation time. */
        status.rtc_ready = read_reg(rtc, 0, &ctrl, 1) == ESP_OK &&
                           read_reg(rtc, 4, t, sizeof(t)) == ESP_OK;
        if (status.rtc_ready && !(t[0] & 0x80) && !(ctrl & 0x20)) {
            uint8_t hour = 0;
            bool ok;
            if (ctrl & 2) {
                ok = bcd(t[2] & 0x1F, 12, &hour) && hour >= 1;
                hour = (hour % 12) + ((t[2] & 0x20) ? 12 : 0);
            } else ok = bcd(t[2] & 0x3F, 23, &hour);
            status.time_valid = ok && bcd(t[0] & 0x7F, 59, &status.second) &&
                                bcd(t[1] & 0x7F, 59, &status.minute);
            if (status.time_valid) status.hour = hour;
        }
    }
    if (imu)
        status.imu_ready = read_reg(imu, 0, &status.imu_id, 1) == ESP_OK && status.imu_id == 0x24;
}

esp_err_t opal_board_init(void)
{
    if (initialized) return ESP_OK;
    status.battery_percent = -1;
    gpio_config_t inputs = {
        .pin_bit_mask = (1ULL << GPIO_NUM_0) | (1ULL << TP_IRQ) | (1ULL << PMIC_IRQ),
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&inputs);
    if (err != ESP_OK) return err;
    /* SD_DET is biased by external resistors to ALDO3 and ground.
     * The socket drives the net low with a card.
     * Explicitly disable the reset-time strap pull-down in application mode. */
    const gpio_config_t card_detect = {
        .pin_bit_mask = 1ULL << TF_CARD_DET,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
    };
    if ((err = gpio_config(&card_detect)) != ESP_OK) return err;
    /* Keep the local button and card interlock alive even if I2C setup fails. */
    card_raw = card_stable = gpio_get_level(TF_CARD_DET) == 0;
    status.card_present = card_stable;
    initialized = true;
    init_rgb();
    init_buzzer();
    gpio_config_t reset = {.pin_bit_mask = 1ULL << TP_RST, .mode = GPIO_MODE_OUTPUT};
    if ((err = gpio_config(&reset)) != ESP_OK) return err;
    gpio_set_level(TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(200));
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0, .sda_io_num = I2C0_SDA, .scl_io_num = I2C0_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    err = i2c_new_master_bus(&cfg, &bus);
    if (err != ESP_OK) return err;
    touch = add_device(TOUCH_ADDR);
    status.touch_ready = read_reg(touch, 0xA7, &status.touch_id, 1) == ESP_OK;
    pmic = add_device(PMIC_ADDR);
    uint8_t id = 0;
    status.pmic_ready = read_reg(pmic, AXP2101_ID_REG, &id, 1) == ESP_OK && id == AXP2101_ID;
    if (status.pmic_ready) {
        (void)opal_board_power_init();
        /* Enable only PEK edge/short IRQ bits, preserve other configured IRQs.
         * Hardware long-press protection remains untouched as a failsafe. */
        err = update_reg(pmic, 0x41, 0, PEK_RISE | PEK_FALL | PEK_SHORT);
        if (err == ESP_OK) err = write_reg(pmic, 0x49, PEK_RISE | PEK_FALL | PEK_SHORT);
        if (err == ESP_OK) err = update_reg(pmic, 0x30, 0, 1); /* Battery ADC only. */
        if (err != ESP_OK) ESP_LOGW(TAG, "PMIC key/ADC setup: %s", esp_err_to_name(err));
    }
    rtc = add_device(RTC_ADDR);
    status.rtc_ready = rtc != NULL;
    imu = add_device(0x68);
    if (!imu) imu = add_device(0x69);
    status.imu_ready = read_reg(imu, 0, &status.imu_id, 1) == ESP_OK && status.imu_id == 0x24;
    /* BMI270 identification only. Its configuration blob and sensor setup are
     * intentionally deferred; ID presence must not masquerade as live IMU. */
    err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        install_input_irq(TP_IRQ, (void *)1);
        install_input_irq(PMIC_IRQ, NULL);
    }
    poll_status();
    ESP_LOGI(TAG, "touch=%s id=%02X PMIC=%s RTC=%s BMI270=%s card=%d",
             status.touch_ready ? "ready" : "absent", status.touch_id,
             status.pmic_ready ? "ready" : "absent", status.rtc_ready ? "ready" : "absent",
             status.imu_ready ? "identified" : "absent", card_stable);
    return ESP_OK;
}

static void poll_touch(int64_t now, opal_board_input_t *input)
{
    if (!touch) return;
    if (!touch_irq && now < next_touch) goto output;
    touch_irq = false;
    next_touch = now + (!status.touch_ready ? 1000000 : touch_down ? 20000 : 60000);
    if (!status.touch_ready) {
        if (read_reg(touch, 0xA7, &status.touch_id, 1) != ESP_OK) goto output;
        status.touch_ready = true;
    }
    uint8_t data[7];
    if (read_reg(touch, 0, data, sizeof(data)) == ESP_OK) {
        touch_failures = 0;
        uint16_t x = ((data[3] & 15) << 8) | data[4];
        uint16_t y = ((data[5] & 15) << 8) | data[6];
        bool down = (data[2] & 15) != 0 && x < 460 && y < 460;
        input->touch_pressed = down && !touch_down;
        touch_down = down;
        if (down) { touch_x = 459 - x; touch_y = 459 - y; }
    } else {
        touch_down = false;
        if (++touch_failures >= 3) {
            touch_failures = 0;
            status.touch_ready = false;
            next_touch = now + 1000000;
        }
    }
output:
    input->touch_down = touch_down;
    input->touch_x = touch_x;
    input->touch_y = touch_y;
}

static void poll_power(int64_t now, opal_board_input_t *input)
{
    if (!status.pmic_ready) return;
    if (pmic_irq || now >= next_pmic) {
        pmic_irq = false;
        next_pmic = now + 40000;
        uint8_t irq;
        if (read_reg(pmic, 0x49, &irq, 1) == ESP_OK) {
            power_failures = 0;
            uint8_t key = irq & (PEK_RISE | PEK_FALL | PEK_SHORT);
            /* Do not consume status until acknowledging it succeeded. */
            if (key && write_reg(pmic, 0x49, key) == ESP_OK) {
                if ((key & PEK_FALL) && !power_down) {
                    power_down = true;
                    power_long_sent = false;
                    power_start = now;
                }
                if (key & PEK_RISE) {
                    if (power_down && !power_long_sent && now - power_start >= 1500000) {
                        input->power_key = OPAL_KEY_HOLD;
                        power_clicks = 0;
                    }
                    power_down = false;
                }
                /* Short IRQ fires once per release; do not count the rise too. */
                if ((key & PEK_SHORT) && !power_long_sent && input->power_key == OPAL_KEY_NONE) {
                    if (power_clicks && now <= power_click_deadline) {
                        input->power_key = OPAL_KEY_DOUBLE;
                        power_clicks = 0;
                    } else {
                        power_clicks = 1;
                        power_click_deadline = now + 320000;
                    }
                }
            } else if (key) {
                /* A lost release acknowledgement must not become a later
                 * synthetic 4s shutdown from an old falling edge. */
                power_down = false;
                power_clicks = 0;
            }
        } else {
            power_down = false;
            power_clicks = 0;
            if (++power_failures >= 3) {
                power_failures = 0;
                status.pmic_ready = false;
                status.battery_present = status.charging = status.usb_present = false;
                status.battery_percent = -1;
                status.battery_mv = 0;
            }
        }
    }
    if (power_down && !power_long_sent && now - power_start >= 4000000) {
        input->power_key = OPAL_KEY_SHUTDOWN;
        power_long_sent = true;
        power_clicks = 0;
    }
    if (power_clicks && !power_down && now > power_click_deadline && input->power_key == OPAL_KEY_NONE) {
        input->power_key = OPAL_KEY_CLICK;
        power_clicks = 0;
    }
}

static unsigned heartbeat_pulse(unsigned phase, unsigned peak, unsigned width)
{
    if (phase >= width) return 0;
    const unsigned rise = width / 4;
    if (phase < rise) return peak * phase / rise;
    return peak * (width - phase) / (width - rise);
}

static uint8_t heartbeat_sample(int64_t now)
{
    if (indicator == OPAL_INDICATOR_SLEEP) {
        heartbeat_phase = 0;
        heartbeat_energy_q8 = 0;
        heartbeat_last_us = 0;
        heartbeat_period_ms = 2000;
        return 0;
    }

    const int64_t delta = heartbeat_last_us ? (now - heartbeat_last_us) / 1000 : 25;
    const unsigned elapsed_ms = delta > 100 ? 100U : (unsigned)delta;
    heartbeat_last_us = now;
    const int32_t error = ((int32_t)heartbeat_activity << 8) - heartbeat_energy_q8;
    heartbeat_energy_q8 += error * (int32_t)elapsed_ms / (error > 0 ? 100 : 420);
    const unsigned energy = (unsigned)heartbeat_energy_q8 >> 8;

    heartbeat_period_ms = 2000U - energy * 1200U / 127U;
    heartbeat_phase += elapsed_ms * 65536U / heartbeat_period_ms;
    const unsigned phase = heartbeat_phase >> 6;
    const unsigned beat = heartbeat_pulse(phase, 127, 116);
    const unsigned echo = phase >= 127U ? heartbeat_pulse(phase - 127U, 67, 84) : 0;
    const unsigned pulse = (beat + echo) * (78U + energy * 49U / 127U) / 127U;
    const unsigned glow = energy / 5U + heartbeat_reply / 2U;
    const unsigned level = pulse + (127U - pulse) * glow / 127U;
    return (heartbeat_peak * level + 63U) / 127U;
}

static void poll_rgb(int64_t now)
{
    if (!rgb || rgb_busy || now < next_rgb) return;
    next_rgb = now + 25000;
    const uint8_t beat = heartbeat_sample(now);
    opal_rgb_color_t status = {0, 12, 0};
    if (indicator == OPAL_INDICATOR_BUSY) status = (opal_rgb_color_t){18, 5, 0};
    if (indicator == OPAL_INDICATOR_ERROR) status = (opal_rgb_color_t){20, 0, 0};
    const bool sleep = indicator == OPAL_INDICATOR_SLEEP;
    uint8_t data[6];
    for (unsigned i = 0; i < 2; ++i) {
        const opal_rgb_color_t color = opal_rgb_resolve(&rgb_pixel[i], beat, rgb_model, status, sleep);
        data[i * 3] = color.g;
        data[i * 3 + 1] = color.r;
        data[i * 3 + 2] = color.b;
    }
    heartbeat_last_level = beat;
    if (rgb_updates && !memcmp(data, rgb_last, sizeof(data))) return;
    for (unsigned i = 0; i < 48; ++i) {
        bool one = data[i / 8] & (0x80U >> (i % 8));
        rgb_symbols[i] = (rmt_symbol_word_t){
            .level0 = 1, .duration0 = one ? 9 : 3,
            .level1 = 0, .duration1 = one ? 3 : 9,
        };
    }
    rgb_symbols[48] = (rmt_symbol_word_t){.duration0 = 500, .duration1 = 500};
    rmt_transmit_config_t tx = {.flags.queue_nonblocking = true};
    rgb_busy = true;
    esp_err_t err = rmt_transmit(rgb, rgb_encoder, rgb_symbols, sizeof(rgb_symbols), &tx);
    if (err != ESP_OK) {
        rgb_busy = false;
        return;
    }
    memcpy(rgb_last, data, sizeof(data));
    ++rgb_updates;
}

static void stop_buzzer(void)
{
    if (buzzer_ready) ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
    buzzer_off = 0;
    buzzer_preview_active = false;
}

void opal_board_poll(opal_board_input_t *input, bool counter_mode)
{
    if (!input) return;
    memset(input, 0, sizeof(*input));
    if (!initialized) return;
    int64_t now = esp_timer_get_time();
    input->user_key = opal_key_update(&user_key, gpio_get_level(GPIO_NUM_0) == 0, now, counter_mode);
    const int card_level = gpio_get_level(TF_CARD_DET);
    const bool card = card_level == 0;
    if (card != card_raw) { card_raw = card; card_change = now; }
    if (card != card_stable && now - card_change >= 30000) {
        card_stable = card;
        ESP_LOGI(TAG, "TF %s", card ? "inserted" : "removed");
    }
    input->card_present = status.card_present = card_stable;
    poll_touch(now, input);
    poll_power(now, input);
    if (now >= next_status) {
        next_status = now + 1000000;
        poll_status();
    }
    if (now >= next_card_log) {
        next_card_log = now + 30000000;
        ESP_LOGI(TAG, "TF GPIO46=%d raw_inserted=%d stable_inserted=%d",
                 card_level, card, card_stable);
    }
    if (buzzer_off && now >= buzzer_off) stop_buzzer();
    poll_rgb(now);
}

void opal_board_get_status(opal_board_status_t *out)
{
    if (out) *out = status;
}

static uint8_t bounded_percent(uint8_t percent)
{
    return percent > 100 ? 100 : percent;
}

static uint16_t bounded_frequency(uint16_t frequency_hz)
{
    if (frequency_hz < 200) return 200;
    if (frequency_hz > 10000) return 10000;
    return frequency_hz;
}

static void start_buzzer(uint8_t volume, uint16_t frequency_hz, bool preview)
{
    if (!buzzer_ready) return;
    esp_err_t err = ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, frequency_hz);
    /* Limit duty to <=25%; this is an audible-level control, not a calibrated
     * acoustic volume or arbitrary waveform synthesizer. */
    if (err == ESP_OK) err = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, volume * 256U / 100U);
    if (err == ESP_OK) err = ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    if (err != ESP_OK) {
        stop_buzzer();
        return;
    }
    buzzer_off = esp_timer_get_time() + (preview ? BUZZER_PREVIEW_US : BUZZER_FEEDBACK_US);
    buzzer_preview_active = preview;
}

void opal_board_feedback(void)
{
    if (!sound_enabled || !sound_volume || buzzer_preview_active) return;
    start_buzzer(sound_volume, sound_hz, false);
}

void opal_board_feedback_preview(uint8_t volume, uint16_t frequency_hz)
{
    if (volume == 0) {
        if (buzzer_off) stop_buzzer();
        return;
    }
    start_buzzer(bounded_percent(volume), bounded_frequency(frequency_hz), true);
}

void opal_board_set_sound(bool enabled, uint8_t volume, uint16_t frequency_hz)
{
    sound_enabled = enabled;
    sound_volume = bounded_percent(volume);
    sound_hz = bounded_frequency(frequency_hz);
    if ((!enabled || !sound_volume) && buzzer_ready) stop_buzzer();
}

void opal_board_set_heartbeat(uint8_t brightness)
{
    const uint8_t peak = (bounded_percent(brightness) * HEARTBEAT_PEAK_MAX + 99U) / 100U;
    if (peak == heartbeat_peak) return;
    heartbeat_peak = peak;
    next_rgb = 0;
}

void opal_board_set_heartbeat_activity(uint8_t activity, uint8_t reply)
{
    heartbeat_activity = activity > 127 ? 127 : activity;
    heartbeat_reply = reply > 127 ? 127 : reply;
}

void opal_board_set_rgb_pixel(unsigned index, const opal_rgb_pixel_t *pixel)
{
    if (index >= 2 || !opal_rgb_pixel_valid(pixel)) return;
    if (opal_rgb_pack(&rgb_pixel[index]) == opal_rgb_pack(pixel)) return;
    rgb_pixel[index] = *pixel;
    next_rgb = 0;
}

void opal_board_set_rgb_model(opal_rgb_color_t color)
{
    rgb_model = color;
}

void opal_board_report_heartbeat(void)
{
    ESP_LOGI(TAG, "heartbeat: activity=%u reply=%u period=%u ms level=%u cap=%u status GRB=%u/%u/%u RMT frames=%lu",
             heartbeat_activity, heartbeat_reply, heartbeat_period_ms, heartbeat_last_level, heartbeat_peak,
             rgb_last[3], rgb_last[4], rgb_last[5], (unsigned long)rgb_updates);
    ESP_LOGI(TAG, "RGB routes: %u/%u GRB=%u/%u/%u,%u/%u/%u", rgb_pixel[0].route, rgb_pixel[1].route,
             rgb_last[0], rgb_last[1], rgb_last[2], rgb_last[3], rgb_last[4], rgb_last[5]);
}

void opal_board_set_indicator(opal_indicator_t state)
{
    indicator = state;
    next_rgb = 0;
}

esp_err_t opal_board_pmic_verify(void)
{
    uint8_t id;
    const esp_err_t err = read_reg(pmic, AXP2101_ID_REG, &id, 1);
    if (err != ESP_OK) return err;
    return id == AXP2101_ID ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t set_aldo3_enabled(bool enabled)
{
    uint8_t control;
    esp_err_t err = read_reg(pmic, AXP2101_LDO_ENABLE, &control, 1);
    if (err != ESP_OK) return err;
    if (((control & AXP2101_ALDO3_ENABLE) != 0) == enabled) return ESP_OK;

    const uint8_t next = enabled ? (control | AXP2101_ALDO3_ENABLE) : (control & ~AXP2101_ALDO3_ENABLE);
    err = write_reg(pmic, AXP2101_LDO_ENABLE, next);
    if (err == ESP_OK) err = read_reg(pmic, AXP2101_LDO_ENABLE, &control, 1);
    if (err != ESP_OK) return err;
    return ((control & AXP2101_ALDO3_ENABLE) != 0) == enabled ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t restore_tf_rail(void)
{
    if (!tf_rail_restore_off) return ESP_OK;
    esp_err_t err = opal_board_pmic_verify();
    if (err == ESP_OK) err = set_aldo3_enabled(false);
    if (err == ESP_OK) tf_rail_restore_off = false;
    return err;
}

esp_err_t opal_board_set_tf_power(bool enabled)
{
    if (!enabled) {
        tf_rail_in_use = false;
        return restore_tf_rail();
    }
    /* A failed earlier enable may have reached the PMIC. Recover ownership
     * before a new acquire can mistake our own write for an externally-on rail. */
    if (!tf_rail_in_use) {
        const esp_err_t err = restore_tf_rail();
        if (err != ESP_OK) return err;
    }
    esp_err_t err = opal_board_pmic_verify();
    uint8_t voltage, control;
    if (err == ESP_OK) err = read_reg(pmic, AXP2101_ALDO3_VOLTAGE, &voltage, 1);
    if (err == ESP_OK) err = read_reg(pmic, AXP2101_LDO_ENABLE, &control, 1);
    if (err != ESP_OK) return err;
    /* ALDO3 also supplies the BMI270, WS2812 LEDs and buzzer. Borrow an
     * already-configured 3.3 V rail and never rewrite its voltage selector. */
    if ((voltage & AXP2101_ALDO3_VOLTAGE_MASK) != AXP2101_ALDO3_3300_MV) {
        ESP_LOGW(TAG, "TF supply ALDO3 rejected: voltage code %u, enabled=%u",
                 (unsigned)(voltage & AXP2101_ALDO3_VOLTAGE_MASK),
                 (unsigned)((control & AXP2101_ALDO3_ENABLE) != 0));
        return ESP_ERR_INVALID_STATE;
    }
    if (!(control & AXP2101_ALDO3_ENABLE)) {
        tf_rail_restore_off = true;
        err = set_aldo3_enabled(true);
        if (err != ESP_OK) {
            const esp_err_t rollback = restore_tf_rail();
            if (rollback != ESP_OK) ESP_LOGE(TAG, "TF rail rollback pending: %s", esp_err_to_name(rollback));
            return err;
        }
        vTaskDelay(pdMS_TO_TICKS(20) + 1);
    }
    tf_rail_in_use = true;
    return ESP_OK;
}

esp_err_t opal_board_shutdown(void)
{
    if (!status.pmic_ready) return ESP_ERR_INVALID_STATE;
    (void)opal_board_power_disable_all();
    return update_reg(pmic, 0x10, 0, 1);
}
