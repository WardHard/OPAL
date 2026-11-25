#include "opal_board_power.h"

#include <stddef.h>
#include "esp_log.h"
#include "opal_board_pmic.h"

#define AXP_DCDC_ENABLE_REG 0x80U
#define AXP_DCDC3_VOLTAGE_REG 0x84U
#define AXP_DCDC4_VOLTAGE_REG 0x85U
#define AXP_DCDC3_ENABLE (1U << 2U)
#define AXP_DCDC4_ENABLE (1U << 3U)
#define AXP_DCDC_VOLTAGE_MASK 0x7FU

static const char *const TAG = "opal_power";
static bool ready;

static esp_err_t read_modify_verify(uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t before;
    esp_err_t err = opal_board_pmic_read(reg, &before);
    if (err != ESP_OK || (before & mask) == value) return err;

    err = opal_board_pmic_write(reg, (before & ~mask) | value);
    uint8_t after;
    if (err == ESP_OK) err = opal_board_pmic_read(reg, &after);
    if (err != ESP_OK) return err;
    return (after & mask) == value ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static uint8_t channel_mask(unsigned channel)
{
    switch (channel) {
    case OPAL_BOARD_POWER_DCDC3: return AXP_DCDC3_ENABLE;
    case OPAL_BOARD_POWER_DCDC4: return AXP_DCDC4_ENABLE;
    default: return 0;
    }
}

static uint8_t voltage_register(unsigned channel)
{
    return channel == OPAL_BOARD_POWER_DCDC3 ? AXP_DCDC3_VOLTAGE_REG : AXP_DCDC4_VOLTAGE_REG;
}

bool opal_board_power_mv_valid(unsigned channel, uint16_t mv)
{
    if (channel == OPAL_BOARD_POWER_DCDC3)
        return mv == 1200U || mv == 1800U || mv == 2500U || mv == 3000U || mv == 3300U;
    if (channel == OPAL_BOARD_POWER_DCDC4)
        return mv == 800U || mv == 1000U || mv == 1200U || mv == 1500U || mv == 1800U;
    return false;
}

static uint8_t voltage_code(unsigned channel, uint16_t mv)
{
    /* Only validated presets reach this helper. */
    if (mv <= 1200U) return (uint8_t)((mv - 500U) / 10U);
    if (channel == OPAL_BOARD_POWER_DCDC3 && mv >= 1600U) return (uint8_t)(88U + (mv - 1600U) / 100U);
    return (uint8_t)(71U + (mv - 1220U) / 20U);
}

static uint16_t voltage_mv(unsigned channel, uint8_t code)
{
    if (code <= 70U) return 500U + 10U * code;
    if (channel == OPAL_BOARD_POWER_DCDC3) {
        if (code <= 87U) return 1220U + 20U * (code - 71U);
        if (code <= 106U) return 1600U + 100U * (code - 88U);
    } else if (code <= 102U) {
        return 1220U + 20U * (code - 71U);
    }
    return 0;
}

esp_err_t opal_board_power_disable_all(void)
{
    esp_err_t err = opal_board_pmic_verify();
    if (err == ESP_OK) err = read_modify_verify(AXP_DCDC_ENABLE_REG, AXP_DCDC3_ENABLE | AXP_DCDC4_ENABLE, 0);
    ready = err == ESP_OK;
    if (ready) ESP_LOGI(TAG, "DCDC3 and DCDC4 disabled, verified");
    else ESP_LOGE(TAG, "DCDC3 and DCDC4 disable not verified: %s", esp_err_to_name(err));
    return err;
}

esp_err_t opal_board_power_init(void)
{
    return opal_board_power_disable_all();
}

bool opal_board_power_ready(void)
{
    return ready;
}

static esp_err_t read_channel(unsigned channel, uint8_t mask, opal_board_power_t *out)
{
    uint8_t control, voltage;
    esp_err_t err = opal_board_pmic_read(AXP_DCDC_ENABLE_REG, &control);
    if (err == ESP_OK) err = opal_board_pmic_read(voltage_register(channel), &voltage);
    if (err == ESP_OK) {
        out->enabled = (control & mask) != 0;
        out->mv = voltage_mv(channel, voltage & AXP_DCDC_VOLTAGE_MASK);
    }
    return err;
}

esp_err_t opal_board_power_get(unsigned channel, opal_board_power_t *out)
{
    const uint8_t mask = channel_mask(channel);
    if (!mask || !out) return ESP_ERR_INVALID_ARG;
    const esp_err_t err = opal_board_pmic_verify();
    return err == ESP_OK ? read_channel(channel, mask, out) : err;
}

esp_err_t opal_board_power_set(unsigned channel, uint16_t mv, bool enabled)
{
    const uint8_t mask = channel_mask(channel);
    if (!mask || (enabled && !opal_board_power_mv_valid(channel, mv))) return ESP_ERR_INVALID_ARG;
    if (enabled && !ready) return ESP_ERR_INVALID_STATE;

    opal_board_power_t current;
    esp_err_t err = opal_board_pmic_verify();
    if (err == ESP_OK && enabled) err = read_channel(channel, mask, &current);
    if (err == ESP_OK && enabled && current.enabled && current.mv == mv) {
        ESP_LOGI(TAG, "DCDC%u already enabled at %u mV, verified", channel, (unsigned)mv);
        return ESP_OK;
    }

    /* Program the setpoint with the output positively verified off. */
    if (err == ESP_OK) err = read_modify_verify(AXP_DCDC_ENABLE_REG, mask, 0);
    if (err == ESP_OK && enabled) {
        err = read_modify_verify(voltage_register(channel), AXP_DCDC_VOLTAGE_MASK, voltage_code(channel, mv));
        if (err == ESP_OK) err = read_modify_verify(AXP_DCDC_ENABLE_REG, mask, mask);
    }
    if (err == ESP_OK) {
        if (enabled) ESP_LOGI(TAG, "DCDC%u enabled at %u mV, verified", channel, (unsigned)mv);
        else ESP_LOGI(TAG, "DCDC%u disabled, verified", channel);
        return ESP_OK;
    }

    esp_err_t rollback = opal_board_pmic_verify();
    if (rollback == ESP_OK) rollback = read_modify_verify(AXP_DCDC_ENABLE_REG, mask, 0);
    if (rollback != ESP_OK) ready = false;
    ESP_LOGE(TAG, "DCDC%u operation failed: %s; disable verification: %s",
             channel, esp_err_to_name(err), esp_err_to_name(rollback));
    return err;
}
