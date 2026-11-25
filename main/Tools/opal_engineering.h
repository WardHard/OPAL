#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    OPAL_ENG_FREQ, OPAL_ENG_VOLT, OPAL_ENG_RES, OPAL_ENG_UNIT_COUNT
} opal_eng_unit_t;

typedef enum {
    OPAL_ENG_OHM_U, OPAL_ENG_OHM_I, OPAL_ENG_OHM_R
} opal_eng_ohm_t;

typedef enum {
    OPAL_ENG_EDIT_NONE, OPAL_ENG_EDIT_UNITS, OPAL_ENG_EDIT_BASES,
    OPAL_ENG_EDIT_VOLTAGE, OPAL_ENG_EDIT_CURRENT, OPAL_ENG_EDIT_RESISTANCE,
} opal_eng_edit_t;

typedef struct {
    uint64_t unit_milli[OPAL_ENG_UNIT_COUNT];  /* Thousandths of kHz, mV or Ω. */
    uint32_t binary_value;
    uint32_t mv, ua, milliohm;
    uint8_t unit, reversed_units, radix, selected_band, bands[4], ohm, pin_tab;
    opal_eng_edit_t editing;
    bool initialized, invalid_entry, choosing_band;
    char input[33];
} opal_engineering_view_t;

void opal_eng_init(opal_engineering_view_t *state);
bool opal_eng_parse_unit(const char *text, bool smaller, uint64_t *out);
void opal_eng_format_unit(uint64_t value, bool smaller, char *out, size_t size);
bool opal_eng_parse_milli(const char *text, uint32_t *out);
bool opal_eng_parse_base(const char *text, unsigned base, uint32_t *out);
void opal_eng_format_milli(uint64_t value, char *out, size_t size);
void opal_eng_format_base(uint32_t value, unsigned base, char out[33]);
bool opal_eng_resistor(const uint8_t band[4], uint64_t *centiohm, uint16_t *tolerance_bp);
bool opal_eng_color_allowed(unsigned band, unsigned color);
bool opal_eng_solve_ohm(opal_eng_ohm_t mode, uint32_t mv, uint32_t ua, uint32_t milliohm,
                        uint64_t *result);
