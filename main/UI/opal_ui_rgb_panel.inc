enum { RGB_PALETTE_X = 26, RGB_PALETTE_Y = 219, RGB_PALETTE_W = 408, RGB_PALETTE_H = 109,
       RGB_SLIDER_X = 34, RGB_SLIDER_W = 392 };

static uint16_t rgb_ui_color(opal_rgb_color_t rgb)
{
    return WIRE565(rgb.r, rgb.g, rgb.b);
}

static void rgb_palette(canvas_t *c, const opal_rgb_pixel_t *p)
{
    enum { columns = 34, rows = 7 };
    for (int row = 0; row < rows; ++row) {
        const int y0 = RGB_PALETTE_Y + row * RGB_PALETTE_H / rows;
        const int y1 = RGB_PALETTE_Y + (row + 1) * RGB_PALETTE_H / rows;
        if (c->end <= y0 || y1 <= c->first) continue;
        const unsigned saturation = 100 - row * 100 / (rows - 1);
        for (int col = 0; col < columns; ++col) {
            const int x0 = RGB_PALETTE_X + col * RGB_PALETTE_W / columns;
            const int x1 = RGB_PALETTE_X + (col + 1) * RGB_PALETTE_W / columns;
            const opal_rgb_color_t color = opal_rgb_hsv(col * 360 / columns, saturation, 95);
            rect(c, x0, y0, x1 - x0, y1 - y0, rgb_ui_color(color));
        }
    }
    const int x = RGB_PALETTE_X + (p->hue * (RGB_PALETTE_W - 1)) / 359;
    const int y = RGB_PALETTE_Y + (100 - p->saturation) * (RGB_PALETTE_H - 1) / 100;
    disc(c, x, y, 12, BLACK);
    disc(c, x, y, 9, WHITE);
    disc(c, x, y, 6, rgb_ui_color(opal_rgb_hsv(p->hue, p->saturation, 95)));
}

static void rgb_panel_page(canvas_t *c, const opal_ui_model_t *m)
{
    static const char *roles[] = {"手动", "心跳", "模型", "状态"};
    static const char *description[] = {"", "随双脉冲亮起", "随雷姆动作变化", "显示设备状态"};
    const unsigned selected = m->rgb_selected < 2 ? m->rgb_selected : 0;
    const opal_rgb_pixel_t *p = &m->rgb_pixels[selected];
    const unsigned route = p->route;
    head(c, m, "调光板");
    capsule(c, 24, 102, 201, 43, "RGB 1", NULL, selected == 0 ? BLUE : TONAL, selected == 0 ? BLUE_TEXT : BLUE);
    capsule(c, 235, 102, 201, 43, "RGB 2", NULL, selected == 1 ? BLUE : TONAL, selected == 1 ? BLUE_TEXT : BLUE);
    for (unsigned i = 0; i < sizeof(roles) / sizeof(roles[0]); ++i)
        capsule(c, 24 + 104 * i, 156, 99, 43, roles[i], NULL, route == i ? BLUE : TONAL,
                route == i ? BLUE_TEXT : BLUE);
    if (route == OPAL_RGB_MANUAL) {
        rgb_palette(c, p);
        text(c, 26, 345, "亮度", 20, WHITE);
        char level[12];
        snprintf(level, sizeof(level), "%u%%", (unsigned)p->brightness);
        number(c, 398, 344, level, 23, BLUE);
        const int fill = RGB_SLIDER_W * p->brightness / 100;
        roundrect(c, RGB_SLIDER_X, 390, RGB_SLIDER_W, 8, 4, 4, TRACK);
        if (fill) roundrect(c, RGB_SLIDER_X, 390, fill, 8, 4, 4, BLUE);
        disc(c, RGB_SLIDER_X + fill, 394, 10, BLUE);
        disc(c, 230, 359, 14, WHITE);
        disc(c, 230, 359, 12, rgb_ui_color(opal_rgb_hsv(p->hue, p->saturation, p->brightness)));
    } else if (route <= OPAL_RGB_STATUS) {
        disc(c, 230, 288, 49, BLUE_LOW);
        disc(c, 230, 288, 28, route == OPAL_RGB_STATUS ? WIRE565(106, 221, 179) : BLUE);
        center(c, 230, 360, description[route], 22, WHITE);
    }
}

static opal_ui_action_t rgb_panel_touch(opal_ui_model_t *m, int x, int y)
{
    if (y >= 102 && y < 145 && x >= 24 && x < 436) {
        if (x < 225 || x >= 235) {
            m->rgb_selected = x >= 235;
            return OPAL_UI_NAV;
        }
    }
    if (y >= 156 && y < 199 && x >= 24 && x < 435) {
        const unsigned slot = (x - 24) / 104;
        if ((x - 24) % 104 >= 99 || slot > OPAL_RGB_STATUS) return OPAL_UI_NONE;
        m->rgb_pixels[m->rgb_selected].route = slot;
        return OPAL_UI_RGB_UPDATE;
    }
    return OPAL_UI_NONE;
}

static opal_ui_action_t rgb_panel_drag(opal_ui_model_t *m, bool brightness, int x, int y)
{
    opal_rgb_pixel_t *p = &m->rgb_pixels[m->rgb_selected];
    if (p->route != OPAL_RGB_MANUAL) return OPAL_UI_NONE;
    if (brightness) {
        const unsigned value = (clamp(x - RGB_SLIDER_X, 0, RGB_SLIDER_W) * 100 + RGB_SLIDER_W / 2) /
                               RGB_SLIDER_W;
        if (p->brightness == value) return OPAL_UI_NONE;
        p->brightness = value;
    } else {
        const unsigned hue = clamp(x - RGB_PALETTE_X, 0, RGB_PALETTE_W - 1) * 359 /
                             (RGB_PALETTE_W - 1);
        const unsigned saturation = 100 - clamp(y - RGB_PALETTE_Y, 0, RGB_PALETTE_H - 1) * 100 /
                                    (RGB_PALETTE_H - 1);
        if (p->hue == hue && p->saturation == saturation) return OPAL_UI_NONE;
        p->hue = hue;
        p->saturation = saturation;
    }
    return OPAL_UI_RGB_UPDATE;
}
