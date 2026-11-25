/* Included by opal_ui.c after the screen drawing helpers and before paint(). */
enum {
    DEVICE_ROW_Y = 116, DEVICE_ROW_H = 63, DEVICE_ROW_STEP = 72,
    DEVICE_ACTION_Y = 388, DEVICE_ACTION_H = 53,
};

static const struct {
    opal_ui_page_t page;
    const char *title, *description;
    icon_t icon;
} device_tools[] = {
    {OPAL_UI_BATTERY_TREND, "电池曲线", "近日电量变化", ICON_BATTERY},
    {OPAL_UI_SCREEN_TEST, "屏幕检测", "手动切换纯色", ICON_PHOTO},
    {OPAL_UI_TILT_ALARM, "倾斜提醒", "监测 BMI270 姿态", ICON_WAVE},
    {OPAL_UI_METRONOME, "节拍器", "60 / 90 / 120 BPM", ICON_CLOCK},
};

static const uint16_t device_test_colors[] = {
    BLACK, WIRE565(255, 255, 255), WIRE565(255, 0, 0), WIRE565(0, 255, 0),
    WIRE565(0, 0, 255), WIRE565(0, 0, 0),
};
static const char *const device_test_labels[] = {"", "白色", "红色", "绿色", "蓝色", "黑色"};

static void device_tools_menu(canvas_t *c, const opal_ui_model_t *m)
{
    head(c, m, "设备工具");
    for (unsigned i = 0; i < sizeof(device_tools) / sizeof(device_tools[0]); ++i) {
        const int y = DEVICE_ROW_Y + (int)i * DEVICE_ROW_STEP;
        roundrect(c, 24, y, 412, DEVICE_ROW_H, 18, 18, SURFACE);
        icon_button(c, 37, y + 10, 43, device_tools[i].icon, BLUE_LOW, BLUE);
        text(c, 91, y + 8, device_tools[i].title, 21, WHITE);
        text(c, 91, y + 35, device_tools[i].description, 15, SOFT);
        icon(c, 407, y + 32, ICON_NEXT, BLUE, SURFACE);
    }
}

static void device_battery_page(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_device_apps_view_t *v = &m->devices;
    head(c, m, "电池曲线");
    capsule(c, 24, 109, 201, 45, "近 1 小时", NULL, v->battery_day ? TONAL : BLUE,
            v->battery_day ? BLUE : BLUE_TEXT);
    capsule(c, 235, 109, 201, 45, "24 小时", NULL, v->battery_day ? BLUE : TONAL,
            v->battery_day ? BLUE_TEXT : BLUE);
    roundrect(c, 24, 172, 412, 200, 23, 23, SURFACE);

    text(c, 47, 187, "剩余电量", 18, WHITE);
    char label[16];
    if (m->battery_present && m->battery_percent >= 0)
        snprintf(label, sizeof(label), "%d%%", min(m->battery_percent, 100));
    else snprintf(label, sizeof(label), "—");
    number(c, 365, 179, label, 27, BLUE);

    for (int y = 231; y <= 324; y += 31) rect(c, 48, y, 364, 1, HIGHER);
    bool any = false;
    for (unsigned i = 0; i < OPAL_DEVICE_BATTERY_BARS; ++i) {
        const unsigned value = v->battery_percent[i];
        if (value > 100) continue;
        const int h = max(2, 93 * (int)value / 100);
        const bool current = i + 1 == OPAL_DEVICE_BATTERY_BARS;
        roundrect(c, 53 + (int)i * 30, 324 - h, 21, h, 4, 4, current ? BLUE : TONAL);
        any = true;
    }
    if (!any) center(c, 230, 257, "暂无数据", 21, SOFT);
    text(c, 48, 338, v->battery_day ? "24 小时前" : "1 小时前", 14, SOFT);
    text(c, 379, 338, "现在", 14, SOFT);
    capsule(c, 24, DEVICE_ACTION_Y, 412, DEVICE_ACTION_H, "查看当前电量", NULL, TONAL, BLUE);
}

static void device_screen_page(canvas_t *c, const opal_ui_model_t *m)
{
    const unsigned active = m->devices.screen_color;
    if (active && active < sizeof(device_test_colors) / sizeof(device_test_colors[0])) {
        rect(c, 0, 0, WIDTH, HEIGHT, device_test_colors[active]);
        return;
    }

    head(c, m, "屏幕检测");
    roundrect(c, 24, 113, 412, 92, 22, 22, SURFACE);
    text(c, 45, 126, "纯色检查", 21, WHITE);
    text(c, 45, 165, "轻点换色 · 向右滑动退出", 16, SOFT);
    for (unsigned i = 0; i < 5; ++i) {
        const int x = 24 + (int)(i % 3) * 141, y = 224 + (int)(i / 3) * 92;
        roundrect(c, x, y, 130, 75, 19, 19, SURFACE);
        disc(c, x + 32, y + 38, 18, HIGHER);
        disc(c, x + 32, y + 38, 15, device_test_colors[i + 1]);
        text(c, x + 57, y + 29, device_test_labels[i + 1], 18, WHITE);
    }
}

static void device_tilt_page(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_device_apps_view_t *v = &m->devices;
    head(c, m, "倾斜提醒");
    roundrect(c, 24, 112, 412, 174, 25, 25, SURFACE);
    disc(c, 230, 184, 58, v->tilt_exceeded ? TONAL : BLUE_LOW);
    char label[16];
    if (v->tilt_valid) snprintf(label, sizeof(label), "%u°", (unsigned)v->tilt_angle);
    else snprintf(label, sizeof(label), "—°");
    number(c, 230, 163, label, 38, BLUE);
    center(c, 230, 250, !v->tilt_valid ? "姿态不可用" :
           v->tilt_exceeded ? "超过阈值" : v->tilt_armed ? "监测中" : "开始时校零", 18, SOFT);

    capsule(c, 24, 310, 201, 48, "10°", NULL, v->tilt_threshold == 10 ? BLUE : TONAL,
            v->tilt_threshold == 10 ? BLUE_TEXT : BLUE);
    capsule(c, 235, 310, 201, 48, "20°", NULL, v->tilt_threshold == 20 ? BLUE : TONAL,
            v->tilt_threshold == 20 ? BLUE_TEXT : BLUE);
    capsule(c, 24, DEVICE_ACTION_Y, 412, DEVICE_ACTION_H, v->tilt_armed ? "停止监测" : "开始监测",
            NULL, v->tilt_valid || v->tilt_armed ? BLUE : SURFACE,
            v->tilt_valid || v->tilt_armed ? BLUE_TEXT : MUTED);
}

static void device_metro_page(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_device_apps_view_t *v = &m->devices;
    head(c, m, "节拍器");
    roundrect(c, 24, 113, 412, 193, 25, 25, SURFACE);
    char label[12];
    snprintf(label, sizeof(label), "%u", (unsigned)v->bpm);
    number(c, 230, 133, label, 66, BLUE);
    center(c, 230, 220, "BPM", 16, SOFT);
    for (unsigned i = 0; i < 4; ++i)
        disc(c, 193 + (int)i * 25, 268, 7, v->metronome_running && i == v->metronome_beat ? BLUE : HIGHER);
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned bpm = 60 + i * 30;
        snprintf(label, sizeof(label), "%u", bpm);
        capsule(c, 24 + (int)i * 141, 326, 130, 44, label, NULL,
                bpm == v->bpm ? BLUE : TONAL, bpm == v->bpm ? BLUE_TEXT : BLUE);
    }
    capsule(c, 24, DEVICE_ACTION_Y, 412, DEVICE_ACTION_H, v->metronome_running ? "停止" : "播放节拍",
            NULL, v->metronome_running ? TONAL : BLUE, v->metronome_running ? BLUE : BLUE_TEXT);
}

static void device_apps_page(canvas_t *c, const opal_ui_model_t *m)
{
    switch (m->page) {
    case OPAL_UI_DEVICE_APPS: device_tools_menu(c, m); break;
    case OPAL_UI_BATTERY_TREND: device_battery_page(c, m); break;
    case OPAL_UI_SCREEN_TEST: device_screen_page(c, m); break;
    case OPAL_UI_TILT_ALARM: device_tilt_page(c, m); break;
    case OPAL_UI_METRONOME: device_metro_page(c, m); break;
    default: break;
    }
}

static bool device_hit(int x, int y, int left, int top, int w, int h)
{
    return x >= left && x < left + w && y >= top && y < top + h;
}

static opal_ui_action_t device_apps_touch(opal_ui_model_t *m, int x, int y)
{
    const opal_device_apps_view_t *v = &m->devices;
    const bool bottom = device_hit(x, y, 24, DEVICE_ACTION_Y, 412, DEVICE_ACTION_H);
    const bool left = x >= 24 && x < 225;
    const bool right = x >= 235 && x < 436;
    opal_device_action_t action;
    switch (m->page) {
    case OPAL_UI_DEVICE_APPS:
        for (unsigned i = 0; i < sizeof(device_tools) / sizeof(device_tools[0]); ++i) {
            if (!device_hit(x, y, 24, DEVICE_ROW_Y + (int)i * DEVICE_ROW_STEP, 412, DEVICE_ROW_H)) continue;
            m->page = device_tools[i].page;
            return OPAL_UI_NAV;
        }
        return OPAL_UI_NONE;
    case OPAL_UI_BATTERY_TREND:
        if (bottom) {
            m->status_back = OPAL_UI_BATTERY_TREND;
            m->page = OPAL_UI_STATUS;
            return OPAL_UI_NAV;
        }
        if (y < 109 || y >= 154 || (!left && !right)) return OPAL_UI_NONE;
        action = left ? OPAL_DEVICE_BATTERY_HOUR : OPAL_DEVICE_BATTERY_DAY;
        break;
    case OPAL_UI_SCREEN_TEST:
        if (v->screen_color) {
            action = OPAL_DEVICE_SCREEN_NEXT;
        } else {
            bool found = false;
            for (unsigned i = 0; i < 5; ++i) {
                if (!device_hit(x, y, 24 + (int)(i % 3) * 141, 224 + (int)(i / 3) * 92, 130, 75)) continue;
                action = OPAL_DEVICE_SCREEN_WHITE + i;
                found = true;
                break;
            }
            if (!found) return OPAL_UI_NONE;
        }
        break;
    case OPAL_UI_TILT_ALARM:
        if (bottom && (v->tilt_valid || v->tilt_armed)) action = OPAL_DEVICE_TILT_TOGGLE;
        else if (!v->tilt_armed && y >= 310 && y < 358 && (left || right))
            action = left ? OPAL_DEVICE_TILT_10 : OPAL_DEVICE_TILT_20;
        else return OPAL_UI_NONE;
        break;
    case OPAL_UI_METRONOME:
        if (bottom) action = OPAL_DEVICE_METRO_TOGGLE;
        else {
            bool found = false;
            for (unsigned i = 0; i < 3; ++i) {
                if (!device_hit(x, y, 24 + (int)i * 141, 326, 130, 44)) continue;
                action = OPAL_DEVICE_METRO_60 + i;
                found = true;
                break;
            }
            if (!found) return OPAL_UI_NONE;
        }
        break;
    default: return OPAL_UI_NONE;
    }
    m->device_action = action;
    return OPAL_UI_DEVICE_ACTION;
}
