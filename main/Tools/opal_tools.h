#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"
#include "opal_pin_policy.h"
#include "opal_uart.h"

#define OPAL_PWM_FREQ_MIN 10U
#define OPAL_PWM_FREQ_MAX 100000U

typedef struct {
    uint8_t owners[OPAL_FREE_PIN_COUNT];
    uint8_t levels[OPAL_FREE_PIN_COUNT];
    bool card_present; /* GPIO46 reporting only. */
    bool tf_in_use; /* Shared pads are owned by manually started SDMMC. */
    uint8_t i2c_sda;
    uint8_t i2c_scl;
    uint32_t i2c_hz;
    bool i2c_faulted; /* Driver teardown failed: pads floated, handles retained for retry. */
    bool scanning;
    uint8_t scan_next;
    uint8_t found[16]; /* 7-bit address bitmap; found[address / 8] & (1 << (address % 8)). */
    uint8_t found_count;
    uint8_t pwm_pin;
    uint32_t pwm_hz, pwm_requested_hz;
    uint8_t pwm_duty;
    esp_err_t last_error;
} opal_tools_status_t;

/* Single application-task owner. Poll probes at most one I2C address.
 * Card detection is diagnostic only; use set_tf_in_use for explicit SDMMC ownership.
 */
void opal_tools_init(bool card_present);
void opal_tools_poll(bool card_present);
esp_err_t opal_tools_set_tf_in_use(bool in_use);
void opal_tools_get_status(opal_tools_status_t *status);
int opal_tools_gpio_number(unsigned pin);

esp_err_t opal_tools_i2c_open(unsigned sda, unsigned scl, uint32_t hz);
esp_err_t opal_tools_i2c_scan_start(void);
void opal_tools_i2c_scan_cancel(void);
esp_err_t opal_tools_i2c_read(uint8_t address, uint8_t reg, uint8_t *value);
esp_err_t opal_tools_i2c_write(uint8_t address, uint8_t reg, uint8_t value);
/* UART1 uses FREE1 (TX) and FREE2 (RX), 3.3 V TTL, 8N1. */
esp_err_t opal_tools_uart_open(uint32_t baud);
esp_err_t opal_tools_uart_close(void);
esp_err_t opal_tools_uart_send(const uint8_t *data, size_t length);
bool opal_tools_uart_snapshot(opal_uart_status_t *out);
#ifdef CONFIG_OPAL_DAP_PROBE
esp_err_t opal_tools_dap_arm(void);
esp_err_t opal_tools_dap_stop(void);
const char *opal_tools_dap_status(void);
#endif
esp_err_t opal_tools_gpio_input(unsigned pin);
esp_err_t opal_tools_gpio_output(unsigned pin, bool high);
esp_err_t opal_tools_gpio_toggle(unsigned pin);
/* 10..100000Hz, 0..100 percent; TIMER_1 / CHANNEL_1, APB clock. */
esp_err_t opal_tools_pwm(unsigned pin, uint32_t hz, unsigned duty_percent);
/* Releases only the current PWM output, independent of the UI draft pin. */
esp_err_t opal_tools_pwm_release(void);
/* Releasing either I2C or UART pin closes its complete bus. */
esp_err_t opal_tools_release(unsigned pin);
esp_err_t opal_tools_release_all(void);
