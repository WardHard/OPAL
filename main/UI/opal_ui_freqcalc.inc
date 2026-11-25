/* Kept alongside the decimal rate editor to share its keypad layout. */
typedef struct {
    uint64_t n, d;
} freqcalc_ratio_t;

enum { FREQCALC_DIGITS = 9, FREQCALC_PLACES = 6 };
static const uint32_t freqcalc_units[] = {1, 1000, 1000000};
static const char *const freqcalc_freq_labels[] = {"Hz", "kHz", "MHz"};
static const char *const freqcalc_time_labels[] = {"s", "ms", "us"};

static freqcalc_ratio_t freqcalc_hz(const opal_ui_model_t *m)
{
    if (!m->freqcalc_hz_d) return (freqcalc_ratio_t){1000, 1};
    return (freqcalc_ratio_t){m->freqcalc_hz_n, m->freqcalc_hz_d};
}

static freqcalc_ratio_t freqcalc_unit_value(freqcalc_ratio_t hz, bool period, unsigned unit)
{
    const uint32_t scale = freqcalc_units[unit];
    return period ? (freqcalc_ratio_t){hz.d * scale, hz.n} :
                    (freqcalc_ratio_t){hz.n, hz.d * scale};
}

static bool freqcalc_parse(const char *s, bool period, unsigned unit, freqcalc_ratio_t *hz)
{
    uint32_t mantissa = 0;
    uint32_t denominator = 1;
    unsigned digits = 0, places = 0;
    bool point = false;
    for (; *s; ++s) {
        if (*s == '.') {
            if (point) return false;
            point = true;
            continue;
        }
        if (*s < '0' || *s > '9' || ++digits > FREQCALC_DIGITS) return false;
        mantissa = mantissa * 10U + (unsigned)(*s - '0');
        if (point) {
            if (++places > FREQCALC_PLACES) return false;
            denominator *= 10U;
        }
    }
    if (!mantissa) return false;
    const uint32_t unit_scale = freqcalc_units[unit];
    *hz = period ? (freqcalc_ratio_t){(uint64_t)denominator * unit_scale, mantissa} :
                   (freqcalc_ratio_t){(uint64_t)mantissa * unit_scale, denominator};
    return true;
}

static void freqcalc_decimal(char *out, size_t len, freqcalc_ratio_t v, unsigned places, bool scientific)
{
    int exponent = 0;
    if (scientific) {
        while (v.n / v.d >= 10U) {
            v.d *= 10U;
            ++exponent;
        }
        while (v.n < v.d) {
            v.n *= 10U;
            --exponent;
        }
    }
    uint64_t whole = v.n / v.d;
    uint64_t remainder = v.n % v.d;
    unsigned fractional = 0;
    for (unsigned i = 0; i < places; ++i) {
        remainder *= 10U;
        fractional = fractional * 10U + (unsigned)(remainder / v.d);
        remainder %= v.d;
    }
    if (remainder >= (v.d + 1U) / 2U) ++fractional;
    unsigned divisor = 1;
    for (unsigned i = 0; i < places; ++i) divisor *= 10U;
    if (fractional >= divisor) {
        fractional = 0;
        ++whole;
    }
    if (scientific && whole == 10U) {
        whole = 1;
        ++exponent;
    }
    while (places && fractional % 10U == 0U) {
        fractional /= 10U;
        --places;
    }
    int count;
    if (places)
        count = snprintf(out, len, "%llu.%0*u", (unsigned long long)whole, (int)places, fractional);
    else count = snprintf(out, len, "%llu", (unsigned long long)whole);
    if (scientific && count >= 0 && (size_t)count < len)
        snprintf(out + count, len - (size_t)count, "e%d", exponent);
}

static void freqcalc_output(char *out, size_t len, freqcalc_ratio_t v)
{
    /* Typed mantissas have at most nine digits and units scale by at most 10^6. */
    if (v.n / v.d >= 1000000U || v.n <= (v.d - 1U) / 1000000U) {
        freqcalc_decimal(out, len, v, 3, true);
        return;
    }
    unsigned places = FREQCALC_PLACES;
    for (uint64_t whole = v.n / v.d; whole; whole /= 10U) --places;
    freqcalc_decimal(out, len, v, places, false);
}

enum { FREQCALC_MODE_Y = 97, FREQCALC_UNIT_Y = 151, FREQCALC_INPUT_Y = 204 };
static const char *const freqcalc_keys[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", ".", "0", "删除"};

static unsigned freqcalc_input_unit(const opal_ui_model_t *m)
{
    return m->freqcalc_period ? m->freqcalc_time_unit : m->freqcalc_freq_unit;
}

static void freqcalc_page(canvas_t *c, const opal_ui_model_t *m)
{
    const unsigned selected = freqcalc_input_unit(m);
    const char *const *units = m->freqcalc_period ? freqcalc_time_labels : freqcalc_freq_labels;
    const freqcalc_ratio_t hz = freqcalc_hz(m);
    if (m->page == OPAL_UI_FREQCALC_EDIT) {
        head(c, m, m->freqcalc_period ? "输入周期" : "输入频率");
        const char *draft = m->freqcalc_entry;
        freqcalc_ratio_t parsed;
        const bool valid = freqcalc_parse(draft, m->freqcalc_period, selected, &parsed);
        roundrect(c, 24, 103, 412, 73, 22, 22, SURFACE);
        number(c, 230, 106, *draft ? draft : "--", 44, valid ? BLUE : SOFT);
        center(c, 230, 154, units[selected], 17, SOFT);
        for (int i = 0; i < 12; ++i)
            capsule(c, RATE_KEY_X + i % 3 * RATE_KEY_DX, RATE_KEY_Y + i / 3 * RATE_KEY_DY,
                    RATE_KEY_W, RATE_KEY_H, freqcalc_keys[i], NULL,
                    i == 9 || i == 11 ? HIGHER : SURFACE, WHITE);
        edge(c, "换算", valid ? BLUE : HIGHER, valid ? BLUE_TEXT : MUTED);
        return;
    }

    head(c, m, "频率换算");
    choice(c, 24, FREQCALC_MODE_Y, 201, 44, "频率", NULL, !m->freqcalc_period, true);
    choice(c, 235, FREQCALC_MODE_Y, 201, 44, "周期", NULL, m->freqcalc_period, true);
    for (int i = 0; i < 3; ++i)
        choice(c, 24 + 140 * i, FREQCALC_UNIT_Y, 132, 44, units[i], NULL, (unsigned)i == selected, true);

    char value[30], field[40];
    freqcalc_output(value, sizeof(value), freqcalc_unit_value(hz, m->freqcalc_period, selected));
    snprintf(field, sizeof(field), "%s %s", value, units[selected]);
    roundrect(c, 24, FREQCALC_INPUT_Y, 412, 68, 22, 22, BLUE_LOW);
    number(c, 221, FREQCALC_INPUT_Y + 12, field, 33, BLUE);
    icon(c, 403, FREQCALC_INPUT_Y + 34, ICON_NEXT, SOFT, BLUE_LOW);

    for (unsigned i = 0; i < 6; ++i) {
        const unsigned j = i % 3;
        const bool period = i >= 3;
        const int x = 24 + 140 * (int)j, y = 283 + (period ? 77 : 0);
        roundrect(c, x, y, 132, 66, 19, 19, SURFACE);
        center(c, x + 66, y + 8, period ? freqcalc_time_labels[j] : freqcalc_freq_labels[j], 14, SOFT);
        freqcalc_output(value, sizeof(value), freqcalc_unit_value(hz, period, j));
        int size = 24;
        while (size > 14 && text_width(&font_numeric, value, size) > 118) --size;
        number(c, x + 66, y + 27, value, size, BLUE);
    }
}

static bool freqcalc_hit(int x, int y, int left, int top, int w, int h)
{
    return x >= left && x < left + w && y >= top && y < top + h;
}

static void freqcalc_begin(opal_ui_model_t *m)
{
    const freqcalc_ratio_t v = freqcalc_unit_value(freqcalc_hz(m), m->freqcalc_period, freqcalc_input_unit(m));
    const uint64_t whole = v.n / v.d;
    m->freqcalc_entry[0] = '\0';
    if (whole < 1000000000U && v.n > (v.d - 1U) / 1000000U) {
        unsigned digits = 1;
        for (uint64_t n = whole; n >= 10U; n /= 10U) ++digits;
        const unsigned places = min(FREQCALC_PLACES, FREQCALC_DIGITS - digits);
        char fixed[24];
        freqcalc_decimal(fixed, sizeof(fixed), v, places, false);
        freqcalc_ratio_t checked;
        if (strlen(fixed) < sizeof(m->freqcalc_entry) &&
            freqcalc_parse(fixed, m->freqcalc_period, freqcalc_input_unit(m), &checked))
            memcpy(m->freqcalc_entry, fixed, strlen(fixed) + 1U);
    }
    m->freqcalc_replace = true;
    m->page = OPAL_UI_FREQCALC_EDIT;
}

static opal_ui_action_t freqcalc_touch(opal_ui_model_t *m, int x, int y)
{
    if (m->page == OPAL_UI_FREQCALC) {
        if (freqcalc_hit(x, y, 24, FREQCALC_MODE_Y, 201, 44)) m->freqcalc_period = false;
        else if (freqcalc_hit(x, y, 235, FREQCALC_MODE_Y, 201, 44)) m->freqcalc_period = true;
        else if (freqcalc_hit(x, y, 24, FREQCALC_INPUT_Y, 412, 68)) freqcalc_begin(m);
        else {
            unsigned i = 0;
            while (i < 3U && !freqcalc_hit(x, y, 24 + 140 * (int)i, FREQCALC_UNIT_Y, 132, 44)) ++i;
            if (i == 3U) return OPAL_UI_NONE;
            if (m->freqcalc_period) m->freqcalc_time_unit = (uint8_t)i;
            else m->freqcalc_freq_unit = (uint8_t)i;
        }
        return OPAL_UI_NAV;
    }

    for (int i = 0; i < 12; ++i) {
        if (!freqcalc_hit(x, y, RATE_KEY_X + i % 3 * RATE_KEY_DX, RATE_KEY_Y + i / 3 * RATE_KEY_DY,
                          RATE_KEY_W, RATE_KEY_H)) continue;
        char *s = m->freqcalc_entry;
        size_t n = strlen(s);
        if (i == 11) {
            if (n) s[n - 1U] = '\0';
        } else {
            if (m->freqcalc_replace) s[n = 0] = '\0';
            const char *decimal = s;
            while (*decimal && *decimal != '.') ++decimal;
            const bool has_point = *decimal == '.';
            if ((i == 9 && has_point) || n >= sizeof(m->freqcalc_entry) - 1U) return OPAL_UI_NONE;
            if (i != 9 && (n - has_point >= FREQCALC_DIGITS ||
                           (has_point && n - (size_t)(decimal - s) - 1U >= FREQCALC_PLACES))) return OPAL_UI_NONE;
            if (i == 9 && !n) s[n++] = '0';
            s[n++] = *freqcalc_keys[i];
            s[n] = '\0';
        }
        m->freqcalc_replace = false;
        return OPAL_UI_NAV;
    }
    if (freqcalc_hit(x, y, 24, 377, 412, 64)) {
        freqcalc_ratio_t hz;
        if (!freqcalc_parse(m->freqcalc_entry, m->freqcalc_period, freqcalc_input_unit(m), &hz))
            return OPAL_UI_NONE;
        if (!m->freqcalc_replace) {
            m->freqcalc_hz_n = hz.n;
            m->freqcalc_hz_d = hz.d;
        }
        m->page = OPAL_UI_FREQCALC;
        return OPAL_UI_NAV;
    }
    return OPAL_UI_NONE;
}
