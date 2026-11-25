/* Engineering tools share the firmware's color, keypad and navigation language.
 * Include after nav() and the common point, capsule and text helpers. */

enum {
    ENG_X = 24, ENG_WIDTH = 412, ENG_MID = 230,
    ENG_TAB_Y = 99, ENG_TAB_H = 46, ENG_CTRL_Y = 387, ENG_CTRL_H = 52,
    ENG_KEYS_Y = 186, ENG_KEY_STEP = 45, ENG_KEY_H = 41,
};

typedef struct { const char *title; opal_ui_page_t page; icon_t icon; } eng_app_item_t;

static const eng_app_item_t engineering_apps[] = {
    {"引脚速查", OPAL_UI_PIN_GUIDE, ICON_PIN}, {"单位换算", OPAL_UI_UNITS, ICON_COUNT},
    {"进制转换", OPAL_UI_BASES, ICON_TERMINAL}, {"电阻色环", OPAL_UI_RESISTOR, ICON_LAB},
    {"欧姆定律", OPAL_UI_OHM, ICON_BOLT}, {"频率换算", OPAL_UI_FREQCALC, ICON_WAVE},
};

static const char *const eng_unit_tabs[] = {"频率", "电压", "电阻"};
static const char *const eng_unit_names[][2] = {
    {"MHz", "kHz"}, {"V", "mV"}, {"kΩ", "Ω"}
};
static const char *const eng_radix_tabs[] = {"十进制", "十六进制", "二进制"};
static const unsigned eng_radices[] = {10, 16, 2};
static const char *const eng_ohm_tabs[] = {"求电压", "求电流", "求电阻"};
static const char *const eng_electrical_names[] = {"电压 U", "电流 I", "电阻 R"};
static const char *const eng_electrical_units[] = {"V", "mA", "Ω"};
static const char *const eng_electrical_formulas[] = {"U = I × R", "I = U ÷ R", "R = U ÷ I"};
static const char *const eng_pin_tabs[] = {"外部", "UART", "TF 卡", "板载"};

static const char *const eng_band_labels[] = {"首位", "第二位", "倍率", "误差"};
static const char *const eng_color_labels[] = {
    "黑", "棕", "红", "橙", "黄", "绿", "蓝", "紫", "灰", "白", "金", "银",
};
static const uint16_t eng_colors[] = {
    WIRE565(20, 23, 30), WIRE565(138, 76, 54), WIRE565(203, 83, 77), WIRE565(241, 147, 76),
    WIRE565(235, 198, 91), WIRE565(94, 156, 106), WIRE565(84, 126, 204), WIRE565(128, 86, 174),
    WIRE565(130, 136, 145), WIRE565(235, 239, 244), WIRE565(198, 166, 81), WIRE565(187, 201, 213),
};

static void eng_tabs(canvas_t *c, const char *const labels[], unsigned count, unsigned selected)
{
    const int step = (ENG_WIDTH + 7) / count;
    for (unsigned i = 0; i < count; ++i)
        capsule(c, ENG_X + i * step, ENG_TAB_Y, step - 7, ENG_TAB_H,
                labels[i], NULL, i == selected ? BLUE : TONAL, i == selected ? BLUE_TEXT : BLUE);
}

static int eng_pick_tab(point_t p, unsigned count)
{
    const int step = (ENG_WIDTH + 7) / count;
    for (unsigned i = 0; i < count; ++i) {
        if (hit(p, ENG_X + i * step, ENG_TAB_Y, step - 7, ENG_TAB_H)) return (int)i;
    }
    return -1;
}

static void eng_control(canvas_t *c, const char *label, bool active)
{
    capsule(c, ENG_X, ENG_CTRL_Y, ENG_WIDTH, ENG_CTRL_H, label, NULL,
            active ? BLUE : TONAL, active ? BLUE_TEXT : BLUE);
}

static void eng_number(canvas_t *c, const char *value, int x, int y, int width,
                       int size, uint16_t color)
{
    while (size > 11 && text_width(&font_numeric, value, size) > width) --size;
    number(c, x, y, value, size, color);
}

static void eng_value_text(canvas_t *c, int x, int y, int width, const char *label,
                           const char *value, const char *unit, bool primary, bool edit)
{
    roundrect(c, x, y, width, 88, 20, 20, primary ? BLUE_LOW : SURFACE);
    text(c, x + 18, y + 10, label, 15, SOFT);
    if (edit) icon(c, x + width - 23, y + 20, ICON_NEXT, BLUE, SURFACE);
    eng_number(c, value, x + (width - 47) / 2 + 4, y + 31, width - 60, 33, primary ? BLUE : WHITE);
    center(c, x + width - 35, y + 42, unit, 16, primary ? BLUE : SOFT);
}

static void eng_value(canvas_t *c, int x, int y, int width, const char *label,
                      uint64_t amount, const char *unit, bool primary, bool edit)
{
    char value[25];
    opal_eng_format_milli(amount, value, sizeof(value));
    eng_value_text(c, x, y, width, label, value, unit, primary, edit);
}

static const char *eng_pin_owner(const opal_ui_model_t *m, unsigned index)
{
    if (opal_pin_blocked(index + 1, m->tf_enabled)) return "TF";
    switch (m->pin_owner[index]) {
    case OPAL_PIN_INPUT: return m->pin_level[index] ? "GPIO 输入 · 1" : "GPIO 输入 · 0";
    case OPAL_PIN_OUTPUT: return m->pin_level[index] ? "GPIO 输出 · 1" : "GPIO 输出 · 0";
    case OPAL_PIN_I2C: return "I²C";
    case OPAL_PIN_PWM: return "PWM";
    case OPAL_PIN_UART: return "UART";
    case OPAL_PIN_DAP: return "DAP";
    default: return "空闲";
    }
}

static void eng_external_pins(canvas_t *c, const opal_ui_model_t *m)
{
    for (unsigned i = 0; i < OPAL_FREE_PIN_COUNT; ++i) {
        const int x = ENG_X + (i % 2) * 211;
        const int y = 156 + (i / 2) * 68;
        const bool busy = m->pin_owner[i] != OPAL_PIN_FREE || opal_pin_blocked(i + 1, m->tf_enabled);
        char id[12], gpio[12];
        snprintf(id, sizeof(id), "FREE%u", i + 1);
        snprintf(gpio, sizeof(gpio), "GPIO%d", opal_tools_gpio_number(i + 1));
        roundrect(c, x, y, 201, 61, 16, 16, SURFACE);
        text(c, x + 15, y + 7, id, 19, WHITE);
        text(c, x + 186 - text_width(&font_ui, gpio, 16), y + 9, gpio, 16, SOFT);
        text(c, x + 15, y + 34, eng_pin_owner(m, i), 17, busy ? BLUE : SOFT);
    }
}

static void eng_pin_data(canvas_t *c, const opal_ui_model_t *m, unsigned tab)
{
    if (tab == 0) {
        eng_external_pins(c, m);
    } else if (tab == 1) {
        const ui_row_t items[] = {
            {"UART1 TX / RX", "FREE1 GPIO42 / FREE2 GPIO41", ICON_TERMINAL},
            {"SWCLK / SWDIO", "FREE3 GPIO40 / FREE4 GPIO39", ICON_PIN},
            {"接口电平", "3.3 V", ICON_BOLT},
        };
        rows(c, 156, 68, items, 3, false);
    } else if (tab == 2) {
        const ui_row_t items[] = {
            {"FREE6 / FREE7", "GPIO17 CMD / GPIO16 CLK", ICON_CARD},
            {"FREE8", "GPIO15 DATA0", ICON_CARD},
            {"TF 插卡检测", "GPIO46", ICON_INFO},
        };
        rows(c, 156, 68, items, 3, false);
        center(c, ENG_MID, 382, m->tf_enabled ? "TF 卡通讯已开启" : "TF 卡通讯关闭", 18, SOFT);
    } else {
        const ui_row_t items[] = {
            {"板载 I²C", "GPIO1 SDA / GPIO2 SCL", ICON_SCAN},
            {"触摸控制器", "GPIO3 RST / GPIO4 IRQ", ICON_SCAN},
            {"BMI270 / RTC", "GPIO14 IMU / GPIO45 RTC", ICON_INFO},
            {"电源管理", "GPIO21 PMIC IRQ", ICON_BOLT},
        };
        rows(c, 156, 65, items, 4, false);
    }
}

static const char *eng_key_label(unsigned radix, unsigned slot)
{
    static const char *const decimal[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", ".", "0", "退格"};
    static const char *const hex[] = {"1", "2", "3", "A", "4", "5", "6", "B",
                                      "7", "8", "9", "C", "D", "0", "E", "F"};
    static const char *const binary[] = {"0", "1", "退格"};
    return radix == 16 ? hex[slot] : radix == 2 ? binary[slot] : decimal[slot];
}

static unsigned eng_key_count(unsigned radix) { return radix == 16 ? 16 : radix == 2 ? 3 : 12; }

static void eng_input_value(canvas_t *c, const char *value, int y, uint16_t color)
{
    const size_t len = strlen(value);
    if (len <= 18) {
        eng_number(c, value, ENG_MID, y + 11, 360, 34, color);
        return;
    }
    char line[19];
    /* Do not let 32 binary digits cross the viewport or become illegible. */
    memcpy(line, value, len / 2);
    line[len / 2] = '\0';
    eng_number(c, line, ENG_MID, y + 5, 360, 24, color);
    eng_number(c, value + len / 2, ENG_MID, y + 30, 360, 24, color);
}

static void eng_editor(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_engineering_view_t *s = &m->engineering;
    const unsigned radix = s->editing == OPAL_ENG_EDIT_BASES ? s->radix : 10;
    const unsigned columns = radix == 16 ? 4 : 3;
    const int step = (ENG_WIDTH + 7) / columns;
    head(c, m, radix == 16 ? "十六进制输入" : radix == 2 ? "二进制输入" : "数值输入");
    roundrect(c, ENG_X, 109, ENG_WIDTH, 63, 18, 18, BLUE_LOW);
    eng_input_value(c, s->input[0] ? s->input : "0", 109, s->input[0] ? BLUE : MUTED);
    for (unsigned i = 0; i < eng_key_count(radix); ++i) {
        if (radix == 10 && s->editing == OPAL_ENG_EDIT_BASES && i == 9) continue;
        capsule(c, ENG_X + i % columns * step, ENG_KEYS_Y + i / columns * ENG_KEY_STEP,
                step - 7, ENG_KEY_H, eng_key_label(radix, i), NULL, TONAL, BLUE);
    }
    if (s->invalid_entry)
        center(c, ENG_MID, 366, "输入超出范围", 14, LOCK_TEXT);
    capsule(c, ENG_X, 394, 132, 45, "清零", NULL, SURFACE, WHITE);
    if (radix == 16)
        capsule(c, 164, 394, 132, 45, "退格", NULL, TONAL, BLUE);
    capsule(c, 304, 394, 132, 45, "完成", NULL, BLUE, BLUE_TEXT);
}

static void engineering_page(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_engineering_view_t *s = &m->engineering;
    opal_engineering_view_t defaults;
    if (!s->initialized) {
        opal_eng_init(&defaults);
        s = &defaults;
    }
    if (s->editing != OPAL_ENG_EDIT_NONE && m->page != OPAL_UI_ENGINEERING_APPS) {
        eng_editor(c, m);
        return;
    }
    switch (m->page) {
    case OPAL_UI_ENGINEERING_APPS:
        head(c, m, "工程工具");
        for (unsigned i = 0; i < sizeof(engineering_apps) / sizeof(engineering_apps[0]); ++i) {
            const int x = ENG_X + i % 2 * 211, y = 119 + i / 2 * 101;
            roundrect(c, x, y, 201, 85, 21, 21, SURFACE);
            icon_button(c, x + 80, y + 9, 42, engineering_apps[i].icon, BLUE_LOW, BLUE);
            center(c, x + 100, y + 54, engineering_apps[i].title, 19, WHITE);
        }
        break;
    case OPAL_UI_PIN_GUIDE:
        head(c, m, "引脚速查");
        eng_tabs(c, eng_pin_tabs, 4, s->pin_tab);
        eng_pin_data(c, m, s->pin_tab);
        break;
    case OPAL_UI_UNITS: {
        head(c, m, "单位换算");
        eng_tabs(c, eng_unit_tabs, 3, s->unit);
        const bool reverse = s->reversed_units & (1U << s->unit);
        const uint64_t amount = s->unit_milli[s->unit];
        char value[25];
        opal_eng_format_unit(amount, reverse, value, sizeof(value));
        eng_value_text(c, ENG_X, 163, ENG_WIDTH, "输入", value, eng_unit_names[s->unit][reverse], false, true);
        opal_eng_format_unit(amount, !reverse, value, sizeof(value));
        eng_value_text(c, ENG_X, 269, ENG_WIDTH, "换算结果", value, eng_unit_names[s->unit][!reverse], true, false);
        eng_control(c, "交换单位", false);
        break;
    }
    case OPAL_UI_BASES: {
        head(c, m, "进制转换");
        unsigned selection = 0;
        for (unsigned i = 0; i < 3; ++i) if (s->radix == eng_radices[i]) selection = i;
        eng_tabs(c, eng_radix_tabs, 3, selection);
        roundrect(c, ENG_X, 159, ENG_WIDTH, 68, 21, 21, BLUE_LOW);
        char value[33];
        opal_eng_format_base(s->binary_value, s->radix, value);
        eng_input_value(c, value, 163, BLUE);
        for (unsigned i = 0; i < 3; ++i) {
            const int y = 247 + i * 53;
            static const char *const labels[] = {"DEC", "HEX", "BIN"};
            opal_eng_format_base(s->binary_value, eng_radices[i], value);
            roundrect(c, ENG_X, y, ENG_WIDTH, 47, 13, 13, SURFACE);
            text(c, 38, y + 11, labels[i], 15, SOFT);
            eng_number(c, value, 253, y + 9, 332, 23, BLUE);
        }
        break;
    }
    case OPAL_UI_RESISTOR: {
        if (s->choosing_band) {
            head(c, m, eng_band_labels[s->selected_band]);
            unsigned index = 0;
            for (unsigned i = 0; i < sizeof(eng_colors) / sizeof(eng_colors[0]); ++i) {
                if (!opal_eng_color_allowed(s->selected_band, i)) continue;
                const int x = ENG_X + index % 4 * 105, y = 126 + index / 4 * 75;
                roundrect(c, x, y, 97, 64, 14, 14, i == s->bands[s->selected_band] ? BLUE_LOW : SURFACE);
                disc(c, x + 48, y + 19, 12, eng_colors[i]);
                center(c, x + 48, y + 36, eng_color_labels[i], 16, WHITE);
                ++index;
            }
            eng_control(c, "返回色环", false);
            break;
        }
        head(c, m, "电阻色环");
        roundrect(c, 54, 164, 352, 7, 3, 3, TRACK);
        roundrect(c, 82, 141, 296, 54, 18, 18, HIGHER);
        for (unsigned i = 0; i < 4; ++i)
            roundrect(c, 112 + i * 69, 141, 17, 54, 2, 2, eng_colors[s->bands[i]]);
        uint64_t centiohm;
        uint16_t tolerance;
        if (opal_eng_resistor(s->bands, &centiohm, &tolerance)) {
            const char *unit = "Ω";
            uint64_t milli = centiohm * 10;
            if (centiohm >= 100000000) {
                milli = (milli + 500000) / 1000000;
                unit = "MΩ";
            } else if (centiohm >= 100000) {
                milli = (milli + 500) / 1000;
                unit = "kΩ";
            }
            eng_value(c, ENG_X, 214, ENG_WIDTH, "电阻值", milli, unit, true, false);
            char amount[24], message[48];
            opal_eng_format_milli((unsigned)tolerance * 10, amount, sizeof(amount));
            snprintf(message, sizeof(message), "允许误差 ±%s%%", amount);
            center(c, ENG_MID, 313, message, 17, SOFT);
        }
        for (unsigned i = 0; i < 4; ++i)
            capsule(c, ENG_X + i * 105, 369, 97, 59, eng_band_labels[i], eng_color_labels[s->bands[i]], TONAL, BLUE);
        break;
    }
    case OPAL_UI_OHM: {
        head(c, m, "欧姆定律");
        eng_tabs(c, eng_ohm_tabs, 3, s->ohm);
        const uint32_t values[] = {s->mv, s->ua, s->milliohm};
        unsigned index = 0;
        for (unsigned i = 0; i < 3; ++i) {
            if (i == s->ohm) continue;
            eng_value(c, ENG_X + index * 211, 163, 201, eng_electrical_names[i], values[i],
                      eng_electrical_units[i], false, true);
            ++index;
        }
        uint64_t value;
        if (opal_eng_solve_ohm(s->ohm, s->mv, s->ua, s->milliohm, &value))
            eng_value(c, ENG_X, 276, ENG_WIDTH, eng_electrical_names[s->ohm], value,
                      eng_electrical_units[s->ohm], true, false);
        else center(c, ENG_MID, 305, "除数不能为零", 27, LOCK_TEXT);
        center(c, ENG_MID, 400, eng_electrical_formulas[s->ohm], 18, SOFT);
        break;
    }
    default: break;
    }
}

static opal_ui_action_t eng_start_edit(opal_engineering_view_t *s, opal_eng_edit_t edit)
{
    s->editing = edit;
    s->invalid_entry = false;
    s->input[0] = '\0';
    return OPAL_UI_NAV;
}

static opal_ui_action_t eng_edit_touch(opal_engineering_view_t *s, point_t p)
{
    const unsigned radix = s->editing == OPAL_ENG_EDIT_BASES ? s->radix : 10;
    const unsigned columns = radix == 16 ? 4 : 3;
    const int step = (ENG_WIDTH + 7) / columns;
    const size_t length = strlen(s->input);
    if (hit(p, ENG_X, 41, 50, 50)) {
        s->editing = OPAL_ENG_EDIT_NONE;
        return OPAL_UI_NAV;
    }
    if (hit(p, ENG_X, 394, 132, 45)) {
        s->input[0] = '\0';
        s->invalid_entry = false;
        return OPAL_UI_NAV;
    }
    if (hit(p, 304, 394, 132, 45)) {
        if (s->editing == OPAL_ENG_EDIT_BASES) {
            s->invalid_entry = !opal_eng_parse_base(s->input, radix, &s->binary_value);
        } else if (s->editing == OPAL_ENG_EDIT_UNITS) {
            const bool smaller = s->reversed_units & (1U << s->unit);
            s->invalid_entry = !opal_eng_parse_unit(s->input, smaller, &s->unit_milli[s->unit]);
        } else {
            uint32_t *to;
            switch (s->editing) {
            case OPAL_ENG_EDIT_VOLTAGE: to = &s->mv; break;
            case OPAL_ENG_EDIT_CURRENT: to = &s->ua; break;
            default: to = &s->milliohm; break;
            }
            s->invalid_entry = !opal_eng_parse_milli(s->input, to);
        }
        if (!s->invalid_entry) s->editing = OPAL_ENG_EDIT_NONE;
        return OPAL_UI_NAV;
    }
    if (radix == 16 && hit(p, 164, 394, 132, 45)) {
        if (length) s->input[length - 1] = '\0';
        s->invalid_entry = false;
        return OPAL_UI_NAV;
    }
    for (unsigned i = 0; i < eng_key_count(radix); ++i) {
        if (radix == 10 && s->editing == OPAL_ENG_EDIT_BASES && i == 9) continue;
        if (!hit(p, ENG_X + i % columns * step, ENG_KEYS_Y + i / columns * ENG_KEY_STEP,
                 step - 7, ENG_KEY_H)) continue;
        const char *key = eng_key_label(radix, i);
        if (key[1]) {
            if (length) s->input[length - 1] = '\0';
        } else if (length < sizeof(s->input) - 1 &&
                   (key[0] != '.' || !strchr(s->input, '.'))) {
            s->input[length] = key[0];
            s->input[length + 1] = '\0';
        }
        s->invalid_entry = false;
        return OPAL_UI_NAV;
    }
    return OPAL_UI_NONE;
}

static opal_ui_action_t engineering_back(opal_ui_model_t *m)
{
    opal_engineering_view_t *s = &m->engineering;
    if (s->editing != OPAL_ENG_EDIT_NONE) {
        s->editing = OPAL_ENG_EDIT_NONE;
        s->invalid_entry = false;
    } else if (m->page == OPAL_UI_RESISTOR && s->choosing_band) {
        s->choosing_band = false;
    } else {
        return nav(m, m->page == OPAL_UI_ENGINEERING_APPS ? OPAL_UI_APPS_MORE : OPAL_UI_ENGINEERING_APPS);
    }
    return OPAL_UI_NAV;
}

static opal_ui_action_t engineering_touch(opal_ui_model_t *m, int x, int y)
{
    const point_t p = {x, y};
    opal_engineering_view_t *s = &m->engineering;
    if (!s->initialized) opal_eng_init(s);
    if (m->page != OPAL_UI_ENGINEERING_APPS && s->editing != OPAL_ENG_EDIT_NONE)
        return eng_edit_touch(s, p);
    switch (m->page) {
    case OPAL_UI_ENGINEERING_APPS:
        for (unsigned i = 0; i < sizeof(engineering_apps) / sizeof(engineering_apps[0]); ++i) {
            if (!hit(p, ENG_X + i % 2 * 211, 119 + i / 2 * 101, 201, 85)) continue;
            s->editing = OPAL_ENG_EDIT_NONE;
            s->choosing_band = false;
            return nav(m, engineering_apps[i].page);
        }
        break;
    case OPAL_UI_PIN_GUIDE: {
        const int selected = eng_pick_tab(p, 4);
        if (selected < 0) break;
        s->pin_tab = selected;
        return OPAL_UI_NAV;
    }
    case OPAL_UI_UNITS: {
        const int selected = eng_pick_tab(p, 3);
        if (selected >= 0) {
            s->unit = selected;
            return OPAL_UI_NAV;
        }
        if (hit(p, ENG_X, 163, ENG_WIDTH, 88)) return eng_start_edit(s, OPAL_ENG_EDIT_UNITS);
        if (hit(p, ENG_X, ENG_CTRL_Y, ENG_WIDTH, ENG_CTRL_H)) {
            s->reversed_units ^= 1U << s->unit;
            return OPAL_UI_NAV;
        }
        break;
    }
    case OPAL_UI_BASES: {
        const int selected = eng_pick_tab(p, 3);
        if (selected >= 0) {
            s->radix = eng_radices[selected];
            return OPAL_UI_NAV;
        }
        if (hit(p, ENG_X, 159, ENG_WIDTH, 68)) return eng_start_edit(s, OPAL_ENG_EDIT_BASES);
        break;
    }
    case OPAL_UI_RESISTOR:
        if (s->choosing_band) {
            if (hit(p, ENG_X, ENG_CTRL_Y, ENG_WIDTH, ENG_CTRL_H)) {
                s->choosing_band = false;
                return OPAL_UI_NAV;
            }
            unsigned index = 0;
            for (unsigned i = 0; i < sizeof(eng_colors) / sizeof(eng_colors[0]); ++i) {
                if (!opal_eng_color_allowed(s->selected_band, i)) continue;
                const int x = ENG_X + index % 4 * 105, y = 126 + index / 4 * 75;
                if (hit(p, x, y, 97, 64)) {
                    s->bands[s->selected_band] = i;
                    s->choosing_band = false;
                    return OPAL_UI_NAV;
                }
                ++index;
            }
        } else {
            for (unsigned i = 0; i < 4; ++i) {
                if (!hit(p, ENG_X + i * 105, 369, 97, 59)) continue;
                s->selected_band = i;
                s->choosing_band = true;
                return OPAL_UI_NAV;
            }
        }
        break;
    case OPAL_UI_OHM: {
        const int selected = eng_pick_tab(p, 3);
        if (selected >= 0) {
            s->ohm = selected;
            return OPAL_UI_NAV;
        }
        unsigned index = 0;
        for (unsigned i = 0; i < 3; ++i) {
            if (i == s->ohm) continue;
            if (hit(p, ENG_X + index * 211, 163, 201, 88))
                return eng_start_edit(s, OPAL_ENG_EDIT_VOLTAGE + i);
            ++index;
        }
        break;
    }
    default: break;
    }
    return OPAL_UI_NONE;
}
