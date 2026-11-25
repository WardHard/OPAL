#include "opal_engineering.h"

#include <stdio.h>

static uint64_t divide_nearest(uint64_t numerator, uint32_t denominator)
{
    return numerator / denominator + (numerator % denominator >= (denominator + 1ULL) / 2);
}

void opal_eng_init(opal_engineering_view_t *state)
{
    *state = (opal_engineering_view_t){
        .unit_milli = {1500000, 330000, 4700000},
        .binary_value = 255,
        .mv = 5000, .ua = 10000, .milliohm = 500000,
        .radix = 10, .bands = {1, 0, 2, 10}, .ohm = OPAL_ENG_OHM_I,
        .initialized = true,
    };
}

static int digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool append_digit(uint32_t *value, unsigned radix, unsigned n)
{
    if (*value > (UINT32_MAX - n) / radix) return false;
    *value = *value * radix + n;
    return true;
}

static bool parse_decimal(const char *text, unsigned places, uint64_t max, uint64_t *out)
{
    uint64_t amount = 0;
    const uint64_t max_prefix = max / 10;
    const int last_digit = max % 10;
    unsigned decimals = 0;
    bool after_point = false, have_digit = false;
    for (; *text; ++text) {
        if (*text == '.' && !after_point) {
            after_point = true;
            continue;
        }
        int n = digit(*text);
        if (n < 0 || n > 9 || (after_point && decimals == places) || amount > max_prefix ||
            (amount == max_prefix && n > last_digit)) return false;
        amount = amount * 10 + n;
        have_digit = true;
        decimals += after_point;
    }
    if (!have_digit) return false;
    while (decimals++ < places) {
        if (amount > max_prefix) return false;
        amount *= 10;
    }
    *out = amount;
    return true;
}

bool opal_eng_parse_milli(const char *text, uint32_t *out)
{
    uint64_t value;
    if (!parse_decimal(text, 3, UINT32_MAX, &value)) return false;
    *out = value;
    return true;
}

bool opal_eng_parse_unit(const char *text, bool smaller, uint64_t *out)
{
    return parse_decimal(text, smaller ? 3 : 6, (uint64_t)UINT32_MAX * 1000, out);
}

bool opal_eng_parse_base(const char *text, unsigned base, uint32_t *out)
{
    if ((base != 2 && base != 10 && base != 16) || !*text) return false;
    uint32_t value = 0;
    for (; *text; ++text) {
        const int n = digit(*text);
        if (n < 0 || (unsigned)n >= base || !append_digit(&value, base, n)) return false;
    }
    *out = value;
    return true;
}

static void format_decimal(uint64_t value, unsigned scale, int places, char *out, size_t size)
{
    unsigned rem = value % scale;
    const unsigned long long whole = value / scale;
    if (!rem) snprintf(out, size, "%llu", whole);
    else {
        while (rem % 10 == 0) {
            rem /= 10;
            --places;
        }
        snprintf(out, size, "%llu.%0*u", whole, places, rem);
    }
}

void opal_eng_format_milli(uint64_t value, char *out, size_t size)
{
    format_decimal(value, 1000, 3, out, size);
}

void opal_eng_format_unit(uint64_t value, bool smaller, char *out, size_t size)
{
    if (smaller) opal_eng_format_milli(value, out, size);
    else format_decimal(value, 1000000, 6, out, size);
}

void opal_eng_format_base(uint32_t value, unsigned base, char out[33])
{
    static const char digits[] = "0123456789ABCDEF";
    if (base != 2 && base != 10 && base != 16) {
        out[0] = '\0';
        return;
    }
    char reversed[32];
    unsigned len = 0;
    do {
        reversed[len++] = digits[value % base];
        value /= base;
    } while (value);
    for (unsigned i = 0; i < len; ++i) out[i] = reversed[len - i - 1];
    out[len] = '\0';
}

static const uint16_t tolerance[] = {0, 100, 200, 0, 0, 50, 25, 10, 5, 0, 500, 1000};

bool opal_eng_color_allowed(unsigned band, unsigned color)
{
    if (color >= sizeof(tolerance) / sizeof(tolerance[0])) return false;
    switch (band) {
    case 0: return color > 0 && color < 10;
    case 1: return color < 10;
    case 2: return true;
    case 3: return tolerance[color] != 0;
    default: return false;
    }
}

bool opal_eng_resistor(const uint8_t band[4], uint64_t *centiohm, uint16_t *tolerance_bp)
{
    for (unsigned i = 0; i < 4; ++i) {
        if (!opal_eng_color_allowed(i, band[i])) return false;
    }
    const unsigned multiplier = band[2] < 10 ? band[2] + 2U : 11U - band[2];
    uint64_t value = band[0] * 10U + band[1];
    for (unsigned i = 0; i < multiplier; ++i) value *= 10;
    *centiohm = value;
    *tolerance_bp = tolerance[band[3]];
    return true;
}

bool opal_eng_solve_ohm(opal_eng_ohm_t mode, uint32_t mv, uint32_t ua, uint32_t milliohm,
                        uint64_t *result)
{
    switch (mode) {
    case OPAL_ENG_OHM_U:
        *result = divide_nearest((uint64_t)ua * milliohm, 1000000);
        return true;
    case OPAL_ENG_OHM_I:
        if (!milliohm) return false;
        *result = divide_nearest((uint64_t)mv * 1000000, milliohm);
        return true;
    case OPAL_ENG_OHM_R:
        if (!ua) return false;
        *result = divide_nearest((uint64_t)mv * 1000000, ua);
        return true;
    }
    return false;
}
