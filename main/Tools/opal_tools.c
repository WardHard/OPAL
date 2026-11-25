#include "opal_tools.h"

#include <string.h>
#include "pin_map.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "sdkconfig.h"
#ifdef CONFIG_OPAL_DAP_PROBE
#include "opal_dap_board.h"
#include "opal_dap_lease.h"
#endif

#define TOOL_I2C_TIMEOUT_MS 10
#define TOOL_SCAN_TIMEOUT_MS 5
#define TOOL_PWM_CHANNEL LEDC_CHANNEL_1
#define TOOL_PWM_TIMER LEDC_TIMER_1

static const gpio_num_t pins[OPAL_FREE_PIN_COUNT] = {
    FREE_GPIO1, FREE_GPIO2, FREE_GPIO3, FREE_GPIO4,
    FREE_GPIO5, FREE_GPIO6, FREE_GPIO7, FREE_GPIO8,
};
static opal_tools_status_t state;
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t device;
static uint8_t device_address;
#ifdef CONFIG_OPAL_DAP_PROBE
static opal_dap_lease_t dap_lease;
#endif

static esp_err_t result(esp_err_t err)
{
    state.last_error = err;
    return err;
}

#ifdef CONFIG_OPAL_DAP_PROBE
static esp_err_t retire_dap_lease(void)
{
    if (!dap_lease.claimed) return ESP_OK;
    if (!opal_dap_board_safe()) return ESP_ERR_INVALID_STATE;
    return opal_dap_lease_release(&dap_lease, state.owners) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t opal_tools_dap_arm(void)
{
    if (!opal_dap_lease_take(&dap_lease, state.owners, state.tf_in_use))
        return result(ESP_ERR_INVALID_STATE);
    const esp_err_t err = opal_dap_board_start();
    if (err != ESP_OK) (void)retire_dap_lease();
    return result(err);
}

esp_err_t opal_tools_dap_stop(void)
{
    if (!dap_lease.claimed) return ESP_OK;
    const esp_err_t err = opal_dap_board_stop();
    return result(err == ESP_OK ? retire_dap_lease() : err);
}

const char *opal_tools_dap_status(void)
{
    return opal_dap_board_status();
}
#endif

int opal_tools_gpio_number(unsigned pin)
{
    return opal_pin_valid(pin) ? pins[pin - 1U] : -1;
}

static esp_err_t make_input(unsigned pin)
{
    gpio_num_t gpio = pins[pin - 1U];
    esp_err_t err = gpio_reset_pin(gpio);
    if (err == ESP_OK) {
        err = gpio_set_pull_mode(gpio, GPIO_FLOATING);
    }
    if (err == ESP_OK) {
        err = gpio_set_direction(gpio, GPIO_MODE_INPUT);
    }
    return err;
}

static esp_err_t stop_pwm(void)
{
    if (!state.pwm_pin) {
        return ESP_OK;
    }
    unsigned pin = state.pwm_pin;
    esp_err_t err = ledc_stop(LEDC_LOW_SPEED_MODE, TOOL_PWM_CHANNEL, 0);
    esp_err_t pin_err = make_input(pin);
    if (pin_err == ESP_OK) {
        state.owners[pin - 1U] = OPAL_PIN_FREE;
        state.pwm_pin = 0;
        state.pwm_hz = state.pwm_requested_hz = 0;
        state.pwm_duty = 0;
    }
    return err != ESP_OK ? err : pin_err;
}

static esp_err_t quarantine_i2c(esp_err_t err, const char *stage)
{
    /* A failed driver delete must never leave either pad muxed to that driver.
     * Retain handles/ownership for retry, and forbid further transactions. */
    esp_err_t pin_err = ESP_OK;
    if (state.i2c_sda) {
        pin_err = make_input(state.i2c_sda);
        esp_err_t next = make_input(state.i2c_scl);
        if (pin_err == ESP_OK) {
            pin_err = next;
        }
    }
    if (!state.i2c_faulted) {
        ESP_LOGE("opal_tools", "I2C teardown stage=%s err=%s detach=%s; bus quarantined",
                 stage, esp_err_to_name(err), esp_err_to_name(pin_err));
    }
    state.i2c_faulted = true;
    return err;
}

static esp_err_t close_i2c(void)
{
    state.scanning = false;
    if (device) {
        esp_err_t err = i2c_master_bus_rm_device(device);
        if (err != ESP_OK) {
            return quarantine_i2c(err, "remove_device");
        }
        device = NULL;
    }
    if (bus) {
        esp_err_t err = i2c_del_master_bus(bus);
        if (err != ESP_OK) {
            return quarantine_i2c(err, "delete_bus");
        }
        bus = NULL;
    }
    esp_err_t err = ESP_OK;
    for (unsigned pin = 1; pin <= OPAL_FREE_PIN_COUNT; ++pin) {
        if (state.owners[pin - 1U] == OPAL_PIN_I2C) {
            esp_err_t pin_err = make_input(pin);
            if (err == ESP_OK) {
                err = pin_err;
            }
            if (pin_err == ESP_OK) {
                state.owners[pin - 1U] = OPAL_PIN_FREE;
            }
        }
    }
    if (err == ESP_OK) {
        state.i2c_sda = 0;
        state.i2c_scl = 0;
        state.i2c_hz = 0;
        state.i2c_faulted = false;
    } else {
        quarantine_i2c(err, "detach_pads");
    }
    return err;
}

esp_err_t opal_tools_set_tf_in_use(bool in_use)
{
    if (in_use && !state.tf_in_use) {
        for (unsigned pin = 6; pin <= OPAL_FREE_PIN_COUNT; ++pin) {
            if (state.owners[pin - 1U] != OPAL_PIN_FREE) return ESP_ERR_INVALID_STATE;
        }
    }
    state.tf_in_use = in_use;
    return ESP_OK;
}

void opal_tools_init(bool card_present)
{
    /* The application calls once, after board GPIO46 configuration. */
    memset(&state, 0, sizeof(state));
    state.card_present = card_present;
}

static bool i2c_ready(void)
{
    return bus && !state.i2c_faulted && !opal_pin_blocked(state.i2c_sda, state.tf_in_use) &&
           !opal_pin_blocked(state.i2c_scl, state.tf_in_use);
}

void opal_tools_poll(bool card_present)
{
    state.card_present = card_present;
#ifdef CONFIG_OPAL_DAP_PROBE
    if (dap_lease.claimed && opal_dap_board_safe()) (void)retire_dap_lease();
#endif
    opal_uart_poll();
    for (unsigned pin = 1; pin <= OPAL_FREE_PIN_COUNT; ++pin) {
        if (state.owners[pin - 1U] == OPAL_PIN_INPUT || state.owners[pin - 1U] == OPAL_PIN_OUTPUT) {
            state.levels[pin - 1U] = gpio_get_level(pins[pin - 1U]);
        }
    }
    if (!state.scanning) {
        return;
    }
    if (!i2c_ready()) {
        state.scanning = false;
        state.last_error = ESP_ERR_INVALID_STATE;
        return;
    }
    unsigned address = state.scan_next;
    esp_err_t err = i2c_master_probe(bus, address, TOOL_SCAN_TIMEOUT_MS);
    if (err == ESP_OK) {
        state.found[address / 8U] |= (uint8_t)(1U << (address % 8U));
        ++state.found_count;
        ESP_LOGI("opal_tools", "I2C found 0x%02x", address);
    } else if (err != ESP_ERR_NOT_FOUND) {
        state.scanning = false;
        state.last_error = err;
        return;
    }
    ++state.scan_next;
    if (state.scan_next > 0x77U) {
        state.scanning = false;
    }
}

void opal_tools_get_status(opal_tools_status_t *status)
{
    if (status) {
        *status = state;
    }
}

esp_err_t opal_tools_i2c_open(unsigned sda, unsigned scl, uint32_t hz)
{
    if (!opal_pin_valid(sda) || !opal_pin_valid(scl) || sda == scl || (hz != 100000U && hz != 400000U)) {
        return result(ESP_ERR_INVALID_ARG);
    }
    if (!opal_pin_can_i2c(sda, scl, state.tf_in_use, state.owners)) {
        return result(ESP_ERR_INVALID_STATE);
    }
    esp_err_t err = close_i2c();
    if (err != ESP_OK) {
        return result(err);
    }
    i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = pins[sda - 1U],
        .scl_io_num = pins[scl - 1U],
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    err = i2c_new_master_bus(&config, &bus);
    if (err != ESP_OK) {
        make_input(sda);
        make_input(scl);
        return result(err);
    }
    state.i2c_sda = sda;
    state.i2c_scl = scl;
    state.i2c_hz = hz;
    state.owners[sda - 1U] = OPAL_PIN_I2C;
    state.owners[scl - 1U] = OPAL_PIN_I2C;
    memset(state.found, 0, sizeof(state.found));
    state.found_count = 0;
    return result(i2c_ready() ? ESP_OK : ESP_ERR_INVALID_STATE);
}

void opal_tools_i2c_scan_cancel(void)
{
    if (!state.scanning) return;
    state.scanning = false;
    state.last_error = ESP_OK;
}

esp_err_t opal_tools_i2c_scan_start(void)
{
    if (!i2c_ready()) {
        return result(ESP_ERR_INVALID_STATE);
    }
    memset(state.found, 0, sizeof(state.found));
    state.found_count = 0;
    state.scan_next = 0x08;
    state.scanning = true;
    return result(ESP_OK);
}

static esp_err_t select_device(uint8_t address)
{
    if (address < 0x08 || address > 0x77) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!i2c_ready() || state.scanning) {
        return ESP_ERR_INVALID_STATE;
    }
    if (device && device_address == address) {
        return ESP_OK;
    }
    if (device) {
        esp_err_t err = i2c_master_bus_rm_device(device);
        if (err != ESP_OK) {
            return err;
        }
        device = NULL;
    }
    i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = state.i2c_hz,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &config, &device);
    if (err == ESP_OK) {
        device_address = address;
    }
    return err;
}

esp_err_t opal_tools_i2c_read(uint8_t address, uint8_t reg, uint8_t *value)
{
    if (!value) {
        return result(ESP_ERR_INVALID_ARG);
    }
    esp_err_t err = select_device(address);
    if (err == ESP_OK) {
        uint8_t received;
        err = i2c_master_transmit_receive(device, &reg, 1, &received, 1, TOOL_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            *value = received;
        }
    }
    return result(err);
}

esp_err_t opal_tools_i2c_write(uint8_t address, uint8_t reg, uint8_t value)
{
    esp_err_t err = select_device(address);
    if (err == ESP_OK) {
        uint8_t bytes[2] = { reg, value };
        err = i2c_master_transmit(device, bytes, sizeof(bytes), TOOL_I2C_TIMEOUT_MS);
    }
    return result(err);
}

static void set_uart_owner(opal_pin_owner_t owner)
{
    state.owners[OPAL_UART_TX_PIN - 1U] = owner;
    state.owners[OPAL_UART_RX_PIN - 1U] = owner;
}

esp_err_t opal_tools_uart_open(uint32_t baud)
{
    if (!opal_uart_baud_valid(baud)) return result(ESP_ERR_INVALID_ARG);
    if (state.owners[OPAL_UART_TX_PIN - 1U] != OPAL_PIN_FREE ||
        state.owners[OPAL_UART_RX_PIN - 1U] != OPAL_PIN_FREE) {
        return result(ESP_ERR_INVALID_STATE);
    }
    set_uart_owner(OPAL_PIN_UART);
    const esp_err_t err = opal_uart_open(baud);
    if (err != ESP_OK) {
        opal_uart_status_t status;
        opal_uart_snapshot(&status);
        if (!status.faulted) set_uart_owner(OPAL_PIN_FREE);
    }
    return result(err);
}

esp_err_t opal_tools_uart_close(void)
{
    const esp_err_t err = opal_uart_close();
    if (err == ESP_OK && state.owners[OPAL_UART_TX_PIN - 1U] == OPAL_PIN_UART) {
        set_uart_owner(OPAL_PIN_FREE);
    }
    return result(err);
}

esp_err_t opal_tools_uart_send(const uint8_t *data, size_t length)
{
    return result(opal_uart_send(data, length));
}

bool opal_tools_uart_snapshot(opal_uart_status_t *out)
{
    opal_uart_snapshot(out);
    return out != NULL;
}

static esp_err_t prepare_gpio(unsigned pin)
{
    if (!opal_pin_valid(pin)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!opal_pin_can_gpio(pin, state.tf_in_use, state.owners)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (state.pwm_pin == pin) {
        esp_err_t err = stop_pwm();
        if (err != ESP_OK) {
            return err;
        }
    }
    return make_input(pin);
}

esp_err_t opal_tools_gpio_input(unsigned pin)
{
    esp_err_t err = prepare_gpio(pin);
    if (err == ESP_OK) {
        state.owners[pin - 1U] = OPAL_PIN_INPUT;
        state.levels[pin - 1U] = gpio_get_level(pins[pin - 1U]);
    }
    return result(err);
}

esp_err_t opal_tools_gpio_output(unsigned pin, bool high)
{
    esp_err_t err = prepare_gpio(pin);
    if (err == ESP_OK) {
        /* Set latch before enabling output to avoid an unintended high pulse. */
        err = gpio_set_level(pins[pin - 1U], high);
    }
    if (err == ESP_OK) {
        err = gpio_set_direction(pins[pin - 1U], GPIO_MODE_INPUT_OUTPUT);
    }
    if (err == ESP_OK) {
        state.owners[pin - 1U] = OPAL_PIN_OUTPUT;
        state.levels[pin - 1U] = high;
    }
    return result(err);
}

esp_err_t opal_tools_gpio_toggle(unsigned pin)
{
    if (!opal_pin_valid(pin)) {
        return result(ESP_ERR_INVALID_ARG);
    }
    if (opal_pin_blocked(pin, state.tf_in_use) || state.owners[pin - 1U] != OPAL_PIN_OUTPUT) {
        return result(ESP_ERR_INVALID_STATE);
    }
    bool level = !state.levels[pin - 1U];
    esp_err_t err = gpio_set_level(pins[pin - 1U], level);
    if (err == ESP_OK) {
        state.levels[pin - 1U] = level;
    }
    return result(err);
}

esp_err_t opal_tools_pwm(unsigned pin, uint32_t hz, unsigned duty_percent)
{
    if (!opal_pin_valid(pin) || hz < OPAL_PWM_FREQ_MIN || hz > OPAL_PWM_FREQ_MAX || duty_percent > 100U) {
        return result(ESP_ERR_INVALID_ARG);
    }
    if (!opal_pin_can_gpio(pin, state.tf_in_use, state.owners)) {
        return result(ESP_ERR_INVALID_STATE);
    }
    const unsigned bits = ledc_find_suitable_duty_resolution(80000000U, hz);
    if (!bits) return result(ESP_ERR_INVALID_ARG);
    esp_err_t err = stop_pwm();
    if (err != ESP_OK) {
        return result(err);
    }
    err = make_input(pin);
    if (err != ESP_OK) {
        return result(err);
    }
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = (ledc_timer_bit_t)bits,
        .timer_num = TOOL_PWM_TIMER,
        .freq_hz = hz,
        .clk_cfg = LEDC_USE_APB_CLK,
    };
    err = ledc_timer_config(&timer);
    const uint32_t actual_hz = err == ESP_OK ? ledc_get_freq(LEDC_LOW_SPEED_MODE, TOOL_PWM_TIMER) : 0;
    if (err == ESP_OK && !actual_hz) err = ESP_ERR_INVALID_RESPONSE;
    if (err != ESP_OK) {
        state.owners[pin - 1U] = OPAL_PIN_FREE;
        return result(err);
    }
    uint32_t duty = (uint32_t)(((uint64_t)(1U << bits) * duty_percent) / 100U);
    /* At the maximum hardware resolution, 2^bits is not a valid duty value. */
    if (duty >= (1U << bits)) {
        duty = (1U << bits) - 1U;
    }
    ledc_channel_config_t channel = {
        .gpio_num = pins[pin - 1U],
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = TOOL_PWM_CHANNEL,
        .timer_sel = TOOL_PWM_TIMER,
        .duty = duty,
        .hpoint = 0,
    };
    err = ledc_channel_config(&channel);
    if (err == ESP_OK && (duty_percent == 0U || duty_percent == 100U)) {
        /* Exact DC endpoints rather than a one-tick pulse at 100%. */
        err = ledc_stop(LEDC_LOW_SPEED_MODE, TOOL_PWM_CHANNEL, duty_percent == 100U);
    }
    if (err == ESP_OK) {
        state.owners[pin - 1U] = OPAL_PIN_PWM;
        state.pwm_pin = pin;
        state.pwm_hz = actual_hz;
        state.pwm_requested_hz = hz;
        state.pwm_duty = duty_percent;
    } else {
        make_input(pin);
        state.owners[pin - 1U] = OPAL_PIN_FREE;
    }
    return result(err);
}

esp_err_t opal_tools_pwm_release(void)
{
    return result(stop_pwm());
}

esp_err_t opal_tools_release(unsigned pin)
{
    if (!opal_pin_valid(pin)) {
        return result(ESP_ERR_INVALID_ARG);
    }
#ifdef CONFIG_OPAL_DAP_PROBE
    if (state.owners[pin - 1U] == OPAL_PIN_DAP) return opal_tools_dap_stop();
#endif
    if (state.owners[pin - 1U] == OPAL_PIN_I2C) {
        return result(close_i2c());
    }
    if (state.owners[pin - 1U] == OPAL_PIN_UART) {
        return opal_tools_uart_close();
    }
    if (state.pwm_pin == pin) {
        return opal_tools_pwm_release();
    }
    if (state.owners[pin - 1U] == OPAL_PIN_FREE) {
        return result(ESP_OK);
    }
    esp_err_t err = make_input(pin);
    if (err == ESP_OK) {
        state.owners[pin - 1U] = OPAL_PIN_FREE;
    }
    return result(err);
}

esp_err_t opal_tools_release_all(void)
{
    esp_err_t err = close_i2c();
#ifdef CONFIG_OPAL_DAP_PROBE
    const esp_err_t dap = opal_tools_dap_stop();
    if (err == ESP_OK) err = dap;
#endif
    esp_err_t next = opal_tools_uart_close();
    if (err == ESP_OK) {
        err = next;
    }
    next = stop_pwm();
    if (err == ESP_OK) {
        err = next;
    }
    for (unsigned pin = 1; pin <= OPAL_FREE_PIN_COUNT; ++pin) {
        if (state.owners[pin - 1U] == OPAL_PIN_INPUT || state.owners[pin - 1U] == OPAL_PIN_OUTPUT) {
            next = make_input(pin);
            if (err == ESP_OK) {
                err = next;
            }
            if (next == ESP_OK) {
                state.owners[pin - 1U] = OPAL_PIN_FREE;
            }
        }
    }
    return result(err);
}
