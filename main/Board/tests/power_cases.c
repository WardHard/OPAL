#include "opal_board_power.h"
#include "opal_board_pmic.h"

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)

static uint8_t regs[256];
static uint8_t write_regs[32], write_values[32];
static unsigned writes;
static bool wrong_chip, hold_voltage, ambiguous_enable, block_rollback, bus_fault;

esp_err_t opal_board_pmic_verify(void)
{
    if (bus_fault) return ESP_ERR_TIMEOUT;
    return wrong_chip ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

esp_err_t opal_board_pmic_read(uint8_t reg, uint8_t *value)
{
    if (bus_fault) return ESP_ERR_TIMEOUT;
    *value = regs[reg];
    return ESP_OK;
}

esp_err_t opal_board_pmic_write(uint8_t reg, uint8_t value)
{
    if (writes >= sizeof(write_regs) || (reg != 0x80 && reg != 0x84 && reg != 0x85)) return ESP_FAIL;
    write_regs[writes] = reg;
    write_values[writes++] = value;
    if (reg == 0x84 && (regs[0x80] & 4U)) return ESP_FAIL;
    if (reg == 0x85 && (regs[0x80] & 8U)) return ESP_FAIL;
    if (hold_voltage && reg != 0x80) return ESP_OK;
    regs[reg] = value;
    if (ambiguous_enable && reg == 0x80 && (value & 4U)) {
        ambiguous_enable = false;
        bus_fault = block_rollback;
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

int run_power_cases(void)
{
    opal_board_power_t power;
    regs[0x80] = 0xbf; /* Both external rails on plus unrelated control bits. */
    regs[0x84] = 0xff; /* Reserved selector with bit 7 set. */
    regs[0x85] = 0x80;
    CHECK(opal_board_power_set(3, 3300, true) == ESP_ERR_INVALID_STATE && !writes);
    wrong_chip = true;
    CHECK(opal_board_power_init() == ESP_ERR_NOT_SUPPORTED && !writes);
    CHECK(!opal_board_power_ready());
    wrong_chip = false;
    CHECK(opal_board_power_init() == ESP_OK && opal_board_power_ready());
    CHECK(writes == 1 && write_regs[0] == 0x80 && regs[0x80] == 0xb3);
    CHECK(opal_board_power_get(3, &power) == ESP_OK && !power.enabled && !power.mv);
    CHECK(opal_board_power_set(1, 3300, false) == ESP_ERR_INVALID_ARG);
    CHECK(opal_board_power_set(4, 3300, true) == ESP_ERR_INVALID_ARG && writes == 1);

    CHECK(opal_board_power_set(3, 3300, true) == ESP_OK);
    CHECK(writes == 3 && write_regs[1] == 0x84 && write_values[1] == (0x80U | 105U));
    CHECK(regs[0x80] == 0xb7);
    CHECK(opal_board_power_get(3, &power) == ESP_OK && power.enabled && power.mv == 3300);
    CHECK(opal_board_power_set(3, 3300, true) == ESP_OK && writes == 3);
    CHECK(opal_board_power_set(4, 1500, true) == ESP_OK);
    CHECK(regs[0x85] == (0x80U | 85U) && regs[0x80] == 0xbf);
    CHECK(opal_board_power_get(4, &power) == ESP_OK && power.enabled && power.mv == 1500);

    CHECK(opal_board_power_set(3, 1800, true) == ESP_OK);
    CHECK(writes == 8 && write_values[5] == 0xbb && write_regs[6] == 0x84 && write_values[7] == 0xbf);
    CHECK(regs[0x84] == (0x80U | 90U));
    CHECK(opal_board_power_get(3, &power) == ESP_OK && power.enabled && power.mv == 1800);
    hold_voltage = true;
    CHECK(opal_board_power_set(3, 2500, true) == ESP_ERR_INVALID_RESPONSE);
    CHECK(regs[0x80] == 0xbb && opal_board_power_ready());
    hold_voltage = false;

    ambiguous_enable = true;
    CHECK(opal_board_power_set(3, 3000, true) == ESP_ERR_TIMEOUT);
    CHECK(regs[0x80] == 0xbb && opal_board_power_ready());
    ambiguous_enable = true;
    block_rollback = true;
    CHECK(opal_board_power_set(3, 1200, true) == ESP_ERR_TIMEOUT);
    CHECK(regs[0x80] == 0xbf && !opal_board_power_ready());
    CHECK(opal_board_power_set(4, 1000, true) == ESP_ERR_INVALID_STATE);
    bus_fault = false;
    CHECK(opal_board_power_disable_all() == ESP_OK && opal_board_power_ready());
    CHECK(regs[0x80] == 0xb3);
    CHECK(opal_board_power_get(3, &power) == ESP_OK && !power.enabled && power.mv == 1200);
    CHECK(opal_board_power_set(4, 1800, true) == ESP_OK);
    CHECK(opal_board_power_set(4, 123, false) == ESP_OK);
    CHECK(opal_board_power_get(4, &power) == ESP_OK && !power.enabled && power.mv == 1800);
    CHECK(opal_board_power_mv_valid(4, 800) && !opal_board_power_mv_valid(4, 1560));
    return 0;
}
