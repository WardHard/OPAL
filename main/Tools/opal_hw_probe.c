#include "opal_hw_probe.h"

#include <inttypes.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/uart.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_private/esp_clk.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "hal/uart_ll.h"
#include "opal_tools.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"
#include "soc/ledc_struct.h"
#include "soc/uart_pins.h"

static const char *TAG = "opal_hw";
static const uart_port_t port = UART_NUM_1;
static const ledc_mode_t ledc_mode = LEDC_LOW_SPEED_MODE;
static const ledc_timer_t ledc_timer = LEDC_TIMER_1;

typedef struct {
    uint32_t routes;
    uint32_t uart_rx;
    bool uart_tx_unrouted;
} pad_routes_t;

static pad_routes_t pad_routes(void)
{
    pad_routes_t sample = {
        .routes = 2166136261U,
        .uart_rx = REG_READ(GPIO_FUNC15_IN_SEL_CFG_REG),
        .uart_tx_unrouted = true,
    };
    for (int pin = 0; pin < GPIO_NUM_MAX; ++pin) {
        if (!GPIO_IS_VALID_GPIO(pin)) continue;
        gpio_io_config_t io;
        if (gpio_get_io_config(pin, &io) != ESP_OK) {
            sample.uart_tx_unrouted = false;
            continue;
        }
        const uint32_t route = io.sig_out | (io.fun_sel << 10) | ((uint32_t)io.oe << 13) |
                               ((uint32_t)io.ie << 14) | ((uint32_t)io.oe_ctrl_by_periph << 15) |
                               ((uint32_t)io.oe_inv << 16);
        sample.routes = (sample.routes ^ route) * 16777619U;
        if ((io.fun_sel == PIN_FUNC_GPIO && io.sig_out >= U1TXD_OUT_IDX && io.sig_out <= U1DTR_OUT_IDX) ||
            (pin == U1TXD_GPIO_NUM && io.fun_sel == U1TXD_MUX_FUNC) ||
            (pin == U1RTS_GPIO_NUM && io.fun_sel == U1RTS_MUX_FUNC)) {
            sample.uart_tx_unrouted = false;
        }
    }
    return sample;
}

/* LEDC counter ticks independently of the requested rate and CPU cycle counter.
 * Measure less than half a period and use the configured wrap mask; a task
 * preemption cannot turn a missed revolution into a plausible sample. */
static uint32_t ledc_measure_millihz(uint32_t hz, uint32_t bits)
{
    const uint32_t cpu_hz = esp_clk_cpu_freq();
    const uint32_t ticks_per_period = 1U << bits;
    uint32_t gate_us = 333333U / hz;
    if (gate_us > 2500U) gate_us = 2500U;
    if (gate_us < 2U) return 0;
    for (unsigned retry = 0; retry < 3; ++retry) {
        const uint32_t start = esp_cpu_get_cycle_count();
        const uint32_t first = LEDC.timer_group[ledc_mode].timer[ledc_timer].value.timer_cnt;
        esp_rom_delay_us(gate_us);
        const uint32_t elapsed = (uint32_t)esp_cpu_get_cycle_count() - start;
        const uint32_t last = LEDC.timer_group[ledc_mode].timer[ledc_timer].value.timer_cnt;
        const uint32_t ticks = (last - first) & (ticks_per_period - 1U);
        if (!elapsed || elapsed >= cpu_hz / (2U * hz) || ticks < 8U || ticks >= ticks_per_period / 2U)
            continue;
        const uint64_t denominator = (uint64_t)elapsed * ticks_per_period;
        return ((uint64_t)cpu_hz * ticks * 1000U + denominator / 2U) / denominator;
    }
    return 0;
}

static bool ledc_probe(void)
{
    /* The S3 uses a global LEDC source. The production PWM and buzzer select
     * APB (selector 1). Refuse to switch a different clock under their channels. */
    if (LEDC.conf.apb_clk_sel != 1U) {
        ESP_LOGW(TAG, "LEDC timer1 skipped: shared APB clock is unavailable");
        return false;
    }
    for (unsigned i = 0; i < LEDC_CHANNEL_MAX; ++i) {
        const uint32_t configured = LEDC.channel_group[ledc_mode].channel[i].conf0.val;
        if ((configured & 3U) == ledc_timer && (configured & BIT(2))) {
            ESP_LOGW(TAG, "LEDC timer1 skipped: channel %u still drives this timer", i);
            return false;
        }
    }
    const uint32_t cases[] = {OPAL_PWM_FREQ_MAX, 2345U, OPAL_PWM_FREQ_MIN};
    uint32_t previous = LEDC.timer_group[ledc_mode].timer[ledc_timer].conf.clock_divider ?
                        ledc_get_freq(ledc_mode, ledc_timer) : 0;
    bool ok = true;
    bool started = false;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint32_t requested = cases[i];
        ledc_timer_config_t config = {
            .speed_mode = ledc_mode,
            .timer_num = ledc_timer,
            .duty_resolution = ledc_find_suitable_duty_resolution(80000000U, requested),
            .freq_hz = requested,
            .clk_cfg = LEDC_USE_APB_CLK,
        };
        const esp_err_t err = ledc_timer_config(&config);
        started |= err == ESP_OK;
        const uint32_t actual = err == ESP_OK ? ledc_get_freq(ledc_mode, ledc_timer) : 0;
        if (actual) {
            /* The register readback is the pending configuration. Allow the
             * previous rollover and a full new period before sampling. */
            const uint32_t guard_us = 25U + 1000000U / actual +
                                      (previous ? 1000000U / previous : 0U);
            if (guard_us >= 2000U) vTaskDelay(pdMS_TO_TICKS((guard_us + 999U) / 1000U) + 1);
            else esp_rom_delay_us(guard_us);
            previous = actual;
        }
        const uint32_t measured = actual ? ledc_measure_millihz(actual, config.duty_resolution) : 0;
        const uint32_t expect = actual * 1000U;
        const uint32_t diff = measured > expect ? measured - expect : expect - measured;
        const bool passed = measured != 0 && diff <= expect / 20U + 100U;
        ESP_LOGI(TAG, "LEDC timer1 requested=%" PRIu32 " readback=%" PRIu32
                 " measured=%" PRIu32 ".%03" PRIu32 " Hz %s err=%s",
                 requested, actual, measured / 1000U, measured % 1000U,
                 passed ? "PASS" : "FAIL", esp_err_to_name(err));
        ok &= passed;
    }
    if (started) {
        const esp_err_t reset = ledc_timer_rst(ledc_mode, ledc_timer);
        const esp_err_t pause = ledc_timer_pause(ledc_mode, ledc_timer);
        const ledc_timer_config_t remove = {
            .speed_mode = ledc_mode, .timer_num = ledc_timer, .deconfigure = true,
        };
        const esp_err_t cleanup = pause == ESP_OK ? ledc_timer_config(&remove) : pause;
        if (reset != ESP_OK || cleanup != ESP_OK) {
            ESP_LOGW(TAG, "LEDC timer1 cleanup reset=%s remove=%s", esp_err_to_name(reset), esp_err_to_name(cleanup));
            ok = false;
        }
    }
    return ok;
}

static esp_err_t uart_transfer(const uint8_t *send, int bytes, uint32_t expect_us, uint32_t *tx_us)
{
    uint8_t received[64];
    uart_dev_t *hw = UART_LL_GET_HW(port);
    const int64_t start = esp_timer_get_time();
    if (uart_tx_chars(port, (const char *)send, bytes) != bytes) return ESP_FAIL;
    /* TX idle can be briefly true before the first slow-clock frame starts.
     * The independent observation is returned bytes in the hardware FIFO. */
    const uint32_t timeout_us = expect_us + expect_us / 3U + 3000U;
    uint32_t elapsed;
    do {
        elapsed = (uint32_t)(esp_timer_get_time() - start);
        if (uart_ll_get_rxfifo_len(hw) >= (uint32_t)bytes && uart_ll_is_tx_idle(hw)) {
            *tx_us = elapsed;
            uart_ll_read_rxfifo(hw, received, bytes);
            return memcmp(send, received, bytes) ? ESP_ERR_INVALID_RESPONSE : ESP_OK;
        }
        if (elapsed + 12000U < expect_us) vTaskDelay(pdMS_TO_TICKS(10));
    } while (elapsed < timeout_us);
    *tx_us = elapsed;
    return ESP_ERR_TIMEOUT;
}

static bool uart_case(uint32_t requested, unsigned bytes, const uint8_t *message)
{
    esp_err_t err = uart_driver_install(port, 256, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "UART1 temporary driver: %s", esp_err_to_name(err));
        return false;
    }
    const uart_config_t config = {
        .baud_rate = (int)requested,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    err = uart_param_config(port, &config);
    /* A freshly configured UART follows the production open path at every
     * rate, including rates with a large source-clock divider. */
    if (err == ESP_OK) vTaskDelay(pdMS_TO_TICKS(2));
    if (err == ESP_OK) err = uart_set_loop_back(port, true);
    if (err == ESP_OK) err = uart_disable_rx_intr(port);
    uint32_t actual = 0;
    if (err == ESP_OK) err = uart_get_baudrate(port, &actual);
    const uint32_t expect = actual ? (10000000U * bytes + actual / 2U) / actual : 0;
    if (err == ESP_OK && !expect) err = ESP_ERR_INVALID_RESPONSE;
    uint32_t tx_us = 0;
    bool ok = false;
    for (unsigned retry = 0; err == ESP_OK && retry < 2; ++retry) {
        uart_ll_rxfifo_rst(UART_LL_GET_HW(port));
        err = uart_transfer(message, bytes, expect, &tx_us);
        const uint32_t delta = tx_us > expect ? tx_us - expect : expect - tx_us;
        ok = err == ESP_OK && delta <= expect / 5U + 35U;
        if (ok) break;
    }
    ESP_LOGI(TAG, "UART1 internal loopback requested=%" PRIu32 " readback=%" PRIu32
             " bytes=%u tx=%" PRIu32 " us expected=%" PRIu32 " us %s err=%s",
             requested, actual, bytes, tx_us, expect, ok ? "PASS" : "FAIL", esp_err_to_name(err));
    const esp_err_t loop = uart_set_loop_back(port, false);
    const esp_err_t cleanup = uart_driver_delete(port);
    if (loop != ESP_OK || cleanup != ESP_OK) {
        ESP_LOGW(TAG, "UART1 cleanup loopback=%s driver=%s", esp_err_to_name(loop), esp_err_to_name(cleanup));
        ok = false;
    }
    return ok;
}

static bool uart_probe(void)
{
    if (uart_is_driver_installed(port)) {
        ESP_LOGW(TAG, "UART1 loopback skipped: driver already installed");
        return false;
    }
    static const struct { uint32_t rate; uint8_t bytes; } cases[] = {
        {OPAL_UART_BAUD_MIN, 1}, {123457U, 16}, {OPAL_UART_BAUD_MAX, 64},
    };
    uint8_t message[64];
    for (unsigned i = 0; i < sizeof(message); ++i) message[i] = (uint8_t)(0xa5U + 73U * i);
    bool ok = true;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        if (uart_is_driver_installed(port)) return false;
        ok &= uart_case(cases[i].rate, cases[i].bytes, message);
    }
    return ok;
}

void opal_hw_probe_report(void)
{
    const pad_routes_t before = pad_routes();
    const bool pwm = ledc_probe();
    const bool uart = before.uart_tx_unrouted && uart_probe();
    if (!before.uart_tx_unrouted) ESP_LOGW(TAG, "UART1 loopback skipped: a TX/handshake output is still routed");
    /* The driver's first enable can tie this inactive peripheral input to
     * constant high during reset. Restore that selector without writing any
     * GPIO pad's mode, pull, output enable or output matrix. */
    if (REG_READ(GPIO_FUNC15_IN_SEL_CFG_REG) != before.uart_rx)
        REG_WRITE(GPIO_FUNC15_IN_SEL_CFG_REG, before.uart_rx);
    const pad_routes_t after = pad_routes();
    const bool same = before.routes == after.routes && before.uart_rx == after.uart_rx;
    ESP_LOGI(TAG, "hardware probe %s: LEDC timer=%s, UART1 loopback=%s, GPIO routing=%s",
             pwm && uart && same ? "PASS" : "FAIL",
             pwm ? "PASS" : "FAIL", uart ? "PASS" : "FAIL", same ? "unchanged" : "changed");
}
