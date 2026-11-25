#include "opal_ui.h"
#include "opal_pet_interactions.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ScreenDriver.h"
#include "esp_timer.h"
#include "opal_pet.h"
#include "opal_tools.h"

typedef struct {
    uint16_t *pixels;
    int first, end;
} canvas_t;

typedef struct {
    uint32_t code, offset;
    int8_t left, top;
    uint8_t w, h, advance;
} ui_glyph_t;

#include "opal_ui_assets.inc"

/* The LCD accepts high byte first, with an aligned little-endian DMA buffer. */
#define WIRE565(r, g, b) ((uint16_t)((((r) & 248u) << 0) | (((g) & 224u) >> 5) | (((g) & 28u) << 11) | (((b) & 248u) << 5)))
enum {
    WIDTH = EXAMPLE_LCD_H_RES, HEIGHT = EXAMPLE_LCD_V_RES,
    BLACK = WIRE565(7, 8, 9), SURFACE = WIRE565(26, 29, 34), HIGHER = WIRE565(41, 45, 54),
    TRACK = WIRE565(65, 71, 81), WHITE = WIRE565(241, 241, 248), SOFT = WIRE565(195, 198, 209),
    MUTED = WIRE565(166, 170, 184), BLUE = WIRE565(182, 209, 255), BLUE_TEXT = WIRE565(20, 39, 68),
    BLUE_LOW = WIRE565(27, 44, 72), TONAL = WIRE565(46, 62, 86),
    RING = WIRE565(23, 39, 66), RING_IN = WIRE565(33, 52, 81),
    LOCK = WIRE565(36, 46, 60), LOCK_TEXT = WIRE565(211, 221, 235),
};

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }
static int clamp(int x, int lo, int hi) { return min(max(x, lo), hi); }

static void pixel(canvas_t *cv, int x, int y, uint16_t color)
{
    if ((unsigned)x < WIDTH && y >= cv->first && y < cv->end)
        cv->pixels[(y - cv->first) * WIDTH + x] = color;
}

static uint16_t blend(uint16_t bg, uint16_t fg, unsigned alpha)
{
    if (alpha >= 15) return fg;
    const unsigned a = (bg << 8 | bg >> 8) & 0xffffu, b = (fg << 8 | fg >> 8) & 0xffffu;
    const unsigned inv = 15 - alpha;
    const unsigned r = (((a >> 11) * inv + (b >> 11) * alpha + 7) / 15) << 11;
    const unsigned g = ((((a >> 5) & 63u) * inv + ((b >> 5) & 63u) * alpha + 7) / 15) << 5;
    const unsigned z = ((a & 31u) * inv + (b & 31u) * alpha + 7) / 15;
    const unsigned packed = r | g | z;
    return (uint16_t)(packed << 8 | packed >> 8);
}

static void __attribute__((noinline)) fill_span_wide(uint16_t *destination, unsigned count, uint16_t color)
{
    if ((uintptr_t)destination & 3U) {
        *destination++ = color;
        --count;
    }
    destination = __builtin_assume_aligned(destination, sizeof(uint32_t));
    const uint32_t pair = (uint32_t)color << 16 | color;
    while (count >= 8U) {
        /* These fixed-size copies keep the uint16_t canvas type and emit
         * aligned word stores with the ESP32-S3 compiler. */
        __builtin_memcpy(destination, &pair, sizeof(pair));
        __builtin_memcpy(destination + 2, &pair, sizeof(pair));
        __builtin_memcpy(destination + 4, &pair, sizeof(pair));
        __builtin_memcpy(destination + 6, &pair, sizeof(pair));
        destination += 8;
        count -= 8;
    }
    while (count--) *destination++ = color;
}

static void span(canvas_t *cv, int x0, int x1, int y, uint16_t color)
{
    x0 = max(x0, 0);
    x1 = min(x1, WIDTH);
    if (x0 >= x1 || y < cv->first || y >= cv->end) return;
    uint16_t *destination = cv->pixels + (y - cv->first) * WIDTH + x0;
    if (x1 - x0 >= 32) {
        fill_span_wide(destination, (unsigned)(x1 - x0), color);
        return;
    }
    for (int x = x0; x < x1; ++x) *destination++ = color;
}

static void rect(canvas_t *cv, int x, int y, int w, int h, uint16_t color)
{
    for (int row = max(y, cv->first); row < min(y + h, cv->end); ++row)
        span(cv, x, x + w, row, color);
}

static void roundrect(canvas_t *cv, int x, int y, int w, int h, int rt, int rb, uint16_t color)
{
    rt = min(rt, min(w, h) / 2);
    rb = min(rb, min(w, h) / 2);
    for (int row = max(y, cv->first); row < min(y + h, cv->end); ++row) {
        const int local = row - y;
        const int radius = local < rt ? rt : local >= h - rb ? rb : 0;
        const int offset = local < rt ? rt - local - 1 : local - (h - rb);
        const int inset = radius == 0 ? 0 : radius - (int)sqrtf((float)(radius * radius - offset * offset));
        span(cv, x + inset, x + w - inset, row, color);
    }
}

static void disc(canvas_t *cv, int cx, int cy, int radius, uint16_t color)
{
    for (int y = max(cy - radius, cv->first); y < min(cy + radius + 1, cv->end); ++y) {
        const int dy = y - cy;
        const int dx = (int)sqrtf((float)(radius * radius - dy * dy));
        span(cv, cx - dx, cx + dx + 1, y, color);
    }
}

static void line(canvas_t *cv, int x0, int y0, int x1, int y1, int radius, uint16_t color)
{
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    const int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        if (radius) disc(cv, x0, y0, radius, color);
        else pixel(cv, x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        const int twice = 2 * error;
        if (twice >= dy) { error += dy; x0 += sx; }
        if (twice <= dx) { error += dx; y0 += sy; }
    }
}

static void arc(canvas_t *cv, int cx, int cy, int r, int from, int to, int weight, uint16_t color)
{
    if (from >= to || cy + r + weight < cv->first || cy - r - weight >= cv->end) return;
    int px = cx + (int)lroundf(r * cosf(from * 0.01745329252f));
    int py = cy + (int)lroundf(r * sinf(from * 0.01745329252f));
    for (int angle = from + 3; ; angle += 3) {
        int a = min(angle, to);
        int x = cx + (int)lroundf(r * cosf(a * 0.01745329252f));
        int y = cy + (int)lroundf(r * sinf(a * 0.01745329252f));
        line(cv, px, py, x, y, weight / 2, color);
        px = x;
        py = y;
        if (a == to) break;
    }
}

static uint32_t utf8(const char **cursor)
{
    const unsigned char *s = (const unsigned char *)*cursor;
    uint32_t ch = *s++;
    unsigned left = 0;
    if (ch >= 0xf0u) { ch &= 7u; left = 3; }
    else if (ch >= 0xe0u) { ch &= 15u; left = 2; }
    else if (ch >= 0xc0u) { ch &= 31u; left = 1; }
    while (left-- && *s) ch = ch << 6 | (*s++ & 63u);
    *cursor = (const char *)s;
    return ch;
}

typedef struct {
    const ui_glyph_t *glyphs;
    const uint8_t *mask;
    size_t count;
    int nominal;
} font_t;

static const font_t font_ui = {ui_text_glyphs, ui_text_mask, sizeof(ui_text_glyphs) / sizeof(*ui_text_glyphs), 28};
static const font_t font_numeric = {ui_num_glyphs, ui_num_mask, sizeof(ui_num_glyphs) / sizeof(*ui_num_glyphs), 56};

static const ui_glyph_t *find_glyph(const font_t *font, uint32_t code)
{
    size_t start = 0, end = font->count;
    while (start < end) {
        const size_t mid = start + (end - start) / 2;
        if (font->glyphs[mid].code < code) start = mid + 1;
        else end = mid;
    }
    if (start < font->count && font->glyphs[start].code == code) return &font->glyphs[start];
    return &font->glyphs['?' - ' '];
}

static int text_width(const font_t *font, const char *s, int size)
{
    int width = 0;
    while (*s) width += find_glyph(font, utf8(&s))->advance * size / font->nominal;
    return width;
}

static void paint_text(canvas_t *cv, const font_t *font, int x, int y, const char *s, int size, uint16_t color)
{
    if (y + size + 8 < cv->first || y - 7 >= cv->end) return;
    const int baseline = y + size * 84 / 100;
    for (; *s; ) {
        const ui_glyph_t *g = find_glyph(font, utf8(&s));
        const int left = x + g->left * size / font->nominal;
        const int top = baseline + g->top * size / font->nominal;
        const int w = (g->w * size + font->nominal - 1) / font->nominal;
        const int h = (g->h * size + font->nominal - 1) / font->nominal;
        const uint8_t *mask = font->mask + g->offset;
        for (int row = max(top, cv->first); row < min(top + h, cv->end); ++row) {
            const int gy = min((row - top) * font->nominal / size, g->h - 1);
            uint16_t *destination = cv->pixels + (row - cv->first) * WIDTH;
            for (int col = max(0, left); col < min(left + w, WIDTH); ++col) {
                const int gx = min((col - left) * font->nominal / size, g->w - 1);
                const unsigned index = (unsigned)(gy * g->w + gx);
                const unsigned packed = mask[index / 4];
                const unsigned alpha = ((packed >> (6u - 2u * (index & 3u))) & 3u) * 5u;
                if (alpha) destination[col] = blend(destination[col], color, alpha);
            }
        }
        x += g->advance * size / font->nominal;
    }
}

static void text(canvas_t *c, int x, int y, const char *s, int size, uint16_t color)
{
    paint_text(c, &font_ui, x, y, s, size, color);
}

static void center(canvas_t *c, int cx, int y, const char *s, int size, uint16_t color)
{
    while (size > 12 && text_width(&font_ui, s, size) > WIDTH - 42) --size;
    paint_text(c, &font_ui, cx - text_width(&font_ui, s, size) / 2, y, s, size, color);
}

static void number(canvas_t *c, int cx, int y, const char *s, int size, uint16_t color)
{
    while (size > 12 && text_width(&font_numeric, s, size) > WIDTH - 42) --size;
    paint_text(c, &font_numeric, cx - text_width(&font_numeric, s, size) / 2, y, s, size, color);
}

static void portrait(canvas_t *cv, int x, int y, int w, bool closed)
{
    for (int row = max(y, cv->first); row < min(y + w, cv->end); ++row) {
        const int sy = (row - y) * UI_PORTRAIT_SIZE / w;
        uint16_t *destination = cv->pixels + (row - cv->first) * WIDTH;
        const uint8_t *source = ui_portrait_data + sy * UI_PORTRAIT_SIZE;
        for (int col = max(x, 0); col < min(x + w, WIDTH); ++col) {
            const int sx = (col - x) * UI_PORTRAIT_SIZE / w;
            if (closed && sy >= UI_EYE_Y && sy < UI_EYE_Y + UI_EYE_H &&
                sx >= UI_EYE_X && sx < UI_EYE_X + UI_EYE_W)
                destination[col] = ui_closed_eye[(sy - UI_EYE_Y) * UI_EYE_W + (sx - UI_EYE_X)];
            else if (source[sx])
                destination[col] = ui_portrait_colors[source[sx]];
        }
    }
}

static void shade(canvas_t *cv, int x, int y, int w, int h, bool down)
{
    for (int row = max(y, cv->first); row < min(y + h, cv->end); ++row) {
        const unsigned alpha = down ? (row - y) * 15 / h : (y + h - row) * 15 / h;
        uint16_t *destination = cv->pixels + (row - cv->first) * WIDTH;
        for (int col = max(x, 0); col < min(x + w, WIDTH); ++col)
            destination[col] = blend(destination[col], BLACK, alpha);
    }
}

typedef enum {
    ICON_BACK, ICON_NEXT, ICON_SETTINGS, ICON_SCAN, ICON_PIN, ICON_WAVE, ICON_LAB,
    ICON_INFO, ICON_CARD, ICON_BOLT, ICON_WIFI, ICON_TERMINAL, ICON_MOTION, ICON_SPARK, ICON_LOCK,
    ICON_APPS, ICON_BATTERY, ICON_PHOTO, ICON_CLOCK, ICON_COUNT, ICON_COIN, ICON_HOME
} icon_t;

static void icon(canvas_t *c, int x, int y, icon_t kind, uint16_t ink, uint16_t bg)
{
#define L(x0, y0, x1, y1) line(c, x + (x0), y + (y0), x + (x1), y + (y1), 1, ink)
    switch (kind) {
    case ICON_BACK:
        L(-9, 0, 8, 0); L(-9, 0, -2, -7); L(-9, 0, -2, 7); break;
    case ICON_NEXT:
        L(-3, -6, 3, 0); L(3, 0, -3, 6); break;
    case ICON_SETTINGS:
        for (int i = 0; i < 8; ++i) {
            const float a = i * .785398163f;
            const float cs = cosf(a), sn = sinf(a);
            line(c, x + (int)(cs * 7), y + (int)(sn * 7), x + (int)(cs * 12), y + (int)(sn * 12), 1, ink);
        }
        disc(c, x, y, 9, ink); disc(c, x, y, 6, bg); disc(c, x, y, 3, ink); break;
    case ICON_SCAN:
        L(-10, -10, -10, -4); L(-10, -10, -4, -10); L(10, -10, 4, -10); L(10, -10, 10, -4);
        L(10, 10, 10, 4); L(10, 10, 4, 10); L(-10, 10, -4, 10); L(-10, 10, -10, 4);
        L(-4, 0, 4, 0); L(0, -4, 0, 4); break;
    case ICON_PIN:
        L(-7, -7, 7, -7); L(7, -7, 7, 7); L(7, 7, -7, 7); L(-7, 7, -7, -7);
        for (int i = -4; i <= 4; i += 4) {
            L(i, -11, i, -7); L(i, 7, i, 11); L(-11, i, -7, i); L(7, i, 11, i);
        }
        break;
    case ICON_WAVE:
        L(-11, 5, -6, 5); L(-6, 5, -6, -5); L(-6, -5, 1, -5); L(1, -5, 1, 5); L(1, 5, 7, 5);
        L(7, 5, 7, -5); L(7, -5, 11, -5); break;
    case ICON_LAB:
        L(-4, -9, 4, -9); L(-3, -9, -3, -2); L(3, -9, 3, -2); L(-3, -2, -9, 8); L(3, -2, 9, 8);
        L(-9, 8, 9, 8); L(-5, 3, 5, 3); break;
    case ICON_INFO:
        arc(c, x, y, 9, 0, 360, 2, ink); disc(c, x, y - 4, 1, ink); L(0, -1, 0, 5); break;
    case ICON_CARD:
        L(-7, -11, 4, -11); L(4, -11, 8, -7); L(8, -7, 8, 10); L(-7, 10, 8, 10); L(-7, -11, -7, 10);
        L(-3, -7, -3, -3); L(1, -7, 1, -3); L(5, -6, 5, -3); break;
    case ICON_BOLT:
        L(1, -12, -6, 2); L(-6, 2, 0, 2); L(0, 2, -1, 11); L(-1, 11, 7, -2); L(7, -2, 1, -2);
        L(1, -2, 1, -12); break;
    case ICON_WIFI:
        arc(c, x, y + 7, 13, 220, 320, 2, ink); arc(c, x, y + 7, 8, 220, 320, 2, ink);
        disc(c, x, y + 7, 1, ink); break;
    case ICON_TERMINAL:
        L(-10, -7, 10, -7); L(10, -7, 10, 7); L(10, 7, -10, 7); L(-10, 7, -10, -7);
        L(-7, -3, -3, 0); L(-3, 0, -7, 3); L(0, 3, 6, 3); break;
    case ICON_MOTION:
        L(-11, 0, -5, 0); L(-5, 0, -2, -8); L(-2, -8, 3, 8); L(3, 8, 6, 0); L(6, 0, 11, 0); break;
    case ICON_SPARK:
        L(0, -10, 3, -3); L(3, -3, 10, 0); L(10, 0, 3, 3); L(3, 3, 0, 10); L(0, 10, -3, 3);
        L(-3, 3, -10, 0); L(-10, 0, -3, -3); L(-3, -3, 0, -10); break;
    case ICON_APPS:
        for (int dy = -8; dy <= 8; dy += 8)
            for (int dx = -8; dx <= 8; dx += 8)
                disc(c, x + dx, y + dy, 2, ink);
        break;
    case ICON_BATTERY:
        L(-10, -5, 8, -5); L(8, -5, 8, 5); L(8, 5, -10, 5); L(-10, 5, -10, -5);
        L(11, -2, 11, 2); rect(c, x - 7, y - 2, 12, 5, ink); break;
    case ICON_PHOTO:
        L(-10, -8, 10, -8); L(10, -8, 10, 8); L(10, 8, -10, 8); L(-10, 8, -10, -8);
        L(-9, 6, -4, 0); L(-4, 0, 0, 4); L(0, 4, 5, -2); L(5, -2, 9, 5);
        disc(c, x - 5, y - 4, 1, ink); break;
    case ICON_CLOCK:
        arc(c, x, y, 10, 0, 360, 2, ink); L(0, -5, 0, 0); L(0, 0, 4, 3); break;
    case ICON_COUNT:
        L(-10, 0, 0, 0); L(-5, -5, -5, 5); L(4, 0, 11, 0); break;
    case ICON_COIN:
        arc(c, x, y, 10, 0, 360, 2, ink); L(-3, -4, 0, -7); L(0, -7, 0, 6); break;
    case ICON_HOME:
        L(-11, 0, 0, -10); L(0, -10, 11, 0); L(-8, -2, -8, 9); L(8, -2, 8, 9);
        L(-8, 9, 8, 9); L(-2, 9, -2, 3); L(-2, 3, 2, 3); L(2, 3, 2, 9); break;
    case ICON_LOCK:
        roundrect(c, x - 8, y - 1, 16, 12, 2, 2, ink);
        arc(c, x, y - 1, 5, 180, 360, 2, ink);
        disc(c, x, y + 4, 1, bg); break;
    }
#undef L
}

static void icon_button(canvas_t *c, int x, int y, int d, icon_t kind, uint16_t bg, uint16_t fg)
{
    disc(c, x + d / 2, y + d / 2, d / 2, bg);
    icon(c, x + d / 2, y + d / 2, kind, fg, bg);
}

static void capsule(canvas_t *c, int x, int y, int w, int h, const char *title,
                    const char *sub, uint16_t bg, uint16_t fg)
{
    roundrect(c, x, y, w, h, h / 2, h / 2, bg);
    int size = 22;
    while (size > 12 && text_width(&font_ui, title, size) > w - 13) --size;
    center(c, x + w / 2, sub ? y + 10 : y + (h - size) / 2, title, size, fg);
    if (sub) center(c, x + w / 2, y + h - 22, sub, 15, fg);
}

static void edge(canvas_t *c, const char *title, uint16_t bg, uint16_t ink)
{
    roundrect(c, 24, 377, 412, 63, 23, 34, bg);
    center(c, 230, 396, title, 24, ink);
}

static void format_clock(const opal_ui_model_t *m, char clock[6])
{
    if (m->clock[0] >= '0' && m->clock[0] <= '9' && m->clock[2] == ':') {
        memcpy(clock, m->clock, 5);
        clock[5] = '\0';
    } else memcpy(clock, "--:--", 6);
}

static void head(canvas_t *c, const opal_ui_model_t *m, const char *title)
{
    char clock[6];
    format_clock(m, clock);
    center(c, 230, 12, clock, 16, SOFT);
    icon_button(c, 24, 41, 50, ICON_BACK, SURFACE, WHITE);
    center(c, 230, 55, title, 29, WHITE);
}

static void progress(canvas_t *c, int x, int y, int w, unsigned amount, unsigned whole)
{
    const int width = whole ? (int)((unsigned)w * amount / whole) : 0;
    roundrect(c, x, y, w, 10, 5, 5, HIGHER);
    if (width) roundrect(c, x, y, min(width, w), 10, 5, 5, BLUE);
}

typedef struct { const char *title, *sub; icon_t glyph; } ui_row_t;

static void rows(canvas_t *c, int y, int height, const ui_row_t *content, unsigned count, bool more)
{
    const bool compact = height < 54;
    const int icon_size = compact ? 36 : 44;
    for (unsigned i = 0; i < count; ++i, y += height + 5) {
        roundrect(c, 32, y, 396, height, i == 0 ? 29 : 10, i + 1 == count ? 29 : 10, SURFACE);
        icon_button(c, 48, y + (height - icon_size) / 2, icon_size, content[i].glyph, BLUE, BLUE_TEXT);
        text(c, 105, y + (content[i].sub ? (compact ? 6 : 12) : (height - 22) / 2),
             content[i].title, compact ? 19 : 23, WHITE);
        if (content[i].sub) text(c, 105, y + (compact ? 27 : 43), content[i].sub, compact ? 14 : 15, SOFT);
        if (more) icon(c, 398, y + height / 2, ICON_NEXT, SOFT, SURFACE);
    }
}

static void feedback(canvas_t *c, const opal_ui_model_t *m, int y)
{
    const char *p = m->message;
    if (!strstr(p, "ESP_ERR") && !strstr(p, "ESP_FAIL")) return;
    center(c, 230, y, p, 14, LOCK_TEXT);
}

static bool pin_used_by_tf(const opal_ui_model_t *m, unsigned pin)
{
    return m->tf_enabled && pin >= 6 && pin <= 8;
}

static void pin_name(char *out, size_t n, unsigned pin)
{
    snprintf(out, n, "FREE%u", pin);
}

static void pin_label(char *out, size_t n, unsigned pin)
{
    snprintf(out, n, "FREE%u / GPIO%d", pin, opal_tools_gpio_number(pin));
}

static bool pin_owned(const opal_ui_model_t *m, unsigned pin, uint8_t mask)
{
    return pin >= 1 && pin <= sizeof(m->pin_owner) && (mask & (1u << (pin - 1))) != 0;
}

static void home(canvas_t *c, const opal_ui_model_t *m)
{
    char clock[6], battery[12];
    format_clock(m, clock);
    if (m->battery_present && m->battery_percent >= 0)
        snprintf(battery, sizeof(battery), "%d%%", clamp(m->battery_percent, 0, 100));
    else snprintf(battery, sizeof(battery), "%s", m->usb_present ? "USB" : "—");
    center(c, 230, 11, "OPAL", 15, SOFT);
    number(c, 230, 34, clock, 52, WHITE);
    disc(c, 230, 221, 129, RING);
    disc(c, 230, 221, 112, RING_IN);
    arc(c, 230, 221, 139, 198, 342, 7, HIGHER);
    const int power = m->battery_present ? clamp(m->battery_percent, 0, 100) : 0;
    arc(c, 230, 221, 139, 198, 198 + 144 * power / 100, 7, BLUE);
    portrait(c, 113, 102, 234, false);
    roundrect(c, 28, 32, 105, 43, 21, 21, BLUE);
    number(c, 80, 44, battery, 18, BLUE_TEXT);
    icon_button(c, 382, 24, 50, ICON_SETTINGS, SURFACE, WHITE);
    capsule(c, 151, 334, 158, 42, "雷姆", NULL, TONAL, BLUE);
    if (m->active_pwm_pin || m->gpio_output_mask || m->power_enabled_mask)
        center(c, 358, 358, "输出中", 14, SOFT);
    capsule(c, 24, 387, 259, 58, "打开工具台", NULL, BLUE, BLUE_TEXT);
    capsule(c, 292, 387, 144, 58, "设备", NULL, TONAL, BLUE);
}

static void tools(canvas_t *c, const opal_ui_model_t *m)
{
    static const ui_row_t contents[] = {
        {"I²C", "扫描与寄存器读写", ICON_SCAN},
        {"GPIO", "输入与电平输出", ICON_PIN},
        {"PWM", "频率与占空比", ICON_WAVE},
        {"UART 串口", "发送与接收", ICON_TERMINAL},
        {"实验室", "电源、TF 与传感器", ICON_LAB},
    };
    head(c, m, "工具台");
    rows(c, 103, 61, contents, 5, true);
}

static void i2c_setup(canvas_t *c, const opal_ui_model_t *m)
{
    char sda[12], scl[12];
    pin_name(sda, sizeof(sda), m->sda_pin);
    pin_name(scl, sizeof(scl), m->scl_pin);
    head(c, m, "I²C 总线");
    center(c, 230, 113, "外部总线 · 3.3 V", 19, SOFT);
    number(c, 230, 148, m->fast_i2c ? "400 kHz" : "100 kHz", 64, BLUE);
    capsule(c, 78, 231, 142, 49, "100 kHz", NULL, m->fast_i2c ? SURFACE : BLUE, m->fast_i2c ? SOFT : BLUE_TEXT);
    capsule(c, 239, 231, 142, 49, "400 kHz", NULL, m->fast_i2c ? BLUE : SURFACE, m->fast_i2c ? BLUE_TEXT : SOFT);
    capsule(c, 24, 296, 203, 64, sda, pin_used_by_tf(m, m->sda_pin) ? "SDA · TF 占用" : "SDA", HIGHER, WHITE);
    capsule(c, 233, 296, 203, 64, scl, pin_used_by_tf(m, m->scl_pin) ? "SCL · TF 占用" : "SCL", HIGHER, WHITE);
    feedback(c, m, 362);
    const bool available = !pin_used_by_tf(m, m->sda_pin) && !pin_used_by_tf(m, m->scl_pin);
    edge(c, available ? "连接并扫描" : "请重新选择引脚", available ? BLUE : SURFACE, available ? BLUE_TEXT : LOCK_TEXT);
}

static void pins(canvas_t *c, const opal_ui_model_t *m, unsigned chosen, int y)
{
    for (unsigned i = 0; i < 8; ++i) {
        const unsigned pin = i + 1;
        const int col = i < 4 ? 28 : 237;
        const int row = y + (int)(i % 4) * 53;
        const bool tf_locked = pin_used_by_tf(m, pin);
        const bool locked = tf_locked ||
            (m->page == OPAL_UI_GPIO_PICK && !opal_pin_can_gpio(pin, m->tf_enabled, m->pin_owner));
        const uint16_t fg = locked ? LOCK_TEXT : pin == chosen ? BLUE : WHITE;
        const uint16_t bg = locked ? LOCK : pin == chosen ? BLUE_LOW : SURFACE;
        char title[12], right[14];
        pin_name(title, sizeof(title), pin);
        snprintf(right, sizeof(right), "%d", opal_tools_gpio_number(pin));
        roundrect(c, col, row, 195, 48, 23, 23, bg);
        text(c, col + 17, row + 14, title, 18, fg);
        text(c, col + 122, row + 15, right, 17, fg);
        if (tf_locked)
            icon(c, col + 167, row + 24, ICON_LOCK, fg, bg);
        else if (pin_owned(m, pin, m->gpio_output_mask) || pin_owned(m, pin, m->gpio_input_mask))
            capsule(c, col + 147, row + 10, 39, 27, m->pin_level[i] ? "H" : "L", NULL, TRACK, WHITE);
        else if (m->pin_owner[i] == OPAL_PIN_DAP)
            text(c, col + 150, row + 15, "SWD", 15, fg);
        else if (m->pin_owner[i] == OPAL_PIN_UART)
            text(c, col + 150, row + 15, "UART", 15, fg);
        else if (m->pin_owner[i] == OPAL_PIN_PWM)
            text(c, col + 150, row + 15, "~", 15, fg);
        else if (m->pin_owner[i] == OPAL_PIN_I2C)
            text(c, col + 150, row + 15, "I²C", 15, fg);
    }
}

static void pin_picker(canvas_t *c, const opal_ui_model_t *m, bool i2c)
{
    const char *title = i2c ? (m->pick_scl ? "选择 SCL" : "选择 SDA") : "选择引脚";
    const unsigned chosen = i2c ? (m->pick_scl ? m->scl_pin : m->sda_pin) : m->pin;
    head(c, m, title);
    center(c, 230, 107, "点按引脚 · TF 占用不可选", 18, SOFT);
    pins(c, m, chosen, 144);
    center(c, 230, 370, "选择后不会自动输出", 17, SOFT);
}

static unsigned found_address(const opal_ui_model_t *m, unsigned expected)
{
    unsigned index = 0;
    for (unsigned address = 8; address < 0x78; ++address) {
        if (!(m->found[address / 8] & (1u << (address % 8)))) continue;
        if (index++ == expected) return address;
    }
    return 0;
}

static bool scan_done(const opal_ui_model_t *m)
{
    return !m->scanning && m->i2c_ready && m->scan_next >= 0x78;
}

#include "opal_loading_sprites.inc"

static void draw_loader(canvas_t *c, const opal_ui_model_t *m, unsigned id, int x, int y)
{
    const int phase = m->loading_phase;
    const int lift = (phase <= 7 ? phase : 14 - phase) / 2;
    loading_sprite(c, id, x, y - lift, 15);
}

static void scan(canvas_t *c, const opal_ui_model_t *m)
{
    char band[40], score[24], tip[52];
    const unsigned done = (unsigned)clamp((int)m->scan_next - 8, 0, 112);
    snprintf(band, sizeof(band), "0x08–0x77 · %u kHz", m->fast_i2c ? 400u : 100u);
    if (m->scanning) {
        snprintf(score, sizeof(score), "%u / 112", done);
        snprintf(tip, sizeof(tip), "正在探测 0x%02X", m->scan_next);
    } else {
        snprintf(score, sizeof(score), "%02u", m->found_count);
        snprintf(tip, sizeof(tip), scan_done(m) ? "发现 %u 个响应地址" : "已记录 %u 个响应地址", m->found_count);
    }
    head(c, m, "扫描总线");
    center(c, 230, 111, band, 19, SOFT);
    if (m->scanning) {
        number(c, 162, 156, score, 48, BLUE);
        draw_loader(c, m, OPAL_LOADER_I2C, 308, 145);
    } else number(c, 230, 150, score, 65, BLUE);
    center(c, 230, 234, tip, 21, WHITE);
    progress(c, 53, 277, 354, done, 112);
    unsigned page = (unsigned)min(m->found_page, m->found_count ? (m->found_count - 1) / 3 : 0);
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned address = found_address(m, page * 3 + i);
        char label[12] = "—";
        if (address) snprintf(label, sizeof(label), "0x%02X", address);
        capsule(c, 30 + (int)i * 134, 299, 126, 46, label, NULL, address ? BLUE_LOW : SURFACE, address ? BLUE : MUTED);
    }
    if (!m->scanning && m->found_count > 3) {
        capsule(c, 49, 348, 60, 26, "‹", NULL, HIGHER, WHITE);
        capsule(c, 351, 348, 60, 26, "›", NULL, HIGHER, WHITE);
        snprintf(score, sizeof(score), "%u / %u", page + 1, ((unsigned)m->found_count + 2) / 3);
        center(c, 230, 352, score, 15, SOFT);
    } else feedback(c, m, 349);
    edge(c, m->scanning ? "停止扫描" : "寄存器读写", m->scanning || !m->i2c_ready ? HIGHER : BLUE,
         m->scanning || !m->i2c_ready ? WHITE : BLUE_TEXT);
}

static const char *const reg_fields[] = {"设备地址", "寄存器", "写入值"};

static void i2c_register(canvas_t *c, const opal_ui_model_t *m)
{
    const unsigned values[] = {m->address, m->reg, m->value};
    head(c, m, "寄存器读写");
    char hex[16];
    for (unsigned i = 0; i < 3; ++i) {
        snprintf(hex, sizeof(hex), "0x%02X", values[i]);
        capsule(c, 24 + (int)i * 140, 112, 132, 69, hex, reg_fields[i], BLUE_LOW, BLUE);
    }
    snprintf(hex, sizeof(hex), "0x%02X", m->value);
    number(c, 230, 223, m->register_valid ? hex : "—", 72, m->register_valid ? BLUE : MUTED);
    center(c, 230, 303, m->register_valid ? "读取成功 · 1 字节" : "等待读取 · 1 字节", 20, SOFT);
    feedback(c, m, 347);
    capsule(c, 24, 378, 201, 63, "读取", NULL, BLUE, BLUE_TEXT);
    capsule(c, 233, 378, 203, 63, "写入", NULL, SURFACE, BLUE);
}

static const char hex_digits[] = "0123456789ABCDEF";

enum { HEX_LEFT = 24, HEX_TOP = 188, HEX_COLUMN = 105, HEX_ROW = 49, HEX_W = 96, HEX_H = 44 };

static void hex_keypad(canvas_t *c, bool enabled)
{
    for (unsigned i = 0; i < 16; ++i) {
        const char key[] = {hex_digits[i], '\0'};
        capsule(c, HEX_LEFT + (int)(i % 4) * HEX_COLUMN, HEX_TOP + (int)(i / 4) * HEX_ROW,
                HEX_W, HEX_H, key, NULL, HIGHER, enabled ? WHITE : MUTED);
    }
}

static void i2c_edit(canvas_t *c, const opal_ui_model_t *m)
{
    char hex[20];
    head(c, m, reg_fields[m->edit_field]);
    snprintf(hex, sizeof(hex), "0x%02X", m->edit_value);
    number(c, 230, 108, hex, 48, BLUE);
    center(c, 230, 162, m->edit_field ? "范围 0x00–0xFF" : "7 位设备地址 · 0x08–0x77", 16, SOFT);
    hex_keypad(c, true);
    capsule(c, 24, 391, 132, 51, "退格", NULL, SURFACE, WHITE);
    capsule(c, 164, 391, 132, 51, "清空", NULL, SURFACE, WHITE);
    const bool allowed = m->edit_field || (m->edit_value >= 8 && m->edit_value < 0x78);
    capsule(c, 304, 391, 132, 51, "确定", NULL, allowed ? BLUE : SURFACE, allowed ? BLUE_TEXT : MUTED);
}

static void confirm_pair(canvas_t *c, const char *label)
{
    capsule(c, 24, 378, 201, 63, "取消", NULL, SURFACE, WHITE);
    capsule(c, 233, 378, 203, 63, label, NULL, BLUE, BLUE_TEXT);
}

static void i2c_confirm(canvas_t *c, const opal_ui_model_t *m)
{
    char value[16], details[64];
    snprintf(value, sizeof(value), "0x%02X", m->value);
    snprintf(details, sizeof(details), "设备 0x%02X · 寄存器 0x%02X", m->address, m->reg);
    head(c, m, "确认写入");
    number(c, 230, 126, value, 86, BLUE);
    center(c, 230, 245, details, 20, WHITE);
    center(c, 230, 294, "写入 1 字节可能改变设备状态", 17, SOFT);
    confirm_pair(c, "确认写入");
}

static void gpio(canvas_t *c, const opal_ui_model_t *m)
{
    char state[52];
    const bool output = pin_owned(m, m->pin, m->gpio_output_mask);
    const bool input = pin_owned(m, m->pin, m->gpio_input_mask);
    const bool unavailable = pin_used_by_tf(m, m->pin);
    if (unavailable) snprintf(state, sizeof(state), "FREE%u · TF 占用", m->pin);
    else if (output) snprintf(state, sizeof(state), "FREE%u · %s电平输出", m->pin, m->pin_level[m->pin - 1] ? "高" : "低");
    else if (input) snprintf(state, sizeof(state), "FREE%u · 输入中", m->pin);
    else if (m->tf_enabled) snprintf(state, sizeof(state), "TF 卡通讯中 · FREE6–8 已占用");
    else snprintf(state, sizeof(state), "选择引脚后再应用电平");
    head(c, m, "GPIO");
    center(c, 230, 106, state, 18, m->tf_enabled ? LOCK_TEXT : SOFT);
    pins(c, m, m->pin, 144);
    if (output) center(c, 230, 362, "退出页面后保持输出，直至释放", 16, SOFT);
    else feedback(c, m, 361);
    const uint16_t off = unavailable ? MUTED : WHITE;
    capsule(c, 24, 391, 127, 51, "输入", NULL, SURFACE, off);
    capsule(c, 158, 391, 127, 51, output ? "释放" : "输出", NULL, unavailable ? SURFACE : BLUE, unavailable ? MUTED : BLUE_TEXT);
    capsule(c, 292, 391, 144, 51, "TF 卡", NULL, HIGHER, WHITE);
}

static void gpio_level(canvas_t *c, const opal_ui_model_t *m)
{
    char pin[20], sub[45];
    snprintf(pin, sizeof(pin), "GPIO %d", opal_tools_gpio_number(m->pin));
    snprintf(sub, sizeof(sub), "FREE%u · 请检查外接电路", m->pin);
    head(c, m, "选择电平");
    number(c, 230, 125, pin, 64, BLUE);
    center(c, 230, 218, sub, 20, SOFT);
    capsule(c, 24, 289, 201, 73, "输出低", "0 V", HIGHER, WHITE);
    capsule(c, 233, 289, 203, 73, "输出高", "3.3 V 逻辑", BLUE, BLUE_TEXT);
    edge(c, "取消", SURFACE, WHITE);
}

static void gpio_confirm(canvas_t *c, const opal_ui_model_t *m)
{
    char pin[20], sub[42];
    snprintf(pin, sizeof(pin), "GPIO %d", opal_tools_gpio_number(m->pin));
    snprintf(sub, sizeof(sub), "FREE%u · %s电平", m->pin, m->output_high ? "高" : "低");
    head(c, m, "确认输出");
    number(c, 230, 128, pin, 66, BLUE);
    center(c, 230, 226, sub, 24, WHITE);
    center(c, 230, 276, m->output_high ? "确认外接设备支持 3.3 V 逻辑" : "确认目标引脚可拉低至 0 V", 18, SOFT);
    confirm_pair(c, "应用输出");
}

static void gpio_state(canvas_t *c, const opal_ui_model_t *m)
{
    char pin[32];
    pin_label(pin, sizeof(pin), m->pin);
    const bool output = pin_owned(m, m->pin, m->gpio_output_mask);
    const bool input = pin_owned(m, m->pin, m->gpio_input_mask);
    const bool active = output || input;
    head(c, m, output ? "GPIO 输出" : "GPIO 输入");
    number(c, 230, 143, active ? (m->pin_level[m->pin - 1] ? "HIGH" : "LOW") : "—", 86, BLUE);
    center(c, 230, 254, pin, 22, WHITE);
    center(c, 230, 298, output ? "退出页面后保持输出，直至释放" :
           input ? "输入采样，不驱动引脚" : "引脚当前未连接", 17, SOFT);
    feedback(c, m, 342);
    edge(c, active ? "释放引脚" : "返回引脚图", BLUE, BLUE_TEXT);
}

static void freq_label(char *out, size_t len, uint32_t hz)
{
    if (hz >= 1000U && hz % 1000U == 0U) snprintf(out, len, "%lu kHz", (unsigned long)hz / 1000U);
    else snprintf(out, len, "%lu Hz", (unsigned long)hz);
}

static bool pwm_same(const opal_ui_model_t *m)
{
    return m->active_pwm_pin == m->pin && m->active_pwm_requested_hz == m->pwm_hz &&
           m->active_pwm_duty == m->duty;
}

static bool pwm_can_apply(const opal_ui_model_t *m)
{
    return !pwm_same(m) && opal_pin_can_gpio(m->pin, m->tf_enabled, m->pin_owner);
}

static void pwm(canvas_t *c, const opal_ui_model_t *m)
{
    char percent[18], freq[22], pin[36], status[64];
    const bool can_apply = pwm_can_apply(m);
    snprintf(percent, sizeof(percent), "%u%%", m->duty);
    freq_label(freq, sizeof(freq), m->pwm_hz);
    pin_label(pin, sizeof(pin), m->pin);
    head(c, m, "PWM");
    disc(c, 230, 207, 111, SURFACE);
    arc(c, 230, 207, 101, 143, 397, 10, HIGHER);
    arc(c, 230, 207, 101, 143, 143 + 254 * m->duty / 100, 10, BLUE);
    number(c, 230, 156, percent, 67, BLUE);
    capsule(c, 115, 224, 230, 47, freq, NULL, HIGHER, BLUE);
    icon(c, 321, 247, ICON_NEXT, SOFT, HIGHER);
    progress(c, 66, 292, 328, m->duty, 100);
    disc(c, 66 + 328 * m->duty / 100, 297, 9, BLUE);
    capsule(c, 96, 313, 268, 44, pin, NULL, HIGHER, WHITE);
    if (!strncmp(m->message, "PWM:", 4) &&
        (strstr(m->message, "ESP_ERR") || strstr(m->message, "ESP_FAIL"))) {
        feedback(c, m, 358);
    } else if (m->active_pwm_pin) {
        freq_label(freq, sizeof(freq), m->active_pwm_hz);
        snprintf(status, sizeof(status), "输出中 · FREE%u · %s / %u%%", m->active_pwm_pin, freq, m->active_pwm_duty);
        center(c, 230, 359, status, 14, BLUE);
    } else if (!can_apply) {
        center(c, 230, 357, pin_used_by_tf(m, m->pin) ? "TF 占用 · 请选择其他引脚" :
               "引脚已占用 · 请选择其他引脚", 14, LOCK_TEXT);
    }
    else feedback(c, m, 358);
    if (m->active_pwm_pin) {
        capsule(c, 24, 378, 201, 63, "释放输出", NULL, TONAL, BLUE);
        capsule(c, 233, 378, 203, 63, "应用 PWM", NULL,
                can_apply ? BLUE : HIGHER, can_apply ? BLUE_TEXT : MUTED);
    } else {
        edge(c, "应用 PWM", can_apply ? BLUE : HIGHER, can_apply ? BLUE_TEXT : MUTED);
    }
}

static void pwm_confirm(canvas_t *c, const opal_ui_model_t *m)
{
    char freq[24], details[64];
    freq_label(freq, sizeof(freq), m->pwm_hz);
    snprintf(details, sizeof(details), "FREE%u · GPIO%d · 占空比 %u%%", m->pin,
             opal_tools_gpio_number(m->pin), m->duty);
    head(c, m, "确认 PWM 输出");
    int size = 65;
    while (size > 27 && text_width(&font_numeric, freq, size) > 410) --size;
    number(c, 230, 134, freq, size, BLUE);
    center(c, 230, 227, details, 21, WHITE);
    center(c, 230, 283, "离开页面后继续输出，直至释放", 17, SOFT);
    const bool can_apply = pwm_can_apply(m);
    capsule(c, 24, 378, 201, 63, "取消", NULL, SURFACE, WHITE);
    capsule(c, 233, 378, 203, 63, "应用 PWM", NULL,
            can_apply ? BLUE : HIGHER, can_apply ? BLUE_TEXT : MUTED);
}

static void device(canvas_t *c, const opal_ui_model_t *m)
{
    char percent[14], sub[80];
    int battery = clamp(m->battery_percent, 0, 100);
    if (m->battery_present && m->battery_percent >= 0)
        snprintf(percent, sizeof(percent), "%d%%", battery);
    else snprintf(percent, sizeof(percent), "--");
    if (m->battery_present) {
        snprintf(sub, sizeof(sub), "%u.%02u V · %s", m->battery_mv / 1000u,
                 (m->battery_mv % 1000u) / 10u,
                 m->charging ? "充电中" : m->usb_present ? "USB 已插入" : "USB 未插入");
    } else snprintf(sub, sizeof(sub), "%s", m->usb_present ? "USB 供电" : "电池状态不可用");
    head(c, m, "设备状态");
    arc(c, 230, 196, 84, 180, 360, 10, HIGHER);
    if (m->battery_present && m->battery_percent >= 0)
        arc(c, 230, 196, 84, 180, 180 + 180 * battery / 100, 10, BLUE);
    int size = 52;
    while (size > 32 && text_width(&font_numeric, percent, size) > 138) --size;
    number(c, 230, 145, percent, size, BLUE);
    center(c, 230, 222, sub, 19, SOFT);
    const ui_row_t list[] = {
        {"板载器件", "触摸、RTC、电源与 IMU", ICON_INFO},
        {"TF 卡", m->tf_enabled ? "通讯开启" : "通讯关闭", ICON_CARD},
        {"运行诊断", "显示、内存和引脚占用", ICON_TERMINAL},
    };
    rows(c, 251, 60, list, 3, true);
}

static void sensors(canvas_t *c, const opal_ui_model_t *m)
{
    const ui_row_t list[] = {
        {"CST820", m->touch_ready ? "触摸 · 在线" : "触摸 · 不可用", ICON_INFO},
        {"AXP2101", m->pmic_ready ? "电源管理 · 在线" : "电源管理 · 不可用", ICON_BOLT},
        {"PCF85063A", m->rtc_ready ? "实时时钟 · 在线" : "实时时钟 · 不可用", ICON_INFO},
        {"BMI270", m->imu_live ? "姿态采样 · 在线" : m->imu_ready ? "已识别芯片" : "传感器 · 不可用", ICON_MOTION},
    };
    head(c, m, "板载器件");
    rows(c, 106, 77, list, 4, false);
    icon(c, 398, 390, ICON_NEXT, SOFT, SURFACE);
}

static void diag_card(canvas_t *c, int x, int y, const char *title, const char *value)
{
    roundrect(c, x, y, 201, 86, 22, 22, SURFACE);
    center(c, x + 100, y + 12, title, 17, SOFT);
    int size = 30;
    while (size > 18 && text_width(&font_numeric, value, size) > 176) --size;
    number(c, x + 100, y + 39, value, size, BLUE);
}

static void diagnostics(canvas_t *c, const opal_ui_model_t *m)
{
    char label[36];
    head(c, m, "运行诊断");
    if (m->pet_rate_tenths) {
        snprintf(label, sizeof(label), "%lu.%lu fps", (unsigned long)m->pet_rate_tenths / 10U,
                 (unsigned long)m->pet_rate_tenths % 10U);
    } else snprintf(label, sizeof(label), "--");
    diag_card(c, 24, 105, "雷姆待机帧率", label);
    if (m->pet_draw_us) {
        snprintf(label, sizeof(label), "%lu.%lu ms", (unsigned long)m->pet_draw_us / 1000U,
                 (unsigned long)(m->pet_draw_us / 100U) % 10U);
    } else snprintf(label, sizeof(label), "--");
    diag_card(c, 235, 105, "单帧绘制时间", label);
    if (m->pet_infer_us) {
        snprintf(label, sizeof(label), "%lu us", (unsigned long)m->pet_infer_us);
    } else snprintf(label, sizeof(label), "--");
    diag_card(c, 24, 200, "动作计算", label);
    snprintf(label, sizeof(label), "%lu", (unsigned long)m->draw_errors);
    diag_card(c, 235, 200, "绘制失败次数", label);
    snprintf(label, sizeof(label), "%lu KiB", (unsigned long)m->psram_largest / 1024U);
    diag_card(c, 24, 295, "最大连续 PSRAM", label);
    snprintf(label, sizeof(label), "%lu KiB", (unsigned long)m->dma_largest / 1024U);
    diag_card(c, 235, 295, "最大连续 DMA", label);
    const uint32_t seconds = m->uptime_s;
    roundrect(c, 24, 390, 412, 52, 22, 22, BLUE_LOW);
    snprintf(label, sizeof(label), "TE / DMA 失败    %lu / %lu",
             (unsigned long)m->te_timeouts, (unsigned long)m->dma_timeouts);
    center(c, 230, 397, label, 17, BLUE);
    snprintf(label, sizeof(label), "%lu:%02lu:%02lu  ·  引脚 %u / 8", (unsigned long)seconds / 3600U,
             (unsigned long)(seconds / 60U) % 60U, (unsigned long)seconds % 60U, m->active_io_count);
    center(c, 230, 421, label, 14, SOFT);
}

static const uint16_t sleep_options[] = {0, 30, 60, 120};

static void settings(canvas_t *c, const opal_ui_model_t *m)
{
    const ui_row_t list[] = {
        {"显示", "亮度与自动息屏", ICON_SETTINGS},
        {"声光反馈", "音量、音调与心跳灯", ICON_BOLT},
        {"TF 卡通讯", m->tf_enabled ? "开启" : "关闭 · 手动启用", ICON_CARD},
        {"按键帮助", "实体键的常用操作", ICON_INFO},
        {"雷姆开屏", "重播启动动画", ICON_SPARK},
    };
    head(c, m, "设置");
    rows(c, 103, 61, list, 5, true);
}

static void brightness_tile(canvas_t *c, const opal_ui_model_t *m)
{
    char value[12];
    const int brightness = clamp(m->brightness, 8, 255);
    const unsigned level = (brightness * 100U + 127U) / 255U;
    snprintf(value, sizeof(value), "%u%%", level);
    roundrect(c, 32, 104, 396, 144, 28, 28, SURFACE);
    text(c, 55, 127, "屏幕亮度", 21, WHITE);
    number(c, 230, 153, value, 50, BLUE);
    progress(c, 60, 210, 340, brightness - 8U, 247U);
    disc(c, 60 + 340 * (brightness - 8) / 247, 215, 10, BLUE);
}

static void display_settings(canvas_t *c, const opal_ui_model_t *m)
{
    char value[12];
    head(c, m, "显示");
    brightness_tile(c, m);
    text(c, 36, 266, "自动息屏", 21, SOFT);
    for (unsigned i = 0; i < sizeof(sleep_options) / sizeof(sleep_options[0]); ++i) {
        const uint16_t timing = sleep_options[i];
        if (timing) snprintf(value, sizeof(value), "%u 秒", timing);
        else snprintf(value, sizeof(value), "关闭");
        const bool selected = m->auto_sleep_s == timing;
        capsule(c, (i & 1U) ? 234 : 32, i < 2 ? 299 : 369, 194, 60, value, NULL,
                selected ? BLUE : TONAL, selected ? BLUE_TEXT : BLUE);
    }
}

static void quick_settings(canvas_t *c, const opal_ui_model_t *m)
{
    head(c, m, "快速设置");
    brightness_tile(c, m);
    capsule(c, 32, 268, 194, 66, m->sound ? "音效开" : "静音", NULL,
            m->sound ? BLUE : TONAL, m->sound ? BLUE_TEXT : BLUE);
    capsule(c, 234, 268, 194, 66, "设备", NULL, TONAL, BLUE);
    capsule(c, 32, 345, 194, 66, "TF 卡通讯", NULL, TONAL, BLUE);
    capsule(c, 234, 345, 194, 66, "设置", NULL, TONAL, BLUE);
}

static void tf_settings(canvas_t *c, const opal_ui_model_t *m)
{
    char capacity[32], statistics[48];
    head(c, m, "TF 卡通讯");
    if (m->tf_loading) draw_loader(c, m, OPAL_LOADER_TF, 194, 116);
    else icon_button(c, 191, 113, 78, ICON_CARD, TONAL, BLUE);
    center(c, 230, 213, m->tf_mounted ? "已挂载" : m->tf_card_online ? "已识别卡" :
           m->tf_loading ? "正在识别" : m->tf_enabled ?
           (m->tf_error[0] ? "通讯失败" : "正在识别") : "通讯关闭", 28, WHITE);
    if (m->tf_card_online) {
        const uint64_t mib = m->tf_capacity_bytes >> 20;
        if (mib >= 1024) snprintf(capacity, sizeof(capacity), "%lu.%lu GiB", (unsigned long)(mib / 1024),
                                  (unsigned long)(mib % 1024 * 10 / 1024));
        else snprintf(capacity, sizeof(capacity), "%lu MiB", (unsigned long)mib);
        snprintf(statistics, sizeof(statistics), "%s · %lu%s 项", capacity,
                 (unsigned long)m->tf_root_entries, m->tf_root_count_complete ? "" : "+");
        center(c, 230, 271, m->tf_mounted ? statistics : capacity, 21, BLUE);
    } else if (m->tf_enabled) center(c, 230, 271,
                                    m->tf_error[0] ? "关闭通讯后重试" : "等待识别 TF 卡", 19, SOFT);
    else center(c, 230, 271, "插入 TF 卡后手动开启", 19, SOFT);
    if (m->tf_error[0]) center(c, 230, 322, m->tf_error, 16, LOCK_TEXT);
    else center(c, 230, 322, m->tf_enabled ? "关闭通讯后再取卡" : "插拔检测不改变引脚状态", 16, SOFT);
    edge(c, m->tf_enabled ? "关闭通讯" : "开启通讯", BLUE, BLUE_TEXT);
}

static void feedback_slider(canvas_t *c, int y, const char *title, const char *current,
                            unsigned progress_value, unsigned progress_max)
{
    roundrect(c, 24, y, 412, 75, 20, 20, SURFACE);
    text(c, 46, y + 12, title, 20, WHITE);
    text(c, 412 - text_width(&font_ui, current, 19), y + 13, current, 19, BLUE);
    progress_value = (unsigned)min(progress_value, progress_max);
    progress(c, 48, y + 50, 364, progress_value, progress_max);
    disc(c, 48 + 364 * progress_value / progress_max, y + 55, 8, BLUE);
}

static void feedback_settings(canvas_t *c, const opal_ui_model_t *m)
{
    char value[20];
    head(c, m, "声光反馈");
    capsule(c, 349, 41, 87, 50, m->sound ? "音效开" : "静音", NULL,
            m->sound ? BLUE : SURFACE, m->sound ? BLUE_TEXT : SOFT);
    snprintf(value, sizeof(value), "%u%%", m->sound_volume);
    feedback_slider(c, 107, "音量", value, m->sound_volume, 100);
    snprintf(value, sizeof(value), "%u Hz", m->sound_hz);
    feedback_slider(c, 191, "音调", value, (unsigned)clamp(m->sound_hz - 400, 0, 3600), 3600);
    snprintf(value, sizeof(value), "%u%%", m->heartbeat_level);
    feedback_slider(c, 275, "心跳灯亮度", value, m->heartbeat_level, 100);
    edge(c, "试听音效", BLUE, BLUE_TEXT);
}

static void shortcuts(canvas_t *c, const opal_ui_model_t *m)
{
    static const ui_row_t list[] = {
        {"BOOT 长按 2 秒", "返回雷姆主页", ICON_BACK},
        {"BOOT 单击", "计数器 +1 · 息屏时点亮", ICON_PIN},
        {"BOOT 双击", "其他页面重播雷姆开屏", ICON_SPARK},
        {"电源键单击", "点亮或关闭屏幕", ICON_BOLT},
    };
    head(c, m, "按键帮助");
    rows(c, 108, 76, list, 4, false);
}

static void imu_dashboard(canvas_t *c, const opal_ui_model_t *m)
{
    char value[48];
    head(c, m, "惯性传感器");
    if (m->imu_live && m->imu_angles_valid) {
        snprintf(value, sizeof(value), "俯仰 %+d°   横滚 %+d°", m->pitch_deg, m->roll_deg);
        center(c, 230, 110, value, 18, BLUE);
    } else
        center(c, 230, 110, m->imu_live ? "BMI270 · 加速度" : "BMI270 · 暂不可用", 18, SOFT);
    for (unsigned axis = 0; axis < 3; ++axis) {
        const char name[] = {(char)('X' + axis), '\0'};
        const int y = 145 + (int)axis * 66;
        roundrect(c, 24, y, 412, 59, 18, 18, SURFACE);
        text(c, 44, y + 12, name, 22, WHITE);
        if (m->imu_live && m->imu_valid)
            snprintf(value, sizeof(value), "%+d mg", m->accel_mg[axis]);
        else snprintf(value, sizeof(value), "—");
        text(c, 412 - text_width(&font_ui, value, 18), y + 13, value, 18, BLUE);
        roundrect(c, 75, y + 40, 332, 8, 4, 4, HIGHER);
        const int middle = 241;
        if (m->imu_live && m->imu_valid) {
            const int offset = clamp(m->accel_mg[axis], -2000, 2000) * 166 / 2000;
            roundrect(c, middle + min(0, offset), y + 40, max(1, abs(offset)), 8, 4, 4, BLUE);
        }
        rect(c, middle - 1, y + 39, 3, 10, SOFT);
    }
    center(c, 230, 348, m->imu_live && m->imu_valid ? "重力方向与运动加速度" :
           m->imu_live ? "等待有效采样" : "传感器当前不可用", 15, SOFT);
    edge(c, "打开 3D 照片", BLUE, BLUE_TEXT);
}

static const char *const uart_presets[] = {"00", "55", "AT + CR LF"};
enum { UART_PRESET_X = 24, UART_PRESET_Y = 330, UART_PRESET_STEP = 105, UART_PRESET_W = 97 };
static const uint16_t power_presets[OPAL_UI_POWER_RAILS][5] = {
    {1200, 1800, 2500, 3000, 3300},
    {800, 1000, 1200, 1500, 1800},
};

uint32_t opal_ui_uart_baud(const opal_ui_model_t *m)
{
    return m->uart_baud;
}

uint16_t opal_ui_power_target_mv(const opal_ui_model_t *m)
{
    const unsigned rail = m->power_rail;
    if (rail >= OPAL_UI_POWER_RAILS || m->power_select[rail] >= sizeof(*power_presets) / sizeof(**power_presets))
        return 0;
    return power_presets[rail][m->power_select[rail]];
}

static void choice(canvas_t *c, int x, int y, int w, int h, const char *title,
                   const char *sub, bool selected, bool available)
{
    capsule(c, x, y, w, h, title, sub, selected ? BLUE : SURFACE,
            selected ? BLUE_TEXT : available ? WHITE : MUTED);
}

static void uart_page(canvas_t *c, const opal_ui_model_t *m)
{
    head(c, m, "UART 串口");
    center(c, 230, 101, "TX FREE1  ·  RX FREE2  ·  3.3 V  ·  8N1", 17, SOFT);
    char baud[32], baud_hint[52];
    const unsigned long rate = m->uart_open ? m->uart_active_baud : m->uart_baud;
    snprintf(baud, sizeof(baud), "%lu baud", rate);
    if (m->uart_open && m->uart_active_baud != m->uart_baud)
        snprintf(baud_hint, sizeof(baud_hint), "设定 %lu · 关闭后修改", (unsigned long)m->uart_baud);
    else snprintf(baud_hint, sizeof(baud_hint), "%s", m->uart_open ? "关闭后修改" : "点按修改波特率");
    capsule(c, 24, 130, 412, 83, baud, baud_hint, m->uart_open ? SURFACE : BLUE_LOW, BLUE);
    if (!m->uart_open) icon(c, 408, 171, ICON_NEXT, SOFT, BLUE_LOW);

    char totals[52];
    snprintf(totals, sizeof(totals), "RX %lu B   ·   TX %lu B",
             (unsigned long)m->uart_rx_total, (unsigned long)m->uart_tx_total);
    if (!strncmp(m->message, "uart term", 9) &&
        (strstr(m->message, "ESP_ERR") || strstr(m->message, "ESP_FAIL"))) feedback(c, m, 227);
    else center(c, 230, 227, totals, 15, SOFT);
    roundrect(c, 24, 251, 412, 70, 19, 19, SURFACE);
    const unsigned count = min(m->uart_rx_length, OPAL_UI_UART_RX_BYTES);
    if (count) {
        char hex[OPAL_UI_UART_RX_BYTES * 3];
        char ascii[OPAL_UI_UART_RX_BYTES + 1];
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t byte = m->uart_rx[i];
            hex[i * 3] = hex_digits[byte >> 4];
            hex[i * 3 + 1] = hex_digits[byte & 15];
            hex[i * 3 + 2] = ' ';
            ascii[i] = byte >= 32 && byte <= 126 ? (char)byte : '.';
        }
        hex[count * 3 - 1] = ascii[count] = '\0';
        center(c, 230, 263, hex, 18, WHITE);
        center(c, 230, 290, ascii, 15, SOFT);
    } else {
        center(c, 230, 274, m->uart_faulted ? "串口错误" : "暂无接收数据", 18,
               m->uart_faulted ? BLUE : SOFT);
    }
    for (int i = 0; i < (int)(sizeof(uart_presets) / sizeof(*uart_presets)); ++i)
        choice(c, UART_PRESET_X + i * UART_PRESET_STEP, UART_PRESET_Y, UART_PRESET_W, 40,
               uart_presets[i], NULL, m->uart_preset == i, true);
    choice(c, UART_PRESET_X + 3 * UART_PRESET_STEP, UART_PRESET_Y, UART_PRESET_W, 40,
           "自定义", NULL, false, true);
    choice(c, 24, 378, 201, 63, m->uart_open ? "关闭串口" : "开启串口", NULL, !m->uart_open, true);
    choice(c, 233, 378, 203, 63, "发送所选数据", NULL, m->uart_open && !m->uart_faulted,
           m->uart_open && !m->uart_faulted);
}

enum { RATE_KEY_X = 24, RATE_KEY_Y = 185, RATE_KEY_DX = 140, RATE_KEY_DY = 48, RATE_KEY_W = 132, RATE_KEY_H = 44 };
static const char *const rate_keys[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "清空", "0", "删除"};

static bool rate_valid(const opal_ui_model_t *m)
{
    if (m->rate_edit_uart)
        return m->rate_edit_value >= OPAL_UART_BAUD_MIN && m->rate_edit_value <= OPAL_UART_BAUD_MAX;
    return m->rate_edit_value >= OPAL_PWM_FREQ_MIN && m->rate_edit_value <= OPAL_PWM_FREQ_MAX;
}

static void rate_page(canvas_t *c, const opal_ui_model_t *m)
{
    char value[24], limits[40];
    const char *unit = m->rate_edit_uart ? "baud" : "Hz";
    const bool valid = rate_valid(m);
    head(c, m, m->rate_edit_uart ? "UART 波特率" : "PWM 频率");
    if (m->rate_edit_value) snprintf(value, sizeof(value), "%lu", (unsigned long)m->rate_edit_value);
    else snprintf(value, sizeof(value), "--");
    snprintf(limits, sizeof(limits), "%u–%u %s",
             m->rate_edit_uart ? OPAL_UART_BAUD_MIN : OPAL_PWM_FREQ_MIN,
             m->rate_edit_uart ? OPAL_UART_BAUD_MAX : OPAL_PWM_FREQ_MAX, unit);
    roundrect(c, 24, 103, 412, 73, 23, 23, SURFACE);
    number(c, 230, 106, value, 44, valid ? BLUE : SOFT);
    center(c, 230, 155, limits, 15, SOFT);
    for (int i = 0; i < (int)(sizeof(rate_keys) / sizeof(*rate_keys)); ++i) {
        capsule(c, RATE_KEY_X + i % 3 * RATE_KEY_DX, RATE_KEY_Y + i / 3 * RATE_KEY_DY,
                RATE_KEY_W, RATE_KEY_H, rate_keys[i], NULL, i == 9 || i == 11 ? HIGHER : SURFACE, WHITE);
    }
    edge(c, "确认", valid ? BLUE : HIGHER, valid ? BLUE_TEXT : MUTED);
}

#include "opal_ui_freqcalc.inc"

static bool uart_packet_sendable(const opal_ui_model_t *m)
{
    return m->uart_open && !m->uart_faulted && !m->uart_tx_half &&
           m->uart_tx_length > 0 && m->uart_tx_length <= OPAL_UI_UART_TX_BYTES;
}

static void uart_packet_preview(canvas_t *c, const opal_ui_model_t *m)
{
    if (!m->uart_tx_length && !m->uart_tx_half) {
        center(c, 230, 116, "00–FF", 23, MUTED);
        return;
    }
    enum { BYTES_PER_LINE = 8 };
    const unsigned total = min(m->uart_tx_length, OPAL_UI_UART_TX_BYTES);
    const unsigned cells = total + (m->uart_tx_half && total < OPAL_UI_UART_TX_BYTES);
    for (unsigned start = 0; start < cells; start += BYTES_PER_LINE) {
        const unsigned end = min(start + BYTES_PER_LINE, cells);
        char row[BYTES_PER_LINE * 3];
        unsigned used = 0;
        for (unsigned i = start; i < end; ++i) {
            if (used) row[used++] = ' ';
            if (i < total) {
                row[used++] = hex_digits[m->uart_tx_bytes[i] >> 4];
                row[used++] = hex_digits[m->uart_tx_bytes[i] & 15];
            } else {
                row[used++] = hex_digits[m->uart_tx_nibble & 15];
                row[used++] = '_';
            }
        }
        row[used] = '\0';
        center(c, 230, 106 + (int)(start / BYTES_PER_LINE) * 23, row, 18, WHITE);
    }
}

static void uart_packet_page(canvas_t *c, const opal_ui_model_t *m)
{
    const bool has_draft = m->uart_tx_length || m->uart_tx_half;
    const bool send = uart_packet_sendable(m);
    const char *state = m->uart_faulted ? "串口错误" : !m->uart_open ? "串口未开启" :
                        m->uart_tx_half ? "输入未完成" : "输入 1–16 字节";
    head(c, m, "自定义 HEX");
    roundrect(c, 24, 99, 412, 57, 18, 18, SURFACE);
    uart_packet_preview(c, m);
    center(c, 230, 164, state, 16, SOFT);
    hex_keypad(c, m->uart_tx_length < OPAL_UI_UART_TX_BYTES);
    choice(c, 24, 391, 132, 51, "退格", NULL, false, has_draft);
    choice(c, 164, 391, 132, 51, "清空", NULL, false, has_draft);
    choice(c, 304, 391, 132, 51, "发送", NULL, send, send);
}

static void power_page(canvas_t *c, const opal_ui_model_t *m)
{
    static const char *const rail_labels[] = {"DCDC3 · H8.12", "DCDC4 · H8.11"};
    const unsigned selected = min(m->power_rail, OPAL_UI_POWER_RAILS - 1);
    const unsigned selected_bit = 1U << selected;
    const bool enabled = (m->power_enabled_mask & selected_bit) != 0;
    const bool valid = (m->power_valid_mask & selected_bit) != 0;
    head(c, m, "可编程电源");
    for (int rail = 0; rail < OPAL_UI_POWER_RAILS; ++rail) {
        const unsigned bit = 1U << rail;
        const char *label = "读取不可用";
        char readback[25];
        if (m->power_valid_mask & bit) {
            label = "输出关闭";
            if (m->power_enabled_mask & bit) {
                snprintf(readback, sizeof(readback), "%u mV · 已开启", (unsigned)m->power_mv[rail]);
                label = readback;
            }
        }
        choice(c, 24 + rail * 209, 108, 203, 65, rail_labels[rail], label,
               selected == (unsigned)rail, true);
    }
    char voltage[15];
    snprintf(voltage, sizeof(voltage), "%u mV",
             enabled && valid ? (unsigned)m->power_mv[selected] : (unsigned)opal_ui_power_target_mv(m));
    number(c, 230, 193, voltage, 42, BLUE);
    center(c, 230, 253, enabled ? "当前设定 · 关闭后可调整" : "选择输出电压", 17, SOFT);
    for (int i = 0; i < 5; ++i) {
        char millivolts[8];
        snprintf(millivolts, sizeof(millivolts), "%u", (unsigned)power_presets[selected][i]);
        choice(c, 24 + i * 83, 292, 80, 52, millivolts, NULL,
               !enabled && m->power_select[selected] == i, !enabled);
    }
    edge(c, enabled ? "关闭输出" : valid ? "检查并开启" : "电源不可用",
         enabled || valid ? BLUE : SURFACE, enabled || valid ? BLUE_TEXT : MUTED);
}

static void power_confirm(canvas_t *c, const opal_ui_model_t *m)
{
    const unsigned selected = min(m->power_rail, OPAL_UI_POWER_RAILS - 1);
    char voltage[15];
    snprintf(voltage, sizeof(voltage), "%u mV", (unsigned)opal_ui_power_target_mv(m));
    head(c, m, "确认开启输出");
    icon_button(c, 192, 115, 76, ICON_BOLT, SURFACE, BLUE);
    number(c, 230, 216, voltage, 54, BLUE);
    center(c, 230, 288, selected ? "DCDC4 · H8.11" : "DCDC3 · H8.12", 20, WHITE);
    center(c, 230, 328, "请确认连接设备允许此电压", 18, SOFT);
    choice(c, 24, 378, 201, 63, "取消", NULL, false, true);
    const unsigned bit = 1U << selected;
    const bool allowed = (m->power_valid_mask & bit) && !(m->power_enabled_mask & bit);
    choice(c, 233, 378, 203, 63, "确认开启", NULL, allowed, allowed);
}

static void lab(canvas_t *c, const opal_ui_model_t *m, bool more)
{
    static const ui_row_t main[] = {
        {"可编程电源", "DCDC3 / DCDC4", ICON_BOLT},
        {"TF 卡通讯", "手动开启 · FAT", ICON_CARD},
        {"惯性传感器", "BMI270 · 实时数据", ICON_MOTION},
        {"更多硬件", "串口与声光", ICON_LAB},
    };
    static const ui_row_t extra[] = {
        {"UART 串口", "3.3 V · 发送与接收", ICON_TERMINAL},
        {"灯效与蜂鸣", "音量、音调与心跳灯", ICON_SPARK},
    };
    head(c, m, more ? "更多硬件" : "实验室");
    rows(c, more ? 108 : 104, more ? 93 : 77, more ? extra : main, more ? 2u : 4u, true);
    if (more) {
        roundrect(c, 32, 306, 396, 82, 26, 26, SURFACE);
        icon_button(c, 48, 325, 44, ICON_WIFI, HIGHER, MUTED);
        text(c, 105, 323, "无线连接", 22, MUTED);
        text(c, 105, 354, "Wi-Fi / BLE · 待接入", 15, MUTED);
    }
}

enum { PET_HAIR_TOP = 102, PET_HAIR_END = 248, PET_HAIR_LEFT = 107, PET_HAIR_RIGHT = 227 };

typedef struct {
    const uint8_t *colors;
    unsigned first, count;
} pet_patch_line_t;

static pet_patch_line_t pet_patch_line(const opal_pet_hd_t *atlas, unsigned id, unsigned y)
{
    pet_patch_line_t line = {0};
    if (id) line.colors = opal_pet_hd_patch_row(atlas, id, y, &line.first, &line.count);
    return line;
}

static bool pet_face_patch_matches(unsigned pose, unsigned patch)
{
    if (!patch) return false;
    if (pose == OPAL_PET_HD_NEUTRAL) return patch <= 47 || patch - 84U < 3U;
    if (pose < OPAL_PET_HD_LOOK_LEFT || pose > OPAL_PET_HD_LOOK_DOWN) return false;
    const unsigned base = 48 + (pose - OPAL_PET_HD_LOOK_LEFT) * 4;
    const unsigned brow = 64 + (pose - OPAL_PET_HD_LOOK_LEFT) * 2;
    const unsigned mouth = 72 + (pose - OPAL_PET_HD_LOOK_LEFT) * 3;
    return patch - base < 4 || patch - brow < 2 || patch - mouth < 3;
}

static const opal_pet_hd_t *pet_patch_atlas(const opal_pet_hd_view_t *view, unsigned patch, bool projected)
{
    if (!projected) return pet_face_patch_matches(view->pose, patch) ? view->atlas : NULL;
    if (!view->gaze_atlas || view->pose < OPAL_PET_HD_LOOK_LEFT || view->pose > OPAL_PET_HD_LOOK_DOWN)
        return NULL;
    const unsigned direction = patch - opal_pet_hd_cross_gaze_slot(view->pose, view->halfway, 0);
    return direction < 4 && direction != view->pose - OPAL_PET_HD_LOOK_LEFT ? view->gaze_atlas : NULL;
}

static inline uint16_t pet_patch_color(pet_patch_line_t patch, unsigned x, uint16_t base)
{
    const unsigned pixel = x - patch.first;
    if (pixel >= patch.count) return base;
    const uint8_t *p = patch.colors + pixel * 2;
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint16_t pet_face_color(const pet_patch_line_t row[6], unsigned x,
                                      uint16_t base, const opal_ui_pet_motion_t *motion)
{
    if (row[4].count && x - row[4].first < row[4].count)
        base = blend(base, pet_patch_color(row[4], x, base), motion->gaze_mix);
    if (row[5].count && x - row[5].first < row[5].count)
        base = blend(base, pet_patch_color(row[5], x, base), motion->brow_mix);
    if (row[0].count || row[1].count) {
        const uint16_t eye = pet_patch_color(row[0], x, base);
        const uint16_t next = pet_patch_color(row[1], x, base);
        if (eye != next || eye != base)
            return motion->eye_mix ? blend(eye, next, motion->eye_mix) : eye;
    }
    const uint16_t mouth = pet_patch_color(row[2], x, base);
    return motion->mouth_mix ? blend(mouth, pet_patch_color(row[3], x, base), motion->mouth_mix) : mouth;
}

static inline uint16_t pet_half_pixel(uint16_t a, uint16_t b)
{
    a = __builtin_bswap16(a);
    b = __builtin_bswap16(b);
    const uint16_t sum = ((a & 0xF7DEU) >> 1) + ((b & 0xF7DEU) >> 1) + (a & b & 0x0821U);
    return __builtin_bswap16(sum);
}

static bool pet_native_face_row(const opal_pet_hd_view_t *view, unsigned row,
                                uint16_t *target, const uint16_t *colors, unsigned first, unsigned end,
                                const pet_patch_line_t face[6], unsigned face_first, unsigned face_end,
                                const opal_ui_pet_motion_t *motion)
{
    unsigned count;
    const uint8_t *runs = opal_pet_hd_alpha_runs(view->atlas, view->pose, row, &count);
    if (!runs) return false;

    unsigned x = 0;
    for (unsigned i = 0; i < count && x < end; ++i) {
        const unsigned token = runs[i];
        if (token < 128U) {
            x += token + 1U;
            continue;
        }
        const bool opaque = token < 240U;
        const unsigned next = x + (opaque ? token - 127U : 1U);
        const unsigned a = max(x, first), b = min(next, end);
        if (a < b && opaque) {
            const unsigned overlay_first = max(a, face_first);
            const unsigned overlay_end = min(b, face_end);
            if (overlay_first >= overlay_end) {
                memcpy(target + a - first, colors + a, (b - a) * sizeof(*target));
            } else {
                if (a < overlay_first)
                    memcpy(target + a - first, colors + a, (overlay_first - a) * sizeof(*target));
                for (unsigned j = overlay_first; j < overlay_end; ++j)
                    target[j - first] = pet_face_color(face, j, colors[j], motion);
                if (overlay_end < b)
                    memcpy(target + overlay_end - first, colors + overlay_end, (b - overlay_end) * sizeof(*target));
            }
        } else if (a < b) {
            const uint16_t base = colors[a];
            const uint16_t color = a >= face_first && a < face_end ?
                                   pet_face_color(face, a, base, motion) : base;
            target[a - first] = blend(target[a - first], color, token - 239U);
        }
        x = next;
    }
    return true;
}

/* Full gesture poses already carry their face and head angle. Keep their
 * renderer out of the blend and subpixel path used by autonomous motion. */
static void pet_art_hd_keyframe(canvas_t *c, const opal_ui_model_t *m, int x, int y, int width)
{
    const opal_pet_hd_view_t view = m->pet_hd;
    const int x0 = max(0, x), x1 = min(WIDTH, x + width);
    const int y0 = max(c->first, y), y1 = min(c->end, y + width);
    if (x0 >= x1 || y0 >= y1) return;

    const unsigned step = (OPAL_PET_HD_SIZE << 16) / (unsigned)width;
    unsigned last_row = OPAL_PET_HD_SIZE, patch_x = 0, patch_width = 0;
    const uint8_t *patch = NULL;
    const unsigned eyelid = m->pet_pose == OPAL_PET_HD_CLOSED ? OPAL_PET_HD_PATCH_BLINK : m->pet_patch;
    const int hair = m->pet_hair / OPAL_UI_PET_HAIR_UNITS;
    const bool eye_matches = pet_face_patch_matches(view.pose, eyelid);
    const bool mouth_matches = pet_face_patch_matches(view.pose, m->pet_mouth);
    if (width == OPAL_PET_HD_SIZE && !hair && !eye_matches && !mouth_matches) {
        for (int dy = y0; dy < y1; ++dy) {
            const unsigned row = (unsigned)(dy - y);
            const uint16_t *colors = (const uint16_t *)view.pixels + row * OPAL_PET_HD_SIZE;
            uint16_t *target = c->pixels + (dy - c->first) * WIDTH + x0;
            /* An empty overlay range leaves opaque RLE spans on the copy path. */
            if (!pet_native_face_row(&view, row, target, colors, x0 - x, x1 - x,
                                     NULL, OPAL_PET_HD_SIZE, 0, NULL)) return;
        }
        return;
    }
    uint8_t alpha[OPAL_PET_HD_SIZE];
    for (int dy = y0; dy < y1; ++dy) {
        const unsigned row = ((unsigned)(dy - y) * step) >> 16;
        if (row != last_row) {
            if (!opal_pet_hd_alpha_row(view.atlas, view.pose, row, alpha)) return;
            patch = eye_matches ?
                opal_pet_hd_patch_row(view.atlas, eyelid, row, &patch_x, &patch_width) : NULL;
            if (!patch && mouth_matches)
                patch = opal_pet_hd_patch_row(view.atlas, m->pet_mouth, row, &patch_x, &patch_width);
            last_row = row;
        }
        const uint16_t *colors = (const uint16_t *)view.pixels + row * OPAL_PET_HD_SIZE;
        const int weight = clamp(min((int)row - PET_HAIR_TOP, PET_HAIR_END - (int)row), 0, 42);
        const int shift = hair * weight / 42;
        unsigned source = (unsigned)(x0 - x) * step;
        uint16_t *target = c->pixels + (dy - c->first) * WIDTH + x0;
        for (int dx = x0; dx < x1; ++dx, source += step, ++target) {
            unsigned sx = source >> 16;
            if (shift && (sx < 107 || sx > 227)) {
                const int edge = clamp(max(107 - (int)sx, (int)sx - 227), 0, 34);
                sx = (unsigned)clamp((int)sx - shift * edge / 34, 0, OPAL_PET_HD_SIZE - 1);
            }
            const unsigned opacity = alpha[sx];
            if (!opacity) continue;
            uint16_t color = colors[sx];
            if (patch && sx - patch_x < patch_width) {
                const unsigned i = (sx - patch_x) * 2;
                color = (uint16_t)(patch[i] | ((uint16_t)patch[i + 1] << 8));
            }
            *target = opacity == 15 ? color : blend(*target, color, opacity);
        }
    }
}

static void pet_sample_native_hair(uint16_t *target, unsigned first, unsigned end,
                                   const uint16_t *source_row_pixels, const uint8_t *alpha,
                                   const pet_patch_line_t face[6], unsigned face_first, unsigned face_end,
                                   const opal_ui_pet_motion_t *motion, int hair_shift, bool sample_half)
{
    for (unsigned x = first; x < end; ++x, ++target) {
        const int edge = min(max(PET_HAIR_LEFT - (int)x, (int)x - PET_HAIR_RIGHT), 34);
        const int sample_x = clamp((int)x * 2 - hair_shift * edge / 34, 0, (OPAL_PET_HD_SIZE - 1) * 2);
        const unsigned sx = (unsigned)sample_x >> 1;
        const bool between = sample_half && (sample_x & 1) && sx + 1 < OPAL_PET_HD_SIZE;
        const unsigned left = alpha[sx], right = between ? alpha[sx + 1] : 0;
        if (!(left | right)) continue;
        unsigned opacity = left;
        uint16_t color = source_row_pixels[sx];
        if (sx >= face_first && sx < face_end) color = pet_face_color(face, sx, color, motion);
        if (between) {
            uint16_t next = source_row_pixels[sx + 1];
            if (sx + 1 >= face_first && sx + 1 < face_end)
                next = pet_face_color(face, sx + 1, next, motion);
            if (right) color = left ? pet_half_pixel(color, next) : next;
            opacity = (left + right + 1U) >> 1;
        }
        *target = opacity == 15 ? color : blend(*target, color, opacity);
    }
}

static void pet_art_hd_continuous(canvas_t *c, const opal_ui_model_t *m, int x, int y, int width)
{
    const opal_pet_hd_view_t view = m->pet_hd;
    const int x0 = max(0, x), x1 = min(WIDTH, x + width);
    const int y0 = max(c->first, y), y1 = min(c->end, y + width);
    if (x0 >= x1 || y0 >= y1) return;

    const unsigned step = (OPAL_PET_HD_SIZE << 16) / (unsigned)width;
    const unsigned eye = m->pet_pose == OPAL_PET_HD_CLOSED ? OPAL_PET_HD_PATCH_BLINK : m->pet_patch;
    opal_ui_pet_motion_t motion = m->pet_motion;
    if (m->pet_pose == OPAL_PET_HD_CLOSED) motion.eye_mix = 0;
    const bool sample_half = m->pet_action == OPAL_PET_NONE || motion.tactile;
    unsigned last_row = OPAL_PET_HD_SIZE, face_first = OPAL_PET_HD_SIZE, face_end = 0;
    const unsigned requests[] = {eye, motion.eye_mix ? motion.next_eye : 0, m->pet_mouth,
                                 motion.mouth_mix ? motion.next_mouth : 0, motion.gaze_mix ? motion.gaze_patch : 0,
                                 motion.brow_mix ? motion.brow_patch : 0};
    unsigned patches[6];
    const opal_pet_hd_t *gaze_atlas = pet_patch_atlas(&view, requests[4], motion.projected_gaze);
    for (unsigned i = 0; i < sizeof(patches) / sizeof(patches[0]); ++i) {
        const bool available = i == 4 ? gaze_atlas != NULL : pet_face_patch_matches(view.pose, requests[i]);
        patches[i] = available ? requests[i] : 0;
    }
    pet_patch_line_t face[6] = {0};
    uint8_t alpha[OPAL_PET_HD_SIZE];
    for (int dy = y0; dy < y1; ++dy) {
        const unsigned source_row = ((unsigned)(dy - y) * step) >> 16;
        const int y_weight = clamp(min((int)source_row - PET_HAIR_TOP, PET_HAIR_END - (int)source_row), 0, 42);
        const int hair_shift = m->pet_hair * y_weight * 2 / (42 * OPAL_UI_PET_HAIR_UNITS);
        const bool native = width == OPAL_PET_HD_SIZE && !hair_shift;
        if (source_row != last_row) {
            if (!native && !opal_pet_hd_alpha_row(view.atlas, view.pose, source_row, alpha)) return;
            face_first = OPAL_PET_HD_SIZE;
            face_end = 0;
            for (unsigned i = 0; i < sizeof(face) / sizeof(face[0]); ++i) {
                face[i] = pet_patch_line(i == 4 ? gaze_atlas : view.atlas, patches[i], source_row);
                if (!face[i].count) continue;
                if (face[i].first < face_first) face_first = face[i].first;
                if (face[i].first + face[i].count > face_end) face_end = face[i].first + face[i].count;
            }
            last_row = source_row;
        }
        const uint16_t *source_row_pixels = (const uint16_t *)view.pixels + source_row * OPAL_PET_HD_SIZE;
        /* The crown is anchored. Move only the outer, lower hair, tapering
         * the displacement where the bob meets the cheeks and shoulders. */
        unsigned source = (unsigned)(x0 - x) * step;
        uint16_t *target = c->pixels + (dy - c->first) * WIDTH + x0;
        if (native) {
            if (!pet_native_face_row(&view, source_row, target, source_row_pixels,
                                     x0 - x, x1 - x, face, face_first, face_end, &motion)) return;
            continue;
        }
        if (width == OPAL_PET_HD_SIZE) {
            unsigned count;
            const uint8_t *runs = opal_pet_hd_alpha_runs(view.atlas, view.pose, source_row, &count);
            if (!runs) return;
            unsigned transparent_left = 0, transparent_right = 0;
            for (unsigned i = 0; i < count && runs[i] < 128U; ++i)
                transparent_left += runs[i] + 1U;
            if (transparent_left == OPAL_PET_HD_SIZE) continue;
            for (unsigned i = count; i && runs[i - 1U] < 128U; --i)
                transparent_right += runs[i - 1U] + 1U;

            /* Include both interpolation taps even at the maximum displacement. */
            const int magnitude = abs(hair_shift);
            const int pad = magnitude / 2 + 1;
            const int first = max(x0 - x, (int)transparent_left - pad);
            const int end = min(x1 - x, OPAL_PET_HD_SIZE - (int)transparent_right + pad);
            if (first >= end) continue;

            /* Integer displacement truncates to zero across the cheeks. */
            const int margin = 33 / magnitude;
            const int center_first = clamp(PET_HAIR_LEFT - margin, first, end);
            const int center_end = clamp(PET_HAIR_RIGHT + 1 + margin, first, end);
            uint16_t *visible = target + (x + first - x0);
            if (center_first < center_end &&
                !pet_native_face_row(&view, source_row, visible + (center_first - first), source_row_pixels,
                                     center_first, center_end, face, face_first, face_end, &motion)) return;
            pet_sample_native_hair(visible, first, center_first, source_row_pixels, alpha,
                                   face, face_first, face_end, &motion, hair_shift, sample_half);
            pet_sample_native_hair(visible + (center_end - first), center_end, end, source_row_pixels, alpha,
                                   face, face_first, face_end, &motion, hair_shift, sample_half);
            continue;
        }
        for (int dx = x0; dx < x1; ++dx, source += step, ++target) {
            int sample_x = (int)(source >> 16) * 2;
            const unsigned original_x = (unsigned)sample_x >> 1;
            if (original_x >= OPAL_PET_HD_SIZE) continue;
            if (hair_shift && (original_x < 107 || original_x > 227)) {
                const int x_weight = clamp(max(107 - (int)original_x, (int)original_x - 227), 0, 34);
                sample_x = clamp(sample_x - hair_shift * x_weight / 34, 0, (OPAL_PET_HD_SIZE - 1) * 2);
            }
            const unsigned sx = (unsigned)sample_x >> 1;
            const bool between = sample_half && (sample_x & 1) && sx + 1 < OPAL_PET_HD_SIZE;
            const unsigned left = alpha[sx], right = between ? alpha[sx + 1] : 0;
            if (!(left | right)) continue;
            unsigned opacity = left;
            uint16_t color = source_row_pixels[sx];
            if (sx >= face_first && sx < face_end) color = pet_face_color(face, sx, color, &motion);
            if (between) {
                uint16_t next = source_row_pixels[sx + 1];
                if (sx + 1 >= face_first && sx + 1 < face_end)
                    next = pet_face_color(face, sx + 1, next, &motion);
                if (right) color = left ? pet_half_pixel(color, next) : next;
                opacity = (left + right + 1U) >> 1;
            }
            *target = opacity == 15 ? color : blend(*target, color, opacity);
        }
    }
}

static bool pet_uses_continuous(const opal_ui_model_t *m)
{
    const opal_ui_pet_motion_t motion = m->pet_motion;
    return motion.gaze_mix || motion.eye_mix || motion.mouth_mix || motion.brow_mix ||
           (m->pet_hair && (m->pet_action == OPAL_PET_NONE || motion.tactile));
}

static void pet_art_geometry(const opal_ui_model_t *m, int *left, int *top, int *width)
{
    *width = (m->pet_hd.pixels ? (int)OPAL_PET_HD_SIZE : 315) + clamp(m->pet_scale, -20, 12);
    *left = 230 - *width / 2 + clamp(m->pet_dx, -24, 24);
    *top = 214 - *width / 2 + clamp(m->pet_dy, -24, 24);
}

bool opal_ui_pet_eye_hit(const opal_ui_model_t *m, uint16_t x, uint16_t y)
{
    if (!m || m->page != OPAL_UI_IDLE) return false;

    int left, top, width;
    pet_art_geometry(m, &left, &top, &width);
    const int dx = (int)x - left, dy = (int)y - top;
    if ((unsigned)dx >= (unsigned)width || (unsigned)dy >= (unsigned)width) return false;

    int ex, ey, rx, ry;
    if (m->pet_hd.pixels) {
        /* Iris centers measured in the 320px approved R30 atlas. Half and
         * outer views round to the same position for each direction. */
        static const uint8_t eye_centers[][2] = {{198, 165}, {197, 165}, {199, 165},
                                                 {198, 164}, {198, 166}};
        const unsigned pose = m->pet_hd.pose;
        unsigned index = 0;
        if (pose != OPAL_PET_HD_NEUTRAL) {
            if (pose < OPAL_PET_HD_LOOK_LEFT || pose > OPAL_PET_HD_LOOK_DOWN) return false;
            index = pose - OPAL_PET_HD_LOOK_LEFT + 1U;
        }
        const unsigned step = (OPAL_PET_HD_SIZE << 16) / (unsigned)width;
        ex = (int)(((unsigned)dx * step) >> 16) - eye_centers[index][0];
        ey = (int)(((unsigned)dy * step) >> 16) - eye_centers[index][1];
        rx = 18;
        ry = ey < 0 ? 18 : 15;
    } else {
        ex = dx * UI_PORTRAIT_SIZE / width - 146;
        ey = dy * UI_PORTRAIT_SIZE / width - 122;
        rx = 14;
        ry = ey < 0 ? 14 : 12;
    }
    return ex * ex * ry * ry + ey * ey * rx * rx <= rx * rx * ry * ry;
}

static void pet_art(canvas_t *c, const opal_ui_model_t *m)
{
    int x, y, width;
    pet_art_geometry(m, &x, &y, &width);
    if (m->pet_hd.pixels) {
        if (pet_uses_continuous(m)) pet_art_hd_continuous(c, m, x, y, width);
        else pet_art_hd_keyframe(c, m, x, y, width);
        return;
    }
    portrait(c, x, y, width, m->pet_pose == OPAL_PET_HD_CLOSED);
}

static void pet_spark(canvas_t *c, int x, int y, int size, uint16_t color)
{
    line(c, x - size, y, x + size, y, 1, color);
    line(c, x, y - size, x, y + size, 1, color);
    disc(c, x, y, max(2, size / 3), color);
}

static void pet_reaction(canvas_t *c, const opal_ui_model_t *m)
{
    const unsigned intensity = min(m->pet_effect, 15);
    if (!intensity) return;
    const uint16_t color = blend(RING, BLUE, intensity);
    const uint16_t accent = blend(RING, BLUE, (intensity + 1) / 2);
    const int size = (int)intensity / 3 + 3;
    switch ((opal_pet_action_t)m->pet_action) {
    case OPAL_PET_TAP:
        pet_spark(c, 365, 146, size, color);
        break;
    case OPAL_PET_DOUBLE_TAP:
        pet_spark(c, 359, 137, size, color);
        pet_spark(c, 389, 168, size / 2 + 2, accent);
        break;
    case OPAL_PET_HOLD:
        arc(c, 230, 218, 160, 149, 197, 3, color);
        arc(c, 230, 218, 160, 343, 391, 3, color);
        break;
    case OPAL_PET_STROKE:
        disc(c, 100, 137, max(2, size / 2), accent);
        disc(c, 82, 157, max(2, size / 2), color);
        disc(c, 73, 181, 2, accent);
        break;
    case OPAL_PET_FLICK: {
        const int dir = m->pet_dx < 0 ? -1 : 1;
        const int x = dir < 0 ? 63 : 397;
        line(c, x, 155, x - dir * (10 + size), 161, 1, color);
        line(c, x + dir * 6, 172, x - dir * (10 + size), 177, 1, accent);
        line(c, x, 188, x - dir * (10 + size), 191, 1, color);
        break;
    }
    case OPAL_PET_CIRCLE:
        arc(c, 230, 218, 178, 124, 172, 3, color);
        arc(c, 230, 218, 178, 304, 352, 3, color);
        pet_spark(c, 392, 146, size / 2 + 2, accent);
        break;
    default:
        break;
    }
}

#include "opal_pet_backdrop.inc"

static void mascot_backdrop(canvas_t *c)
{
    enum { CX = 230, CY = 218, RADIUS = 154 };
    _Static_assert(sizeof(mascot_disc_dx) == RADIUS + 1, "Unexpected mascot disc table");
    _Static_assert(sizeof(mascot_arc_rows) == MASCOT_ARC_END - MASCOT_ARC_TOP + 1,
                   "Unexpected mascot arc table");
    for (int y = max(CY - RADIUS, c->first); y < min(CY + RADIUS + 1, c->end); ++y) {
        const int dx = mascot_disc_dx[abs(y - CY)];
        span(c, CX - dx, CX + dx + 1, y, RING);
    }
    for (int y = max(MASCOT_ARC_TOP, c->first); y < min(MASCOT_ARC_END, c->end); ++y) {
        const unsigned row = (unsigned)(y - MASCOT_ARC_TOP);
        for (unsigned i = mascot_arc_rows[row]; i < mascot_arc_rows[row + 1]; ++i) {
            const unsigned packed = mascot_arc_spans[i];
            const int x = packed & 511U;
            span(c, x, x + (packed >> 9) + 1, y, BLUE);
        }
    }
}

enum {
    PET_GUIDE_X = 94, PET_GUIDE_Y = 414, PET_GUIDE_W = 272, PET_GUIDE_H = 44,
    PET_GUIDE_ROW_TOP = 106, PET_GUIDE_ROW_STEP = 102, PET_GUIDE_ROW_HEIGHT = 90,
    PET_CATALOG_TOP = 124, PET_CATALOG_STEP = 62, PET_CATALOG_HEIGHT = 54,
    PET_CATALOG_TAB_Y = 73, PET_CATALOG_TAB_STEP = 104, PET_CATALOG_TAB_W = 100,
    PET_CATALOG_TAB_H = 40, PET_CATALOG_GROUPS = 4,
    PET_MAP_ENTRY_X = 362, PET_MAP_ENTRY_Y = 23, PET_MAP_ENTRY_W = 74, PET_MAP_ENTRY_H = 42,
    PET_MAP_ART_X = 126, PET_MAP_ART_Y = 66, PET_MAP_ART_SIZE = 208,
    PET_MAP_CHIP_Y = 282, PET_MAP_CHIP_STEP = 46, PET_MAP_CHIP_W = 100, PET_MAP_CHIP_H = 40,
    PET_MAP_ACTION_Y = 382, PET_MAP_ACTION_H = 56, PET_MAP_ACTION_W = 202,
    PET_MAP_COLS = 4,
};

static const struct {
    const char *title, *detail;
    icon_t icon;
    opal_ui_action_t preview;
} pet_guide_rows[] = {
    {"双击", "双击雷姆，获得点赞", ICON_SPARK, OPAL_UI_PREVIEW_THUMB},
    {"画圈", "顺时针或逆时针，画一整圈", ICON_SCAN, OPAL_UI_PREVIEW_REACH},
    {"安静待机", "放下手指，雷姆会打哈欠", ICON_CLOCK, OPAL_UI_PREVIEW_YAWN},
};

static const uint8_t pet_catalog_groups[PET_CATALOG_GROUPS][5] = {
    {OPAL_INTERACTION_EYE_AVOID, OPAL_INTERACTION_LEFT_SHY, OPAL_INTERACTION_RIGHT_PUFF, OPAL_INTERACTION_NOD},
    {OPAL_INTERACTION_CROWN_SMILE, OPAL_INTERACTION_TILT, OPAL_INTERACTION_RIBBON_LOOK, OPAL_INTERACTION_WAVE},
    {OPAL_INTERACTION_HEART, OPAL_INTERACTION_FIST, OPAL_INTERACTION_POINT, OPAL_INTERACTION_CLAP},
    {OPAL_INTERACTION_UP, OPAL_INTERACTION_DOWN, OPAL_INTERACTION_THUMB, OPAL_INTERACTION_REACH, OPAL_INTERACTION_YAWN},
};

static const ui_row_t pet_catalog_entries[OPAL_INTERACTION_COUNT] = {
    [OPAL_INTERACTION_EYE_AVOID] = {"眨眼躲开", "轻点露出的眼睛", ICON_PHOTO},
    [OPAL_INTERACTION_LEFT_SHY] = {"害羞一笑", "轻点画面左侧脸颊", ICON_SPARK},
    [OPAL_INTERACTION_RIGHT_PUFF] = {"鼓起脸颊", "轻点画面右侧脸颊", ICON_SPARK},
    [OPAL_INTERACTION_NOD] = {"点点头", "轻点下巴", ICON_MOTION},
    [OPAL_INTERACTION_CROWN_SMILE] = {"摸头笑", "轻点头顶", ICON_SPARK},
    [OPAL_INTERACTION_TILT] = {"歪歪头", "轻点画面左侧头发", ICON_MOTION},
    [OPAL_INTERACTION_RIBBON_LOOK] = {"看向发带", "轻点粉色发带", ICON_SCAN},
    [OPAL_INTERACTION_WAVE] = {"挥挥手", "轻点画面右侧肩膀", ICON_WAVE},
    [OPAL_INTERACTION_HEART] = {"比个心", "按住下巴", ICON_SPARK},
    [OPAL_INTERACTION_FIST] = {"握拳打气", "按住画面右侧肩膀", ICON_BOLT},
    [OPAL_INTERACTION_POINT] = {"指一指", "按住粉色发带", ICON_NEXT},
    [OPAL_INTERACTION_CLAP] = {"开心拍手", "按住头顶", ICON_COUNT},
    [OPAL_INTERACTION_UP] = {"向上看", "在脸前向上划", ICON_MOTION},
    [OPAL_INTERACTION_DOWN] = {"向下看", "在脸前向下划", ICON_MOTION},
    [OPAL_INTERACTION_THUMB] = {"点赞", "在雷姆身上快速点两下", ICON_SPARK},
    [OPAL_INTERACTION_REACH] = {"伸出手", "顺时针或逆时针画一整圈", ICON_SCAN},
    [OPAL_INTERACTION_YAWN] = {"打哈欠", "松开手指，安静待一会儿", ICON_CLOCK},
};

static bool pet_has_catalog(const opal_ui_model_t *m)
{
    const uint32_t added = (1U << (OPAL_INTERACTION_DOWN + 1U)) - 2U;
    return (m->pet_preview_mask & added) != 0;
}

static const struct {
    const char *label;
    uint8_t tap, hold;
    uint16_t x, y;
} pet_map_regions[] = {
    {"头顶", OPAL_INTERACTION_CROWN_SMILE, OPAL_INTERACTION_CLAP, 151, 42},
    {"眼睛", OPAL_INTERACTION_EYE_AVOID, OPAL_INTERACTION_NONE, 198, 165},
    {"左脸", OPAL_INTERACTION_LEFT_SHY, OPAL_INTERACTION_NONE, 116, 198},
    {"右脸", OPAL_INTERACTION_RIGHT_PUFF, OPAL_INTERACTION_NONE, 207, 202},
    {"头发", OPAL_INTERACTION_TILT, OPAL_INTERACTION_NONE, 84, 123},
    {"发带", OPAL_INTERACTION_RIBBON_LOOK, OPAL_INTERACTION_POINT, 252, 125},
    {"下巴", OPAL_INTERACTION_NOD, OPAL_INTERACTION_HEART, 161, 235},
    {"右肩", OPAL_INTERACTION_WAVE, OPAL_INTERACTION_FIST, 240, 278},
};

static unsigned pet_map_selected(const opal_ui_model_t *m)
{
    return m->pet_map_region < sizeof(pet_map_regions) / sizeof(pet_map_regions[0]) ? m->pet_map_region : 0;
}

static void pet_touch_map(canvas_t *c, const opal_ui_model_t *m)
{
    const unsigned selected = pet_map_selected(m);
    icon_button(c, 24, 19, 50, ICON_BACK, SURFACE, WHITE);
    center(c, 230, 30, "触摸位置", 29, WHITE);
    disc(c, 230, 169, 102, RING);
    portrait(c, PET_MAP_ART_X, PET_MAP_ART_Y, PET_MAP_ART_SIZE, false);
    const int x = PET_MAP_ART_X + pet_map_regions[selected].x * PET_MAP_ART_SIZE / OPAL_PET_HD_SIZE;
    const int y = PET_MAP_ART_Y + pet_map_regions[selected].y * PET_MAP_ART_SIZE / OPAL_PET_HD_SIZE;
    arc(c, x, y, 11, 0, 360, 5, BLACK);
    arc(c, x, y, 11, 0, 360, 2, BLUE);

    for (unsigned i = 0; i < sizeof(pet_map_regions) / sizeof(pet_map_regions[0]); ++i) {
        const int left = 24 + (int)(i % PET_MAP_COLS) * PET_CATALOG_TAB_STEP;
        const int top = PET_MAP_CHIP_Y + (int)(i / PET_MAP_COLS) * PET_MAP_CHIP_STEP;
        roundrect(c, left, top, PET_MAP_CHIP_W, PET_MAP_CHIP_H, 19, 19, selected == i ? BLUE : SURFACE);
        center(c, left + PET_MAP_CHIP_W / 2, top + 11, pet_map_regions[i].label, 18,
               selected == i ? BLUE_TEXT : SOFT);
    }

    const unsigned actions[] = {pet_map_regions[selected].tap, pet_map_regions[selected].hold};
    const int width = actions[1] ? PET_MAP_ACTION_W : 412;
    for (unsigned i = 0; i < sizeof(actions) / sizeof(actions[0]) && actions[i]; ++i) {
        const int left = 24 + (int)i * (412 - PET_MAP_ACTION_W);
        const bool enabled = (m->pet_preview_mask & (1U << actions[i])) != 0;
        const uint16_t background = enabled ? (i ? BLUE_LOW : BLUE) : SURFACE;
        const uint16_t foreground = enabled ? (i ? BLUE : BLUE_TEXT) : MUTED;
        roundrect(c, left, PET_MAP_ACTION_Y, width, PET_MAP_ACTION_H, 24, 24, background);
        center(c, left + width / 2, PET_MAP_ACTION_Y + 8, pet_catalog_entries[actions[i]].title, 19, foreground);
        center(c, left + width / 2, PET_MAP_ACTION_Y + 32, i ? "主页长按" : "主页轻点", 14, foreground);
    }
}

static void pet_catalog(canvas_t *c, const opal_ui_model_t *m)
{
    static const char *const tabs[PET_CATALOG_GROUPS] = {"脸部", "周围", "按住", "手势"};
    const unsigned selected = m->pet_guide_tab < PET_CATALOG_GROUPS ? m->pet_guide_tab : 0;
    icon_button(c, 24, 19, 50, ICON_BACK, SURFACE, WHITE);
    center(c, 230, 30, "互动指南", 29, WHITE);
    roundrect(c, PET_MAP_ENTRY_X, PET_MAP_ENTRY_Y, PET_MAP_ENTRY_W, PET_MAP_ENTRY_H, 20, 20, BLUE_LOW);
    center(c, PET_MAP_ENTRY_X + PET_MAP_ENTRY_W / 2, PET_MAP_ENTRY_Y + 13, "位置", 17, BLUE);
    for (unsigned i = 0; i < PET_CATALOG_GROUPS; ++i) {
        const int x = 24 + (int)i * PET_CATALOG_TAB_STEP;
        const uint16_t bg = selected == i ? BLUE : SURFACE;
        const uint16_t fg = selected == i ? BLUE_TEXT : SOFT;
        roundrect(c, x, PET_CATALOG_TAB_Y, PET_CATALOG_TAB_W, PET_CATALOG_TAB_H, 18, 18, bg);
        center(c, x + PET_CATALOG_TAB_W / 2, PET_CATALOG_TAB_Y + 11, tabs[i], 18, fg);
    }
    const uint8_t *group = pet_catalog_groups[selected];
    for (unsigned i = 0; i < sizeof(pet_catalog_groups[0]) && group[i]; ++i) {
        const unsigned action = group[i];
        const int y = PET_CATALOG_TOP + (int)i * PET_CATALOG_STEP;
        const ui_row_t row = pet_catalog_entries[action];
        const bool enabled = (m->pet_preview_mask & (1U << action)) != 0;
        roundrect(c, 24, y, 412, PET_CATALOG_HEIGHT, 19, 19, SURFACE);
        icon_button(c, 39, y + 9, 36, row.glyph, BLUE_LOW, enabled ? BLUE : MUTED);
        text(c, 91, y + 6, row.title, 19, enabled ? WHITE : MUTED);
        text(c, 91, y + 30, row.sub, 14, enabled ? SOFT : MUTED);
        if (enabled) {
            line(c, 396, y + 20, 396, y + 34, 2, BLUE);
            line(c, 396, y + 20, 407, y + 27, 2, BLUE);
            line(c, 407, y + 27, 396, y + 34, 2, BLUE);
        }
    }
    center(c, 230, 437, "点按任一项预览", 15, SOFT);
}

static void pet_guide(canvas_t *c, const opal_ui_model_t *m)
{
    if (pet_has_catalog(m)) {
        if (m->pet_guide_map) pet_touch_map(c, m);
        else pet_catalog(c, m);
        return;
    }
    head(c, m, "互动指南");
    for (unsigned i = 0; i < sizeof(pet_guide_rows) / sizeof(pet_guide_rows[0]); ++i) {
        const int y = PET_GUIDE_ROW_TOP + (int)i * PET_GUIDE_ROW_STEP;
        roundrect(c, 24, y, 412, PET_GUIDE_ROW_HEIGHT, 27, 27, SURFACE);
        icon_button(c, 44, y + 22, 46, pet_guide_rows[i].icon, BLUE_LOW, BLUE);
        text(c, 108, y + 17, pet_guide_rows[i].title, 24, WHITE);
        text(c, 108, y + 52, pet_guide_rows[i].detail, 17, SOFT);
        line(c, 394, y + 37, 394, y + 53, 2, BLUE);
        line(c, 394, y + 37, 406, y + 45, 2, BLUE);
        line(c, 406, y + 45, 394, y + 53, 2, BLUE);
    }
    center(c, 230, 422, "点按任一项预览", 17, SOFT);
}

static void mascot(canvas_t *c, const opal_ui_model_t *m)
{
    static const char *const feedback[] = {
        [OPAL_PET_NONE] = "双击点赞 · 画圈伸手",
        [OPAL_PET_TAP] = "轻触",
        [OPAL_PET_DOUBLE_TAP] = "双击",
        [OPAL_PET_HOLD] = "长按",
        [OPAL_PET_STROKE] = "抚摸",
        [OPAL_PET_FLICK] = "滑动",
        [OPAL_PET_CIRCLE] = "画圈",
    };
    char clock[6];
    char battery[12];
    format_clock(m, clock);
    if (m->battery_present && m->battery_percent >= 0)
        snprintf(battery, sizeof(battery), "%d%%", clamp(m->battery_percent, 0, 100));
    else snprintf(battery, sizeof(battery), "%s", m->usb_present ? "USB" : "--");
    mascot_backdrop(c);
    pet_art(c, m);
    pet_reaction(c, m);
    icon_button(c, 24, 24, 50, ICON_APPS, SURFACE, BLUE);
    roundrect(c, 323, 27, 113, 44, 22, 22, BLUE_LOW);
    icon(c, 346, 49, ICON_BATTERY, BLUE, BLUE_LOW);
    number(c, 395, 39, battery, 18, BLUE);
    number(c, 230, 17, clock, 35, WHITE);
    const unsigned action = m->pet_action < OPAL_PET_ACTION_COUNT ? m->pet_action : OPAL_PET_NONE;
    const char *clip = m->pet_clip > OPAL_INTERACTION_NONE && m->pet_clip < OPAL_INTERACTION_COUNT
                     ? pet_catalog_entries[m->pet_clip].title : NULL;
    roundrect(c, PET_GUIDE_X, PET_GUIDE_Y, PET_GUIDE_W, PET_GUIDE_H, 22, 22, SURFACE);
    center(c, 221, 428, clip ? clip : feedback[action], 16, clip || action != OPAL_PET_NONE ? BLUE : SOFT);
    icon(c, 343, PET_GUIDE_Y + PET_GUIDE_H / 2, ICON_NEXT, SOFT, SURFACE);
}

static void photo(canvas_t *c, const opal_ui_model_t *m, bool has_frame)
{
    if (!has_frame) {
        disc(c, 230, 231, 159, RING);
        portrait(c, 75, 76, 310, false);
    }
    shade(c, 0, 0, WIDTH, 79, false);
    shade(c, 0, 382, WIDTH, 78, true);
    icon_button(c, 24, 22, 50, ICON_BACK, SURFACE, WHITE);
    center(c, 230, 36, "3D 照片", 24, WHITE);
    capsule(c, 351, 24, 85, 46, "居中", NULL, SURFACE, WHITE);
    if (m->photo_loading) draw_loader(c, m, OPAL_LOADER_PHOTO, 346, 308);
    center(c, 230, 416, m->photo_loading ? "正在校准姿态" : !has_frame ? "照片资源不可用" :
           m->photo_ready ? "轻倾设备，改变视角" : "姿态不可用 · 已居中", 17, BLUE);
}

typedef struct {
    const char *title;
    icon_t icon;
    opal_ui_page_t destination;
} launcher_tile_t;

enum {
    APPS_START_X = 24, APPS_START_Y = 158,
    APPS_TILE_W = 132, APPS_TILE_H = 81, APPS_STEP_X = 140, APPS_STEP_Y = 89,
    APPS_TABS_Y = 102, APPS_TABS_H = 44,
    MINI_MAIN_Y = 389, MINI_MAIN_H = 52,
    COUNTER_X = 230, COUNTER_Y = 226, COUNTER_RADIUS = 138,
};

static const struct { const char *title; opal_ui_page_t page; } launcher_tabs[] = {
    {"日常", OPAL_UI_APPS}, {"工具", OPAL_UI_APPS_TOOLS}, {"更多", OPAL_UI_APPS_MORE},
};

static const launcher_tile_t launcher_daily[] = {
    {"智能家居", ICON_HOME, OPAL_UI_SMART_HOME},
    {"3D 照片", ICON_PHOTO, OPAL_UI_PHOTO},
    {"设备状态", ICON_BATTERY, OPAL_UI_STATUS},
    {"设置", ICON_SETTINGS, OPAL_UI_SETTINGS},
    {"TF 卡", ICON_CARD, OPAL_UI_TF},
    {"声光反馈", ICON_MOTION, OPAL_UI_FEEDBACK},
    {"姿态仪", ICON_WAVE, OPAL_UI_IMU},
};
static const launcher_tile_t launcher_tools[] = {
    {"I²C", ICON_SCAN, OPAL_UI_I2C}, {"GPIO", ICON_PIN, OPAL_UI_GPIO}, {"PWM", ICON_WAVE, OPAL_UI_PWM},
    {"UART 串口", ICON_TERMINAL, OPAL_UI_UART}, {"可编程电源", ICON_BOLT, OPAL_UI_POWER},
    {"工具台", ICON_LAB, OPAL_UI_TOOLS},
    {"DAP Link", ICON_PIN, OPAL_UI_DAP}, {"ST-Link", ICON_PIN, OPAL_UI_STLINK},
    {"WCH-Link", ICON_PIN, OPAL_UI_WCHLINK},
};
#include "opal_ui_rgb_panel.inc"
#include "opal_ui_device_apps.inc"

static void engineering_page(canvas_t *c, const opal_ui_model_t *m);

static const launcher_tile_t launcher_more[] = {
    {"秒表", ICON_CLOCK, OPAL_UI_STOPWATCH},
    {"计数器", ICON_COUNT, OPAL_UI_COUNTER},
    {"番茄钟", ICON_CLOCK, OPAL_UI_FOCUS},
    {"抛硬币", ICON_COIN, OPAL_UI_COIN},
    {"调光板", ICON_BOLT, OPAL_UI_RGB_PANEL},
    {"工程工具", ICON_LAB, OPAL_UI_ENGINEERING_APPS},
    {"设备工具", ICON_WAVE, OPAL_UI_DEVICE_APPS},
};

static const launcher_tile_t *launcher_tiles(opal_ui_page_t page, unsigned *count)
{
    if (page == OPAL_UI_APPS_TOOLS) {
        *count = sizeof(launcher_tools) / sizeof(launcher_tools[0]);
        return launcher_tools;
    }
    if (page == OPAL_UI_APPS_MORE) {
        *count = sizeof(launcher_more) / sizeof(launcher_more[0]);
        return launcher_more;
    }
    *count = sizeof(launcher_daily) / sizeof(launcher_daily[0]);
    return launcher_daily;
}

static void apps_page(canvas_t *c, const opal_ui_model_t *m)
{
    head(c, m, "应用列表");
    for (unsigned i = 0; i < sizeof(launcher_tabs) / sizeof(launcher_tabs[0]); ++i) {
        const bool active = m->page == launcher_tabs[i].page;
        capsule(c, APPS_START_X + i * APPS_STEP_X, APPS_TABS_Y, APPS_TILE_W, APPS_TABS_H,
                launcher_tabs[i].title, NULL, active ? BLUE : TONAL, active ? BLUE_TEXT : BLUE);
    }
    unsigned count;
    const launcher_tile_t *tiles = launcher_tiles(m->page, &count);
    for (unsigned i = 0; i < count; ++i) {
        const int x = APPS_START_X + i % 3 * APPS_STEP_X;
        const int y = APPS_START_Y + i / 3 * APPS_STEP_Y;
        roundrect(c, x, y, APPS_TILE_W, APPS_TILE_H, 20, 20, SURFACE);
        icon_button(c, x + 48, y + 8, 36, tiles[i].icon, BLUE_LOW, BLUE);
        int size = 19;
        while (size > 13 && text_width(&font_ui, tiles[i].title, size) > APPS_TILE_W - 8) --size;
        center(c, x + APPS_TILE_W / 2, y + 51, tiles[i].title, size, WHITE);
    }
}

static void mini_pair(canvas_t *c, const char *left, const char *right)
{
    capsule(c, 24, MINI_MAIN_Y, 200, MINI_MAIN_H, left, NULL, TONAL, BLUE);
    capsule(c, 236, MINI_MAIN_Y, 200, MINI_MAIN_H, right, NULL, BLUE, BLUE_TEXT);
}

enum {
    COIN_REDRAW_FIRST = 106,
    COIN_REDRAW_END = 372,
};

static void coin_ellipse(canvas_t *c, int x, int y, int rx, int ry, uint16_t color)
{
    for (int row = max(y - ry, c->first); row <= min(y + ry, c->end - 1); ++row) {
        const int dy = row - y;
        const int dx = (int)(sqrtf((float)(ry * ry - dy * dy)) * rx / ry);
        span(c, x - dx, x + dx + 1, row, color);
    }
}

static void coin_figure(canvas_t *c, const opal_mini_view_t *v)
{
    if (c->end <= COIN_REDRAW_FIRST || c->first >= 322) return;
    const bool spinning = v->coin_spinning && v->coin_duration_ms;
    opal_mini_coin_t visible = v->coin;
    int y = 212, rx = 84, rim = 0;
    if (spinning) {
        const float t = (float)v->coin_elapsed_ms / v->coin_duration_ms;
        const bool start_on_back = v->coin == OPAL_MINI_COIN_TAILS;
        const bool end_on_back = v->coin_target == OPAL_MINI_COIN_TAILS;
        const unsigned turns = 4 + 2 * (v->coin_duration_ms / 1300) + (start_on_back != end_on_back);
        /* Ease continuously to the prescribed face by choosing the endpoint's parity. */
        const float phase = (start_on_back + turns * t * (2.0f - t)) * 3.14159265f;
        const float heading = cosf(phase);
        visible = heading < 0.0f ? OPAL_MINI_COIN_TAILS : OPAL_MINI_COIN_HEADS;
        rx = 4 + (int)(80.0f * (heading < 0.0f ? -heading : heading) + 0.5f);
        rim = (int)lroundf(5.0f * sinf(phase));
        y -= (int)lroundf(12.0f * sinf(3.14159265f * t));
    }
    coin_ellipse(c, 230, 315, 36 + rx / 3, 4, RING);
    coin_ellipse(c, 230 - rim, y, rx + 5, 89, TONAL);
    coin_ellipse(c, 230, y, rx + 2, 87, BLUE);
    coin_ellipse(c, 230, y, max(2, rx - 2), 84, visible == OPAL_MINI_COIN_TAILS ? RING_IN : BLUE_LOW);
    if (rx >= 18) {
        const char *label = visible == OPAL_MINI_COIN_HEADS ? "正面" :
                            visible == OPAL_MINI_COIN_TAILS ? "反面" : "待抛";
        const int size = min(36, rx * 4 / 5);
        center(c, 230, y - size / 2, label, size, BLUE);
    }
}

static void coin_page(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_mini_view_t *v = &m->mini;
    head(c, m, "抛硬币");
    coin_figure(c, v);
    char tally_text[28];
    snprintf(tally_text, sizeof(tally_text), "正 %u  ·  反 %u", (unsigned)v->coin_heads, (unsigned)v->coin_tails);
    center(c, 230, 329, tally_text, 18, SOFT);
    if (v->coin_spinning && v->coin_duration_ms) {
        rect(c, 90, 363, 280, 3, TRACK);
        rect(c, 90, 363, 280 * v->coin_elapsed_ms / v->coin_duration_ms, 3, BLUE);
    }
    capsule(c, 24, MINI_MAIN_Y, 412, MINI_MAIN_H, v->coin_spinning ? "翻转中" : "抛一次", NULL,
            v->coin_spinning ? SURFACE : BLUE, v->coin_spinning ? SOFT : BLUE_TEXT);
}

static void mini_page(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_mini_view_t *v = &m->mini;
    char value[28];
    switch (m->page) {
    case OPAL_UI_STOPWATCH:
        head(c, m, "秒表");
        roundrect(c, 24, 123, 412, 203, 28, 28, SURFACE);
        snprintf(value, sizeof(value), "%02u:%02u.%u", (unsigned)(v->stopwatch_ds / 600),
                 (unsigned)(v->stopwatch_ds / 10 % 60), (unsigned)(v->stopwatch_ds % 10));
        number(c, 230, 175, value, 62, BLUE);
        center(c, 230, 273, v->stopwatch_running ? "计时中" : "已暂停", 17, SOFT);
        mini_pair(c, "归零", v->stopwatch_running ? "暂停" : "开始");
        break;
    case OPAL_UI_COUNTER:
        head(c, m, "计数器");
        disc(c, COUNTER_X, COUNTER_Y, COUNTER_RADIUS, TONAL);
        disc(c, COUNTER_X, COUNTER_Y, COUNTER_RADIUS - 8, RING_IN);
        arc(c, COUNTER_X, COUNTER_Y, COUNTER_RADIUS - 8, 0, 360, 3, BLUE);
        snprintf(value, sizeof(value), "%u", (unsigned)v->counter);
        number(c, COUNTER_X, 161, value, 79, BLUE);
        center(c, COUNTER_X, 265, "当前计数", 18, SOFT);
        center(c, COUNTER_X, 395, "点按或按 BOOT 计数", 18, SOFT);
        break;
    case OPAL_UI_FOCUS: {
        head(c, m, "番茄钟");
        const unsigned total_seconds = v->focus_preset_minutes * 60u;
        const unsigned remaining = min((int)v->focus_seconds, (int)total_seconds);
        snprintf(value, sizeof(value), "%02u:%02u", remaining / 60, remaining % 60);
        arc(c, 230, 220, 106, 180, 360, 8, HIGHER);
        if (total_seconds)
            arc(c, 230, 220, 106, 180, 180 + 180 * remaining / total_seconds, 8, BLUE);
        number(c, 230, 157, value, 58, BLUE);
        center(c, 230, 249, v->focus_finished ? "本轮完成" : v->focus_running ? "专注中" : "专注计时", 17, SOFT);
        snprintf(value, sizeof(value), "预设 %u 分钟", (unsigned)v->focus_preset_minutes);
        capsule(c, 124, 319, 212, 47, value, NULL, SURFACE, WHITE);
        mini_pair(c, "重置", v->focus_running ? "暂停" : "开始");
        break;
    }
    case OPAL_UI_COIN: coin_page(c, m); break;
    default: break;
    }
}

static void smart_page(canvas_t *c, const opal_ui_model_t *m)
{
    const opal_smart_home_view_t *v = &m->smart;
    char temperature[18];
    head(c, m, "智能家居");
    center(c, 230, 104, "Home Assistant · USB", 18, SOFT);
    roundrect(c, 24, 142, 412, 161, 23, 23, SURFACE);
    icon_button(c, 38, 155, 48, ICON_HOME, TONAL, BLUE);
    text(c, 102, 156, v->connected ? "家庭网关已连接" : "等待本机 USB 网关", 22, WHITE);
    text(c, 102, 185, v->light_valid ? (v->light_on ? "灯已开启" : "灯已关闭") : "灯状态未知", 16, SOFT);
    if (v->temp_valid) {
        const int magnitude = abs((int)v->temp_deci_c);
        snprintf(temperature, sizeof(temperature), "%s%d.%d °C", v->temp_deci_c < 0 ? "-" : "",
                 magnitude / 10, magnitude % 10);
    } else snprintf(temperature, sizeof(temperature), "— °C");
    number(c, 230, 223, temperature, 36, BLUE);
    const bool light_ready = v->connected && v->light_valid && !v->pending;
    capsule(c, 24, 321, 412, 52, v->light_on && v->light_valid ? "关灯" : "开灯", NULL,
            light_ready ? BLUE : SURFACE, light_ready ? BLUE_TEXT : MUTED);
    const char *label = v->pending ? "同步中" : v->failed ? "同步失败，重试" : "刷新状态";
    capsule(c, 24, 389, 412, 52, label, NULL, TONAL, v->pending ? SOFT : BLUE);
}

static void probe_page(canvas_t *c, const opal_ui_model_t *m)
{
    const bool dap = m->page == OPAL_UI_DAP;
    const char *title = dap ? "DAP Link" : m->page == OPAL_UI_STLINK ? "ST-Link" : "WCH-Link";
    head(c, m, title);
    icon_button(c, 180, 129, 100, ICON_PIN, BLUE_LOW, BLUE);
    center(c, 230, 251, dap ? (m->dap_status ? m->dap_status : "未启用") : "适配预览", 30, BLUE);
    center(c, 230, 311, dap ? "CMSIS-DAP · UART1 / SWD" : "协议待接入", 18, SOFT);
}

static void paint(canvas_t *c, const opal_ui_model_t *m, const uint8_t *background)
{
    if (m->page == OPAL_UI_PHOTO && background)
        memcpy(c->pixels, background + c->first * WIDTH * 2, (c->end - c->first) * WIDTH * 2);
    else rect(c, 0, c->first, WIDTH, c->end - c->first, BLACK);
    switch (m->page) {
    case OPAL_UI_HOME: home(c, m); break;
    case OPAL_UI_APPS:
    case OPAL_UI_APPS_TOOLS:
    case OPAL_UI_APPS_MORE: apps_page(c, m); break;
    case OPAL_UI_STOPWATCH:
    case OPAL_UI_COUNTER:
    case OPAL_UI_FOCUS:
    case OPAL_UI_COIN: mini_page(c, m); break;
    case OPAL_UI_RGB_PANEL: rgb_panel_page(c, m); break;
    case OPAL_UI_ENGINEERING_APPS:
    case OPAL_UI_PIN_GUIDE:
    case OPAL_UI_UNITS:
    case OPAL_UI_BASES:
    case OPAL_UI_RESISTOR:
    case OPAL_UI_OHM: engineering_page(c, m); break;
    case OPAL_UI_DEVICE_APPS:
    case OPAL_UI_BATTERY_TREND:
    case OPAL_UI_SCREEN_TEST:
    case OPAL_UI_TILT_ALARM:
    case OPAL_UI_METRONOME: device_apps_page(c, m); break;
    case OPAL_UI_SMART_HOME: smart_page(c, m); break;
    case OPAL_UI_DAP:
    case OPAL_UI_STLINK:
    case OPAL_UI_WCHLINK: probe_page(c, m); break;
    case OPAL_UI_TOOLS: tools(c, m); break;
    case OPAL_UI_I2C: i2c_setup(c, m); break;
    case OPAL_UI_I2C_PINS: pin_picker(c, m, true); break;
    case OPAL_UI_I2C_RESULTS: scan(c, m); break;
    case OPAL_UI_I2C_REGISTER: i2c_register(c, m); break;
    case OPAL_UI_I2C_EDIT: i2c_edit(c, m); break;
    case OPAL_UI_I2C_CONFIRM: i2c_confirm(c, m); break;
    case OPAL_UI_GPIO: gpio(c, m); break;
    case OPAL_UI_GPIO_PICK: pin_picker(c, m, false); break;
    case OPAL_UI_GPIO_LEVEL: gpio_level(c, m); break;
    case OPAL_UI_GPIO_CONFIRM: gpio_confirm(c, m); break;
    case OPAL_UI_GPIO_STATE: gpio_state(c, m); break;
    case OPAL_UI_PWM: pwm(c, m); break;
    case OPAL_UI_PWM_CONFIRM: pwm_confirm(c, m); break;
    case OPAL_UI_STATUS: device(c, m); break;
    case OPAL_UI_SENSORS: sensors(c, m); break;
    case OPAL_UI_DIAGNOSTICS: diagnostics(c, m); break;
    case OPAL_UI_SETTINGS: settings(c, m); break;
    case OPAL_UI_DISPLAY: display_settings(c, m); break;
    case OPAL_UI_QUICK: quick_settings(c, m); break;
    case OPAL_UI_TF: tf_settings(c, m); break;
    case OPAL_UI_FEEDBACK: feedback_settings(c, m); break;
    case OPAL_UI_SHORTCUTS: shortcuts(c, m); break;
    case OPAL_UI_LAB: lab(c, m, false); break;
    case OPAL_UI_LAB_MORE: lab(c, m, true); break;
    case OPAL_UI_UART: uart_page(c, m); break;
    case OPAL_UI_UART_PACKET: uart_packet_page(c, m); break;
    case OPAL_UI_RATE_EDIT: rate_page(c, m); break;
    case OPAL_UI_FREQCALC:
    case OPAL_UI_FREQCALC_EDIT: freqcalc_page(c, m); break;
    case OPAL_UI_POWER: power_page(c, m); break;
    case OPAL_UI_POWER_CONFIRM: power_confirm(c, m); break;
    case OPAL_UI_IMU: imu_dashboard(c, m); break;
    case OPAL_UI_IDLE: mascot(c, m); break;
    case OPAL_UI_PET_GUIDE: pet_guide(c, m); break;
    case OPAL_UI_PHOTO: photo(c, m, background != NULL); break;
    }
}

static esp_err_t render_rows(const opal_ui_model_t *m, const uint8_t *frame,
                            uint16_t first_row, uint16_t end_row)
{
    esp_err_t err = screen_begin_region(esp_timer_get_time(), first_row, end_row);
    if (err != ESP_OK) return err;
    for (unsigned y = first_row, slot = 0; y < end_row; y += SCREEN_STRIP_ROWS, slot ^= 1u) {
        const int rows = min(SCREEN_STRIP_ROWS, end_row - (int)y);
        uint8_t *buffer = screen_get_buffer(slot);
        if (!buffer) { err = ESP_ERR_INVALID_STATE; break; }
        canvas_t c = {(uint16_t *)buffer, (int)y, (int)y + rows};
        paint(&c, m, frame);
        err = screen_submit_strip(slot, (uint16_t)y, (uint16_t)rows);
        if (err != ESP_OK) break;
    }
    if (err == ESP_OK) err = screen_end_frame();
    if (err != ESP_OK) (void)screen_abort_frame();
    return err;
}

esp_err_t opal_ui_render_with_background(const opal_ui_model_t *m, const uint8_t *frame)
{
    return render_rows(m, frame, 0, HEIGHT);
}

static void pet_patch_rows(const opal_pet_hd_view_t *view, unsigned id, bool projected, int *first, int *end)
{
    unsigned a, b;
    const opal_pet_hd_t *atlas = pet_patch_atlas(view, id, projected);
    if (atlas && opal_pet_hd_patch_bounds(atlas, id, &a, &b)) {
        *first = min(*first, a);
        *end = max(*end, b);
    }
}

typedef struct { uint8_t patch, next, mix; bool projected; } pet_face_layer_t;

static void pet_face_layers(const opal_ui_model_t *m, pet_face_layer_t layers[4])
{
    const opal_ui_pet_motion_t motion = m->pet_motion;
    layers[0] = m->pet_pose == OPAL_PET_HD_CLOSED ?
                (pet_face_layer_t){.patch = OPAL_PET_HD_PATCH_BLINK} :
                (pet_face_layer_t){.patch = m->pet_patch, .next = motion.eye_mix ? motion.next_eye : 0,
                                   .mix = motion.eye_mix};
    layers[1] = (pet_face_layer_t){.patch = m->pet_mouth, .next = motion.mouth_mix ? motion.next_mouth : 0,
                                   .mix = motion.mouth_mix};
    layers[2] = (pet_face_layer_t){.patch = motion.gaze_mix ? motion.gaze_patch : 0, .mix = motion.gaze_mix,
                                   .projected = motion.projected_gaze};
    layers[3] = (pet_face_layer_t){.patch = motion.brow_mix ? motion.brow_patch : 0, .mix = motion.brow_mix};
}

static void pet_changed_face_rows(const opal_ui_model_t *m, const opal_ui_model_t *previous,
                                  bool different_renderer, int *first, int *end)
{
    pet_face_layer_t a[4], b[4];
    pet_face_layers(m, a);
    pet_face_layers(previous, b);
    for (unsigned i = 0; i < 4; ++i) {
        if (!different_renderer && a[i].patch == b[i].patch &&
            a[i].next == b[i].next && a[i].mix == b[i].mix && a[i].projected == b[i].projected) continue;
        pet_patch_rows(&m->pet_hd, a[i].patch, a[i].projected, first, end);
        pet_patch_rows(&m->pet_hd, a[i].next, false, first, end);
        pet_patch_rows(&previous->pet_hd, b[i].patch, b[i].projected, first, end);
        pet_patch_rows(&previous->pet_hd, b[i].next, false, first, end);
    }
}

static void pet_changed_hair_rows(const opal_ui_model_t *m, const opal_ui_model_t *previous,
                                  bool continuous, bool previous_continuous, int *first, int *end)
{
    const bool changed_sampling = continuous != previous_continuous ||
        (continuous && m->pet_action != OPAL_PET_NONE && m->pet_motion.tactile != previous->pet_motion.tactile);
    if (!changed_sampling && m->pet_hair == previous->pet_hair) return;
    const int a = continuous ? m->pet_hair * 2 : m->pet_hair / OPAL_UI_PET_HAIR_UNITS;
    const int b = previous_continuous ? previous->pet_hair * 2 : previous->pet_hair / OPAL_UI_PET_HAIR_UNITS;
    const int a_scale = continuous ? 42 * OPAL_UI_PET_HAIR_UNITS : 42;
    const int b_scale = previous_continuous ? 42 * OPAL_UI_PET_HAIR_UNITS : 42;
    /* Hair displacement depends on distance from the nearer end of this
     * interval. The first different distance bounds all affected rows. */
    for (int weight = 1; weight <= 42; ++weight) {
        const int a_step = a * weight / a_scale, b_step = b * weight / b_scale;
        if (a_step != b_step || (changed_sampling && a_step)) {
            *first = min(*first, PET_HAIR_TOP + weight);
            *end = max(*end, PET_HAIR_END - weight + 1);
            return;
        }
    }
}

static bool pet_art_row_visible(const opal_pet_hd_view_t *view, unsigned row)
{
    unsigned count;
    const uint8_t *runs = opal_pet_hd_alpha_runs(view->atlas, view->pose, row, &count);
    if (!runs) return true; /* Stay conservative on a missing row. */
    for (unsigned i = 0; i < count; ++i)
        if (runs[i] >= 128U) return true;
    return false;
}

static void pet_project_rows(const opal_ui_model_t *m, unsigned a, unsigned b, int *first, int *end)
{
    const int width = OPAL_PET_HD_SIZE + clamp(m->pet_scale, -20, 12);
    const int y = 214 - width / 2 + clamp(m->pet_dy, -24, 24);
    const unsigned step = (OPAL_PET_HD_SIZE << 16) / (unsigned)width;
    /* Invert the renderer's fixed-point row sampler. Hair shifts only in x
     * and face patches are still clipped by the pose's alpha. */
    const int top = ((a << 16) + step - 1U) / step;
    const int bottom = ((b << 16) + step - 1U) / step;
    *first = min(*first, y + top);
    *end = max(*end, y + min(width, bottom));
}

static void pet_art_rows(const opal_ui_model_t *m, int *first, int *end)
{
    unsigned a = 0, b = OPAL_PET_HD_SIZE;
    while (a < b && !pet_art_row_visible(&m->pet_hd, a)) ++a;
    if (a == b) return;
    while (b > a && !pet_art_row_visible(&m->pet_hd, b - 1U)) --b;
    pet_project_rows(m, a, b, first, end);
}

static bool pet_plain_keyframe(const opal_ui_model_t *m)
{
    return m->pet_pose == m->pet_hd.pose && m->pet_pose != OPAL_PET_HD_CLOSED &&
           !m->pet_hd.halfway && !m->pet_hair && !m->pet_patch && !m->pet_mouth &&
           !m->pet_effect && m->pet_action == OPAL_PET_NONE && !pet_uses_continuous(m);
}

static bool pet_rows_compared_to(const opal_pet_hd_row_delta_t *delta, const opal_pet_hd_view_t *other)
{
    return delta->from_pixels == other->pixels && delta->from_pose == other->pose &&
           delta->first < delta->end && delta->end <= OPAL_PET_HD_SIZE;
}

static bool pet_gesture_changed_rows(const opal_ui_model_t *m, const opal_ui_model_t *previous,
                                     int *first, int *end)
{
    if (m->pet_hd.atlas != previous->pet_hd.atlas || m->pet_dx != previous->pet_dx ||
        m->pet_dy != previous->pet_dy || m->pet_scale != previous->pet_scale ||
        !pet_plain_keyframe(m) || !pet_plain_keyframe(previous)) return false;

    const opal_pet_hd_row_delta_t *delta = &m->pet_hd.row_delta;
    if (!pet_rows_compared_to(delta, &previous->pet_hd)) {
        /* An interrupted gesture can replay the same verified pair in reverse. */
        delta = &previous->pet_hd.row_delta;
        if (!pet_rows_compared_to(delta, &m->pet_hd)) return false;
    }
    pet_project_rows(m, delta->first, delta->end, first, end);
    return true;
}

esp_err_t opal_ui_render_pet_region(const opal_ui_model_t *m, const opal_ui_model_t *previous)
{
    if (!m || m->page != OPAL_UI_IDLE) return ESP_ERR_INVALID_ARG;
    /* At the largest scale the sprite occupies up to 332 rows. */
    if (!previous || previous->page != OPAL_UI_IDLE ||
        abs(m->pet_dy) > 10 || abs(previous->pet_dy) > 10 ||
        m->pet_action != previous->pet_action ||
        m->pet_interactions != previous->pet_interactions ||
        m->battery_percent != previous->battery_percent ||
        m->battery_present != previous->battery_present ||
        m->usb_present != previous->usb_present ||
        strncmp(m->clock, previous->clock, 5) != 0)
        return opal_ui_render(m);

    const bool clip_changed = m->pet_clip != previous->pet_clip;
    if (!m->pet_hd.pixels || !previous->pet_hd.pixels ||
        m->pet_effect != previous->pet_effect ||
        (m->pet_effect && m->pet_action == OPAL_PET_FLICK && (m->pet_dx < 0) != (previous->pet_dx < 0)))
        return render_rows(m, NULL, 38, clip_changed ? PET_GUIDE_Y + PET_GUIDE_H : 404);

    int first = HEIGHT, end = 0;
    if (m->pet_hd.pixels != previous->pet_hd.pixels || m->pet_hd.atlas != previous->pet_hd.atlas ||
        m->pet_hd.pose != previous->pet_hd.pose || m->pet_hd.halfway != previous->pet_hd.halfway ||
        m->pet_hd.gaze_atlas != previous->pet_hd.gaze_atlas || m->pet_dx != previous->pet_dx ||
        m->pet_dy != previous->pet_dy || m->pet_scale != previous->pet_scale) {
        if (!pet_gesture_changed_rows(m, previous, &first, &end)) {
            pet_art_rows(m, &first, &end);
            pet_art_rows(previous, &first, &end);
        }
        /* A geometry switch still needs a physical frame acknowledgement. */
        if (first >= end) {
            first = 38;
            end = 404;
        }
    } else {
        const bool continuous = pet_uses_continuous(m), previous_continuous = pet_uses_continuous(previous);
        pet_changed_hair_rows(m, previous, continuous, previous_continuous, &first, &end);
        pet_changed_face_rows(m, previous, continuous != previous_continuous, &first, &end);
        if (first < end) {
            const int width = OPAL_PET_HD_SIZE + clamp(m->pet_scale, -20, 12);
            const int y = 214 - width / 2 + m->pet_dy;
            first = y + first * width / (int)OPAL_PET_HD_SIZE - 2;
            end = y + (end * width + OPAL_PET_HD_SIZE - 1) / OPAL_PET_HD_SIZE + 2;
        }
    }
    if (clip_changed) {
        first = min(first, PET_GUIDE_Y);
        end = max(end, PET_GUIDE_Y + PET_GUIDE_H);
    }
    if (first >= end) return ESP_OK;
    return render_rows(m, NULL, max(0, first) & ~1, min(HEIGHT, (end + 1) & ~1));
}

esp_err_t opal_ui_render_coin_region(const opal_ui_model_t *m)
{
    if (!m || m->page != OPAL_UI_COIN || !m->mini.coin_spinning) return ESP_ERR_INVALID_ARG;
    return render_rows(m, NULL, COIN_REDRAW_FIRST, COIN_REDRAW_END);
}

esp_err_t opal_ui_render(const opal_ui_model_t *m)
{
    return opal_ui_render_with_background(m, NULL);
}

void opal_ui_model_init(opal_ui_model_t *m)
{
    memset(m, 0, sizeof(*m));
    m->page = OPAL_UI_IDLE;
    m->brightness = SCREEN_NORMAL_BRIGHTNESS;
    m->sound = true;
    m->sound_volume = 35;
    m->sound_hz = 2400;
    m->heartbeat_level = 50;
    for (unsigned i = 0; i < 2; ++i) m->rgb_pixels[i] = opal_rgb_default(i);
    m->sda_pin = 1;
    m->scl_pin = 2;
    m->address = 0x3c;
    m->fast_i2c = true;
    m->pin = 5;
    m->pwm_hz = 1000;
    m->duty = 40;
    m->battery_percent = -1;
    m->uart_baud = 115200U;
    m->imu_back = OPAL_UI_LAB;
    m->photo_back = OPAL_UI_IDLE;
    m->feedback_back = OPAL_UI_SETTINGS;
    m->uart_back = OPAL_UI_TOOLS;
    m->settings_back = m->status_back = m->quick_back = OPAL_UI_IDLE;
    m->tools_back = OPAL_UI_APPS_TOOLS;
    m->tool_app_back = OPAL_UI_TOOLS;
    m->power_back = OPAL_UI_LAB;
}

typedef struct { int x, y; } point_t;
enum { DRAG_NONE, DRAG_BRIGHTNESS, DRAG_PWM, DRAG_VOLUME, DRAG_TONE, DRAG_HEARTBEAT, DRAG_RGB_PALETTE, DRAG_RGB_BRIGHTNESS };

static bool hit(point_t p, int x, int y, int w, int h)
{
    return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h;
}

enum { BOTTOM_NONE, BOTTOM_LEFT, BOTTOM_RIGHT };

static unsigned bottom_button(point_t p)
{
    if (hit(p, 24, 378, 201, 63)) return BOTTOM_LEFT;
    if (hit(p, 233, 378, 203, 63)) return BOTTOM_RIGHT;
    return BOTTOM_NONE;
}

static uint8_t drag_control(opal_ui_page_t page, point_t p)
{
    if (page == OPAL_UI_RGB_PANEL) {
        if (hit(p, RGB_PALETTE_X, RGB_PALETTE_Y, RGB_PALETTE_W, RGB_PALETTE_H)) return DRAG_RGB_PALETTE;
        if (hit(p, 24, 376, 412, 48)) return DRAG_RGB_BRIGHTNESS;
    }
    if ((page == OPAL_UI_DISPLAY || page == OPAL_UI_QUICK) && hit(p, 48, 185, 364, 62))
        return DRAG_BRIGHTNESS;
    if (page == OPAL_UI_PWM && hit(p, 52, 273, 356, 36)) return DRAG_PWM;
    if (page == OPAL_UI_FEEDBACK) {
        static const uint8_t controls[] = {DRAG_VOLUME, DRAG_TONE, DRAG_HEARTBEAT};
        for (unsigned i = 0; i < sizeof(controls); ++i)
            if (hit(p, 39, 115 + (int)i * 84, 382, 68)) return controls[i];
    }
    return DRAG_NONE;
}

bool opal_ui_pet_touch(uint16_t x, uint16_t y)
{
    return hit((point_t){x, y}, 24, 78, 412, 343);
}

static opal_ui_action_t nav(opal_ui_model_t *m, opal_ui_page_t page)
{
    m->page = page;
    return OPAL_UI_NAV;
}

#include "opal_ui_engineering.inc"

static opal_ui_action_t back_to(opal_ui_model_t *m)
{
    switch (m->page) {
    case OPAL_UI_TOOLS: return nav(m, m->tools_back);
    case OPAL_UI_APPS:
    case OPAL_UI_APPS_TOOLS:
    case OPAL_UI_APPS_MORE: return nav(m, OPAL_UI_IDLE);
    case OPAL_UI_IDLE: return OPAL_UI_NONE;
    case OPAL_UI_PET_GUIDE:
        if (!m->pet_guide_map) return nav(m, OPAL_UI_IDLE);
        m->pet_guide_map = false;
        return OPAL_UI_NAV;
    case OPAL_UI_STOPWATCH:
    case OPAL_UI_COUNTER:
    case OPAL_UI_FOCUS:
    case OPAL_UI_COIN:
    case OPAL_UI_RGB_PANEL:
    case OPAL_UI_ENGINEERING_APPS:
    case OPAL_UI_DEVICE_APPS: return nav(m, OPAL_UI_APPS_MORE);
    case OPAL_UI_PIN_GUIDE:
    case OPAL_UI_UNITS:
    case OPAL_UI_BASES:
    case OPAL_UI_RESISTOR:
    case OPAL_UI_OHM: return engineering_back(m);
    case OPAL_UI_SCREEN_TEST:
        if (m->devices.screen_color) {
            m->device_action = OPAL_DEVICE_SCREEN_EXIT;
            return OPAL_UI_DEVICE_ACTION;
        }
        return nav(m, OPAL_UI_DEVICE_APPS);
    case OPAL_UI_BATTERY_TREND:
    case OPAL_UI_TILT_ALARM:
    case OPAL_UI_METRONOME: return nav(m, OPAL_UI_DEVICE_APPS);
    case OPAL_UI_DAP:
    case OPAL_UI_STLINK:
    case OPAL_UI_WCHLINK: return nav(m, OPAL_UI_APPS_TOOLS);
    case OPAL_UI_SMART_HOME: return nav(m, OPAL_UI_APPS);
    case OPAL_UI_STATUS: return nav(m, m->status_back);
    case OPAL_UI_SETTINGS: return nav(m, m->settings_back);
    case OPAL_UI_QUICK: return nav(m, m->quick_back);
    case OPAL_UI_I2C:
    case OPAL_UI_GPIO:
    case OPAL_UI_PWM:
    case OPAL_UI_LAB: return nav(m, m->tool_app_back);
    case OPAL_UI_I2C_RESULTS:
        m->page = OPAL_UI_I2C;
        return m->scanning ? OPAL_UI_I2C_CANCEL : OPAL_UI_NAV;
    case OPAL_UI_I2C_PINS: return nav(m, OPAL_UI_I2C);
    case OPAL_UI_I2C_REGISTER: return nav(m, OPAL_UI_I2C_RESULTS);
    case OPAL_UI_I2C_EDIT:
    case OPAL_UI_I2C_CONFIRM: return nav(m, OPAL_UI_I2C_REGISTER);
    case OPAL_UI_GPIO_PICK:
    case OPAL_UI_PWM_CONFIRM: return nav(m, OPAL_UI_PWM);
    case OPAL_UI_GPIO_LEVEL:
    case OPAL_UI_GPIO_STATE: return nav(m, OPAL_UI_GPIO);
    case OPAL_UI_GPIO_CONFIRM: return nav(m, OPAL_UI_GPIO_LEVEL);
    case OPAL_UI_SENSORS:
    case OPAL_UI_DIAGNOSTICS: return nav(m, OPAL_UI_STATUS);
    case OPAL_UI_DISPLAY:
    case OPAL_UI_SHORTCUTS: return nav(m, OPAL_UI_SETTINGS);
    case OPAL_UI_FEEDBACK: return nav(m, m->feedback_back);
    case OPAL_UI_TF: return nav(m, m->tf_back);
    case OPAL_UI_LAB_MORE: return nav(m, OPAL_UI_LAB);
    case OPAL_UI_UART: return nav(m, m->uart_back);
    case OPAL_UI_UART_PACKET: return nav(m, OPAL_UI_UART);
    case OPAL_UI_RATE_EDIT: return nav(m, m->rate_edit_uart ? OPAL_UI_UART : OPAL_UI_PWM);
    case OPAL_UI_FREQCALC_EDIT: return nav(m, OPAL_UI_FREQCALC);
    case OPAL_UI_FREQCALC: return nav(m, OPAL_UI_ENGINEERING_APPS);
    case OPAL_UI_POWER: return nav(m, m->power_back);
    case OPAL_UI_POWER_CONFIRM: return nav(m, OPAL_UI_POWER);
    case OPAL_UI_IMU: return nav(m, m->imu_back);
    case OPAL_UI_PHOTO: return nav(m, m->photo_back);
    case OPAL_UI_HOME: return OPAL_UI_NONE;
    }
    return OPAL_UI_NONE;
}

static int tapped_row(point_t p, int top, int height, int rows_count)
{
    for (int i = 0; i < rows_count; ++i)
        if (hit(p, 32, top + i * (height + 5), 396, height)) return i;
    return -1;
}

static int tapped_hex_digit(point_t p)
{
    for (int i = 0; i < 16; ++i) {
        if (hit(p, HEX_LEFT + i % 4 * HEX_COLUMN, HEX_TOP + i / 4 * HEX_ROW, HEX_W, HEX_H))
            return i;
    }
    return -1;
}

static unsigned tapped_pin(point_t p)
{
    for (unsigned i = 0; i < 8; ++i)
        if (hit(p, i < 4 ? 28 : 237, 144 + (int)(i % 4) * 53, 195, 48)) return i + 1;
    return 0;
}

static opal_ui_action_t edit_rate(opal_ui_model_t *m, bool uart)
{
    m->rate_edit_uart = uart;
    m->rate_edit_value = uart ? m->uart_baud : m->pwm_hz;
    m->rate_edit_replace = true;
    return nav(m, OPAL_UI_RATE_EDIT);
}

static opal_ui_action_t rate_touch(opal_ui_model_t *m, point_t p)
{
    for (int i = 0; i < (int)(sizeof(rate_keys) / sizeof(*rate_keys)); ++i) {
        if (!hit(p, RATE_KEY_X + i % 3 * RATE_KEY_DX, RATE_KEY_Y + i / 3 * RATE_KEY_DY,
                 RATE_KEY_W, RATE_KEY_H)) continue;
        if (i == 9) m->rate_edit_value = 0;
        else if (i == 11) m->rate_edit_value /= 10U;
        else if (m->rate_edit_replace) m->rate_edit_value = i == 10 ? 0U : (unsigned)i + 1U;
        else {
            const uint32_t cap = m->rate_edit_uart ? 999999U : 99999U;
            if (m->rate_edit_value > cap) return OPAL_UI_NONE;
            m->rate_edit_value = m->rate_edit_value * 10U + (i == 10 ? 0U : (unsigned)i + 1U);
        }
        m->rate_edit_replace = false;
        return OPAL_UI_NAV;
    }
    if (hit(p, 24, 377, 412, 64) && rate_valid(m)) {
        if (m->rate_edit_uart) m->uart_baud = m->rate_edit_value;
        else m->pwm_hz = m->rate_edit_value;
        return back_to(m);
    }
    return OPAL_UI_NONE;
}

opal_ui_action_t opal_ui_drag(opal_ui_model_t *m, uint16_t x, uint16_t y)
{
    if (m->page == OPAL_UI_RGB_PANEL && (m->drag == DRAG_RGB_PALETTE || m->drag == DRAG_RGB_BRIGHTNESS))
        return rgb_panel_drag(m, m->drag == DRAG_RGB_BRIGHTNESS, x, y);
    if (m->drag == DRAG_BRIGHTNESS && (m->page == OPAL_UI_DISPLAY || m->page == OPAL_UI_QUICK)) {
        const uint8_t brightness = 8 + (clamp(x, 60, 400) - 60) * 247 / 340;
        if (m->brightness == brightness) return OPAL_UI_NONE;
        m->brightness = brightness;
        return OPAL_UI_BRIGHTNESS;
    }
    if (m->drag == DRAG_PWM && m->page == OPAL_UI_PWM) {
        const uint8_t duty = (clamp(x, 66, 394) - 66) * 100 / 328;
        if (m->duty == duty) return OPAL_UI_NONE;
        m->duty = duty;
        return OPAL_UI_NAV;
    }
    if (m->page == OPAL_UI_FEEDBACK) {
        const int offset = clamp(x, 48, 412) - 48;
        if (m->drag == DRAG_TONE) {
            const uint16_t tone = 400 + (offset * 36 + 182) / 364 * 100;
            if (m->sound_hz == tone) return OPAL_UI_NONE;
            m->sound_hz = tone;
            return OPAL_UI_FEEDBACK_CONFIG;
        }
        if (m->drag == DRAG_VOLUME || m->drag == DRAG_HEARTBEAT) {
            uint8_t *value = m->drag == DRAG_VOLUME ? &m->sound_volume : &m->heartbeat_level;
            const uint8_t percent = (offset * 100 + 182) / 364;
            if (*value == percent) return OPAL_UI_NONE;
            *value = percent;
            return OPAL_UI_FEEDBACK_CONFIG;
        }
    }
    return OPAL_UI_NONE;
}

static opal_ui_action_t apps_touch(opal_ui_model_t *m, point_t p)
{
    for (unsigned i = 0; i < sizeof(launcher_tabs) / sizeof(launcher_tabs[0]); ++i) {
        if (hit(p, APPS_START_X + i * APPS_STEP_X, APPS_TABS_Y, APPS_TILE_W, APPS_TABS_H))
            return m->page == launcher_tabs[i].page ? OPAL_UI_NONE : nav(m, launcher_tabs[i].page);
    }
    unsigned count;
    const launcher_tile_t *tiles = launcher_tiles(m->page, &count);
    for (unsigned i = 0; i < count; ++i) {
        const int left = APPS_START_X + i % 3 * APPS_STEP_X;
        const int top = APPS_START_Y + i / 3 * APPS_STEP_Y;
        if (!hit(p, left, top, APPS_TILE_W, APPS_TILE_H)) continue;
        const opal_ui_page_t destination = tiles[i].destination;
        switch (destination) {
        case OPAL_UI_PHOTO: m->photo_back = m->page; break;
        case OPAL_UI_SETTINGS: m->settings_back = m->page; break;
        case OPAL_UI_STATUS: m->status_back = m->page; break;
        case OPAL_UI_TF: m->tf_back = m->page; break;
        case OPAL_UI_FEEDBACK: m->feedback_back = m->page; break;
        case OPAL_UI_IMU: m->imu_back = m->page; break;
        case OPAL_UI_UART: m->uart_back = m->page; break;
        case OPAL_UI_POWER: m->power_back = m->page; break;
        case OPAL_UI_TOOLS: m->tools_back = m->page; break;
        case OPAL_UI_I2C:
        case OPAL_UI_GPIO:
        case OPAL_UI_PWM:
        case OPAL_UI_LAB: m->tool_app_back = m->page; break;
        default: break;
        }
        return nav(m, destination);
    }
    return OPAL_UI_NONE;
}

static opal_ui_action_t mini_touch(opal_ui_model_t *m, point_t p)
{
    const bool left = hit(p, 24, MINI_MAIN_Y, 200, MINI_MAIN_H);
    const bool right = hit(p, 236, MINI_MAIN_Y, 200, MINI_MAIN_H);
    if (m->page == OPAL_UI_COUNTER) {
        const int dx = p.x - COUNTER_X;
        const int dy = p.y - COUNTER_Y;
        if (abs(dx) > COUNTER_RADIUS || abs(dy) > COUNTER_RADIUS ||
            dx * dx + dy * dy > COUNTER_RADIUS * COUNTER_RADIUS) return OPAL_UI_NONE;
        m->mini_action = OPAL_MINI_COUNTER_INC;
    } else if (m->page == OPAL_UI_FOCUS && hit(p, 124, 319, 212, 47)) {
        if (m->mini.focus_running) return OPAL_UI_NONE;
        m->mini_action = OPAL_MINI_FOCUS_PRESET;
    } else if (m->page == OPAL_UI_COIN && hit(p, 24, MINI_MAIN_Y, 412, MINI_MAIN_H)) {
        if (m->mini.coin_spinning) return OPAL_UI_NONE;
        m->mini_action = OPAL_MINI_COIN_FLIP;
    } else if (left || right) {
        switch (m->page) {
        case OPAL_UI_STOPWATCH:
            m->mini_action = left ? OPAL_MINI_STOPWATCH_RESET : OPAL_MINI_STOPWATCH_TOGGLE;
            break;
        case OPAL_UI_FOCUS:
            m->mini_action = left ? OPAL_MINI_FOCUS_RESET : OPAL_MINI_FOCUS_TOGGLE;
            break;
        default: return OPAL_UI_NONE;
        }
    } else return OPAL_UI_NONE;
    return OPAL_UI_MINI_ACTION;
}

opal_ui_action_t opal_ui_touch(opal_ui_model_t *m, uint16_t x, uint16_t y)
{
    const point_t p = {x, y};
    const bool bottom = hit(p, 24, 377, 412, 64);
    const unsigned button = bottom_button(p);
    const bool bottom_left = button == BOTTOM_LEFT;
    const bool bottom_right = button == BOTTOM_RIGHT;
    m->drag = drag_control(m->page, p);
    if (m->drag) return opal_ui_drag(m, x, y);
    if (m->page == OPAL_UI_SCREEN_TEST && m->devices.screen_color)
        return device_apps_touch(m, x, y);
    if (m->page == OPAL_UI_IDLE) {
        if (hit(p, 24, 24, 50, 50)) return nav(m, OPAL_UI_APPS);
    } else if (m->page == OPAL_UI_PHOTO) {
        if (hit(p, 24, 22, 50, 50)) return back_to(m);
    } else if (m->page == OPAL_UI_PET_GUIDE && pet_has_catalog(m)) {
        if (hit(p, 24, 19, 50, 50)) return back_to(m);
    } else if (m->page != OPAL_UI_HOME && hit(p, 24, 41, 50, 50)) return back_to(m);

    switch (m->page) {
    case OPAL_UI_HOME:
        if (hit(p, 382, 24, 50, 50)) {
            m->settings_back = OPAL_UI_HOME;
            return nav(m, OPAL_UI_SETTINGS);
        }
        if (hit(p, 292, 387, 144, 58) || hit(p, 28, 32, 105, 43)) {
            m->status_back = OPAL_UI_HOME;
            return nav(m, OPAL_UI_STATUS);
        }
        if (hit(p, 24, 387, 259, 58)) {
            m->tools_back = OPAL_UI_HOME;
            return nav(m, OPAL_UI_TOOLS);
        }
        if (hit(p, 84, 82, 292, 294)) return nav(m, OPAL_UI_IDLE);
        break;
    case OPAL_UI_TOOLS: {
        static const opal_ui_page_t destinations[] = {OPAL_UI_I2C, OPAL_UI_GPIO, OPAL_UI_PWM, OPAL_UI_UART, OPAL_UI_LAB};
        const int row = tapped_row(p, 103, 61, 5);
        if (row == 3) m->uart_back = OPAL_UI_TOOLS;
        if (row >= 0) {
            m->tool_app_back = OPAL_UI_TOOLS;
            return nav(m, destinations[row]);
        }
        break;
    }
    case OPAL_UI_I2C:
        if (hit(p, 78, 231, 142, 49) || hit(p, 239, 231, 142, 49)) {
            m->fast_i2c = x >= 239;
            return OPAL_UI_NAV;
        }
        if (hit(p, 24, 296, 203, 64) || hit(p, 233, 296, 203, 64)) {
            m->pick_scl = x >= 233;
            return nav(m, OPAL_UI_I2C_PINS);
        }
        if (bottom && m->sda_pin != m->scl_pin && !pin_used_by_tf(m, m->sda_pin) && !pin_used_by_tf(m, m->scl_pin)) {
            m->found_page = 0;
            m->register_valid = false;
            m->page = OPAL_UI_I2C_RESULTS;
            return OPAL_UI_I2C_START;
        }
        break;
    case OPAL_UI_I2C_PINS: {
        const unsigned pin = tapped_pin(p);
        if (!pin || pin_used_by_tf(m, pin)) break;
        /* Selecting the opposite signal's pin swaps the two assignments. */
        if (m->pick_scl) {
            if (m->sda_pin == pin) m->sda_pin = m->scl_pin;
            m->scl_pin = pin;
        } else {
            if (m->scl_pin == pin) m->scl_pin = m->sda_pin;
            m->sda_pin = pin;
        }
        return nav(m, OPAL_UI_I2C);
    }
    case OPAL_UI_I2C_RESULTS:
        if (bottom && m->scanning) return OPAL_UI_I2C_CANCEL;
        if (bottom && m->i2c_ready) {
            const unsigned addr = found_address(m, m->found_page * 3u);
            if (addr) m->address = addr;
            m->register_valid = false;
            return nav(m, OPAL_UI_I2C_REGISTER);
        }
        if (!m->scanning && m->i2c_ready) {
            for (unsigned i = 0; i < 3; ++i) {
                if (!hit(p, 30 + (int)i * 134, 299, 126, 46)) continue;
                const unsigned addr = found_address(m, m->found_page * 3u + i);
                if (!addr) return OPAL_UI_NONE;
                m->address = addr;
                m->register_valid = false;
                return nav(m, OPAL_UI_I2C_REGISTER);
            }
            if (hit(p, 49, 348, 60, 26) && m->found_page > 0) {
                --m->found_page;
                return OPAL_UI_NAV;
            }
            if (hit(p, 351, 348, 60, 26) && (m->found_page + 1u) * 3u < m->found_count) {
                ++m->found_page;
                return OPAL_UI_NAV;
            }
        }
        break;
    case OPAL_UI_I2C_REGISTER:
        for (unsigned i = 0; i < 3; ++i) {
            if (!hit(p, 24 + (int)i * 140, 112, 132, 69)) continue;
            const uint8_t values[] = {m->address, m->reg, m->value};
            m->edit_field = i;
            m->edit_value = values[i];
            m->edit_digits = 0;
            return nav(m, OPAL_UI_I2C_EDIT);
        }
        if (m->i2c_ready && !m->scanning) {
            if (bottom_left) return OPAL_UI_I2C_READ;
            if (bottom_right) return nav(m, OPAL_UI_I2C_CONFIRM);
        }
        break;
    case OPAL_UI_I2C_EDIT: {
        const int i = tapped_hex_digit(p);
        if (i >= 0) {
            if (m->edit_digits == 1) {
                m->edit_value = (uint8_t)(m->edit_value * 16u + i);
                m->edit_digits = 2;
            } else {
                m->edit_value = i;
                m->edit_digits = 1;
            }
            return OPAL_UI_NAV;
        }
        if (hit(p, 24, 391, 132, 51)) {
            m->edit_value >>= 4;
            m->edit_digits = m->edit_digits > 1 ? 1 : 0;
            return OPAL_UI_NAV;
        }
        if (hit(p, 164, 391, 132, 51)) {
            m->edit_value = 0;
            m->edit_digits = 0;
            return OPAL_UI_NAV;
        }
        if (hit(p, 304, 391, 132, 51) && (m->edit_field || (m->edit_value >= 8 && m->edit_value < 0x78))) {
            uint8_t *fields[] = {&m->address, &m->reg, &m->value};
            *fields[m->edit_field] = m->edit_value;
            m->register_valid = false;
            return nav(m, OPAL_UI_I2C_REGISTER);
        }
        break;
    }
    case OPAL_UI_I2C_CONFIRM:
        if (bottom_left) return nav(m, OPAL_UI_I2C_REGISTER);
        if (bottom_right && m->i2c_ready && !m->scanning) {
            m->page = OPAL_UI_I2C_REGISTER;
            m->register_valid = false;
            return OPAL_UI_I2C_WRITE;
        }
        break;
    case OPAL_UI_GPIO:
    case OPAL_UI_GPIO_PICK: {
        const unsigned pin = tapped_pin(p);
        const bool picking_pwm = m->page == OPAL_UI_GPIO_PICK;
        if (pin && (picking_pwm ? opal_pin_can_gpio(pin, m->tf_enabled, m->pin_owner) : !pin_used_by_tf(m, pin))) {
            m->pin = pin;
            return picking_pwm ? nav(m, OPAL_UI_PWM) : OPAL_UI_NAV;
        }
        if (picking_pwm) break;
        if (hit(p, 292, 391, 144, 51)) { m->tf_back = OPAL_UI_GPIO; return nav(m, OPAL_UI_TF); }
        if (pin_used_by_tf(m, m->pin)) break;
        if (hit(p, 24, 391, 127, 51)) {
            m->page = OPAL_UI_GPIO_STATE;
            return OPAL_UI_GPIO_INPUT;
        }
        if (hit(p, 158, 391, 127, 51)) {
            return pin_owned(m, m->pin, m->gpio_output_mask) ? OPAL_UI_RELEASE_PIN : nav(m, OPAL_UI_GPIO_LEVEL);
        }
        break;
    }
    case OPAL_UI_GPIO_LEVEL:
        if (bottom) return nav(m, OPAL_UI_GPIO);
        if (!pin_used_by_tf(m, m->pin) && (hit(p, 24, 289, 201, 73) || hit(p, 233, 289, 203, 73))) {
            m->output_high = x >= 233;
            return nav(m, OPAL_UI_GPIO_CONFIRM);
        }
        break;
    case OPAL_UI_GPIO_CONFIRM:
        if (bottom_left) return nav(m, OPAL_UI_GPIO_LEVEL);
        if (bottom_right && !pin_used_by_tf(m, m->pin)) {
            m->page = OPAL_UI_GPIO_STATE;
            return m->output_high ? OPAL_UI_GPIO_HIGH : OPAL_UI_GPIO_LOW;
        }
        break;
    case OPAL_UI_GPIO_STATE:
        if (bottom) {
            m->page = OPAL_UI_GPIO;
            return pin_owned(m, m->pin, m->gpio_input_mask | m->gpio_output_mask) ? OPAL_UI_RELEASE_PIN : OPAL_UI_NAV;
        }
        break;
    case OPAL_UI_PWM:
        if (hit(p, 115, 224, 230, 47)) return edit_rate(m, false);
        if (hit(p, 96, 313, 268, 44)) return nav(m, OPAL_UI_GPIO_PICK);
        if (m->active_pwm_pin && bottom_left) return OPAL_UI_PWM_RELEASE;
        if ((m->active_pwm_pin ? bottom_right : bottom) && pwm_can_apply(m))
            return nav(m, OPAL_UI_PWM_CONFIRM);
        break;
    case OPAL_UI_PWM_CONFIRM:
        if (bottom_left) return nav(m, OPAL_UI_PWM);
        if (bottom_right && pwm_can_apply(m)) {
            m->page = OPAL_UI_PWM;
            return OPAL_UI_PWM_APPLY;
        }
        break;
    case OPAL_UI_STATUS: {
        const int row = tapped_row(p, 251, 60, 3);
        if (row == 0) return nav(m, OPAL_UI_SENSORS);
        if (row == 1) { m->tf_back = OPAL_UI_STATUS; return nav(m, OPAL_UI_TF); }
        if (row == 2) return nav(m, OPAL_UI_DIAGNOSTICS);
        break;
    }
    case OPAL_UI_TF:
        if (bottom) return OPAL_UI_TF_TOGGLE;
        break;
    case OPAL_UI_SENSORS:
        if (tapped_row(p, 106, 77, 4) == 3) {
            m->imu_back = OPAL_UI_SENSORS;
            return nav(m, OPAL_UI_IMU);
        }
        break;
    case OPAL_UI_DIAGNOSTICS:
    case OPAL_UI_SHORTCUTS:
        break;
    case OPAL_UI_SETTINGS: {
        const int row = tapped_row(p, 103, 61, 5);
        if (row == 0) return nav(m, OPAL_UI_DISPLAY);
        if (row == 1) { m->feedback_back = OPAL_UI_SETTINGS; return nav(m, OPAL_UI_FEEDBACK); }
        if (row == 2) { m->tf_back = OPAL_UI_SETTINGS; return nav(m, OPAL_UI_TF); }
        if (row == 3) return nav(m, OPAL_UI_SHORTCUTS);
        if (row == 4) return OPAL_UI_REPLAY;
        break;
    }
    case OPAL_UI_DISPLAY:
        for (unsigned i = 0; i < sizeof(sleep_options) / sizeof(sleep_options[0]); ++i) {
            if (!hit(p, (i & 1U) ? 234 : 32, i < 2 ? 299 : 369, 194, 60)) continue;
            if (m->auto_sleep_s == sleep_options[i]) return OPAL_UI_NONE;
            m->auto_sleep_s = sleep_options[i];
            return OPAL_UI_BRIGHTNESS;
        }
        break;
    case OPAL_UI_FEEDBACK: {
        if (hit(p, 349, 41, 87, 50)) { m->sound = !m->sound; return OPAL_UI_SOUND; }
        if (bottom) return OPAL_UI_FEEDBACK_TEST;
        break;
    }
    case OPAL_UI_LAB: {
        const int row = tapped_row(p, 104, 77, 4);
        if (row == 0) { m->power_back = OPAL_UI_LAB; return nav(m, OPAL_UI_POWER); }
        if (row == 1) { m->tf_back = OPAL_UI_LAB; return nav(m, OPAL_UI_TF); }
        if (row == 2) { m->imu_back = OPAL_UI_LAB; return nav(m, OPAL_UI_IMU); }
        if (row == 3) return nav(m, OPAL_UI_LAB_MORE);
        break;
    }
    case OPAL_UI_LAB_MORE: {
        const int row = tapped_row(p, 108, 93, 2);
        if (row == 0) { m->uart_back = OPAL_UI_LAB_MORE; return nav(m, OPAL_UI_UART); }
        if (row == 1) { m->feedback_back = OPAL_UI_LAB_MORE; return nav(m, OPAL_UI_FEEDBACK); }
        break;
    }
    case OPAL_UI_QUICK:
        if (hit(p, 32, 268, 194, 66)) { m->sound = !m->sound; return OPAL_UI_SOUND; }
        if (hit(p, 234, 268, 194, 66)) { m->status_back = OPAL_UI_QUICK; return nav(m, OPAL_UI_STATUS); }
        if (hit(p, 32, 345, 194, 66)) { m->tf_back = OPAL_UI_QUICK; return nav(m, OPAL_UI_TF); }
        if (hit(p, 234, 345, 194, 66)) { m->settings_back = OPAL_UI_QUICK; return nav(m, OPAL_UI_SETTINGS); }
        break;
    case OPAL_UI_UART:
        if (bottom_left) return m->uart_open ? OPAL_UI_UART_CLOSE : OPAL_UI_UART_OPEN;
        if (bottom_right && m->uart_open && !m->uart_faulted) return OPAL_UI_UART_SEND;
        if (hit(p, UART_PRESET_X + 3 * UART_PRESET_STEP, UART_PRESET_Y, UART_PRESET_W, 40))
            return nav(m, OPAL_UI_UART_PACKET);
        for (int i = 0; i < (int)(sizeof(uart_presets) / sizeof(*uart_presets)); ++i) {
            if (hit(p, UART_PRESET_X + i * UART_PRESET_STEP, UART_PRESET_Y, UART_PRESET_W, 40) &&
                m->uart_preset != i) {
                m->uart_preset = (uint8_t)i;
                return OPAL_UI_NAV;
            }
        }
        if (!m->uart_open && hit(p, 24, 130, 412, 83)) return edit_rate(m, true);
        break;
    case OPAL_UI_RATE_EDIT: return rate_touch(m, p);
    case OPAL_UI_FREQCALC:
    case OPAL_UI_FREQCALC_EDIT: return freqcalc_touch(m, x, y);
    case OPAL_UI_UART_PACKET: {
        const int digit = tapped_hex_digit(p);
        if (digit >= 0 && m->uart_tx_length < OPAL_UI_UART_TX_BYTES) {
            if (m->uart_tx_half) {
                m->uart_tx_bytes[m->uart_tx_length++] = (uint8_t)(m->uart_tx_nibble * 16 + digit);
            } else {
                m->uart_tx_nibble = (uint8_t)digit;
            }
            m->uart_tx_half = !m->uart_tx_half;
            return OPAL_UI_NAV;
        }
        if (hit(p, 24, 391, 132, 51)) {
            if (!m->uart_tx_half && !m->uart_tx_length) break;
            if (!m->uart_tx_half)
                m->uart_tx_nibble = m->uart_tx_bytes[--m->uart_tx_length] >> 4;
            m->uart_tx_half = !m->uart_tx_half;
            return OPAL_UI_NAV;
        }
        if (hit(p, 164, 391, 132, 51) && (m->uart_tx_half || m->uart_tx_length)) {
            m->uart_tx_length = 0;
            m->uart_tx_half = false;
            return OPAL_UI_NAV;
        }
        if (hit(p, 304, 391, 132, 51) && uart_packet_sendable(m)) {
            m->page = OPAL_UI_UART;
            return OPAL_UI_UART_SEND_PACKET;
        }
        break;
    }
    case OPAL_UI_POWER: {
        const unsigned selected = min(m->power_rail, OPAL_UI_POWER_RAILS - 1);
        const unsigned bit = 1U << selected;
        const bool enabled = (m->power_enabled_mask & bit) != 0;
        const bool valid = (m->power_valid_mask & bit) != 0;
        for (int i = 0; i < OPAL_UI_POWER_RAILS; ++i) {
            if (hit(p, 24 + i * 209, 108, 203, 65) && m->power_rail != i) {
                m->power_rail = (uint8_t)i;
                return OPAL_UI_NAV;
            }
        }
        if (bottom && enabled) return OPAL_UI_POWER_DISABLE;
        if (bottom && valid && opal_ui_power_target_mv(m)) return nav(m, OPAL_UI_POWER_CONFIRM);
        if (!enabled) {
            for (int i = 0; i < (int)(sizeof(*power_presets) / sizeof(**power_presets)); ++i) {
                if (hit(p, 24 + i * 83, 292, 80, 52) && m->power_select[selected] != i) {
                    m->power_select[selected] = (uint8_t)i;
                    return OPAL_UI_NAV;
                }
            }
        }
        break;
    }
    case OPAL_UI_POWER_CONFIRM: {
        if (bottom_left) return nav(m, OPAL_UI_POWER);
        const unsigned selected = min(m->power_rail, OPAL_UI_POWER_RAILS - 1);
        const unsigned bit = 1U << selected;
        if (bottom_right && (m->power_valid_mask & bit) && !(m->power_enabled_mask & bit) &&
            opal_ui_power_target_mv(m)) {
            m->page = OPAL_UI_POWER;
            return OPAL_UI_POWER_ENABLE;
        }
        break;
    }
    case OPAL_UI_IMU:
        if (bottom) {
            m->photo_back = OPAL_UI_IMU;
            return nav(m, OPAL_UI_PHOTO);
        }
        break;
    case OPAL_UI_IDLE:
        if (hit(p, 323, 27, 113, 44)) {
            m->status_back = OPAL_UI_IDLE;
            return nav(m, OPAL_UI_STATUS);
        }
        if (hit(p, PET_GUIDE_X, PET_GUIDE_Y, PET_GUIDE_W, PET_GUIDE_H))
            return nav(m, OPAL_UI_PET_GUIDE);
        break;
    case OPAL_UI_PET_GUIDE:
        if (pet_has_catalog(m)) {
            if (m->pet_guide_map) {
                for (unsigned i = 0; i < sizeof(pet_map_regions) / sizeof(pet_map_regions[0]); ++i) {
                    const int left = 24 + (int)(i % PET_MAP_COLS) * PET_CATALOG_TAB_STEP;
                    const int top = PET_MAP_CHIP_Y + (int)(i / PET_MAP_COLS) * PET_MAP_CHIP_STEP;
                    if (hit(p, left, top, PET_MAP_CHIP_W, PET_MAP_CHIP_H)) {
                        if (m->pet_map_region == i) return OPAL_UI_NONE;
                        m->pet_map_region = i;
                        return OPAL_UI_NAV;
                    }
                }
                const unsigned region = pet_map_selected(m);
                const unsigned hold = pet_map_regions[region].hold;
                unsigned action = OPAL_INTERACTION_NONE;
                if (hit(p, 24, PET_MAP_ACTION_Y, hold ? PET_MAP_ACTION_W : 412, PET_MAP_ACTION_H))
                    action = pet_map_regions[region].tap;
                else if (hold && hit(p, 234, PET_MAP_ACTION_Y, PET_MAP_ACTION_W, PET_MAP_ACTION_H))
                    action = hold;
                if (action && (m->pet_preview_mask & (1U << action))) {
                    m->pet_preview_action = action;
                    return OPAL_UI_PREVIEW_INTERACTION;
                }
                return OPAL_UI_NONE;
            }
            if (hit(p, PET_MAP_ENTRY_X, PET_MAP_ENTRY_Y, PET_MAP_ENTRY_W, PET_MAP_ENTRY_H)) {
                m->pet_guide_map = true;
                return OPAL_UI_NAV;
            }
            for (unsigned i = 0; i < PET_CATALOG_GROUPS; ++i)
                if (hit(p, 24 + (int)i * PET_CATALOG_TAB_STEP, PET_CATALOG_TAB_Y,
                        PET_CATALOG_TAB_W, PET_CATALOG_TAB_H)) {
                    if (m->pet_guide_tab == i) return OPAL_UI_NONE;
                    m->pet_guide_tab = i;
                    return OPAL_UI_NAV;
                }
            const uint8_t *group = pet_catalog_groups[m->pet_guide_tab < PET_CATALOG_GROUPS ? m->pet_guide_tab : 0];
            for (unsigned i = 0; i < sizeof(pet_catalog_groups[0]) && group[i]; ++i)
                if (hit(p, 24, PET_CATALOG_TOP + (int)i * PET_CATALOG_STEP, 412, PET_CATALOG_HEIGHT) &&
                    (m->pet_preview_mask & (1U << group[i]))) {
                    const unsigned chosen = group[i];
                    if (chosen == OPAL_INTERACTION_THUMB) return OPAL_UI_PREVIEW_THUMB;
                    if (chosen == OPAL_INTERACTION_REACH) return OPAL_UI_PREVIEW_REACH;
                    if (chosen == OPAL_INTERACTION_YAWN) return OPAL_UI_PREVIEW_YAWN;
                    m->pet_preview_action = chosen;
                    return OPAL_UI_PREVIEW_INTERACTION;
                }
            return OPAL_UI_NONE;
        }
        for (unsigned i = 0; i < sizeof(pet_guide_rows) / sizeof(pet_guide_rows[0]); ++i)
            if (hit(p, 24, PET_GUIDE_ROW_TOP + (int)i * PET_GUIDE_ROW_STEP, 412, PET_GUIDE_ROW_HEIGHT))
                return pet_guide_rows[i].preview;
        break;
    case OPAL_UI_APPS:
    case OPAL_UI_APPS_TOOLS:
    case OPAL_UI_APPS_MORE: return apps_touch(m, p);
    case OPAL_UI_STOPWATCH:
    case OPAL_UI_COUNTER:
    case OPAL_UI_FOCUS:
    case OPAL_UI_COIN: return mini_touch(m, p);
    case OPAL_UI_RGB_PANEL: return rgb_panel_touch(m, p.x, p.y);
    case OPAL_UI_ENGINEERING_APPS:
    case OPAL_UI_PIN_GUIDE:
    case OPAL_UI_UNITS:
    case OPAL_UI_BASES:
    case OPAL_UI_RESISTOR:
    case OPAL_UI_OHM: return engineering_touch(m, x, y);
    case OPAL_UI_DEVICE_APPS:
    case OPAL_UI_BATTERY_TREND:
    case OPAL_UI_SCREEN_TEST:
    case OPAL_UI_TILT_ALARM:
    case OPAL_UI_METRONOME: return device_apps_touch(m, x, y);
    case OPAL_UI_SMART_HOME:
        if (hit(p, 24, 321, 412, 52) && m->smart.connected && m->smart.light_valid && !m->smart.pending)
            return OPAL_UI_SMART_TOGGLE;
        if (hit(p, 24, 389, 412, 52) && !m->smart.pending) return OPAL_UI_SMART_REFRESH;
        break;
    case OPAL_UI_DAP:
    case OPAL_UI_STLINK:
    case OPAL_UI_WCHLINK: break;
    case OPAL_UI_PHOTO:
        if (hit(p, 351, 24, 85, 46)) return OPAL_UI_PHOTO_RECENTER;
        break;
    }
    return OPAL_UI_NONE;
}

opal_ui_action_t opal_ui_contact(opal_ui_model_t *m, opal_ui_contact_t *contact,
                                bool pressed, bool down, uint16_t x, uint16_t y)
{
    if (pressed && down) {
        const uint8_t slider = drag_control(m->page, (point_t){x, y});
        *contact = (opal_ui_contact_t){
            .page = m->page, .first_x = x, .first_y = y, .x = x, .y = y,
            .active = true, .slider = slider != DRAG_NONE,
        };
        m->drag = slider;
        return slider ? opal_ui_drag(m, x, y) : OPAL_UI_NONE;
    }
    if (!contact->active) return OPAL_UI_NONE;
    if (contact->page != m->page) {
        contact->active = false;
        m->drag = DRAG_NONE;
        return OPAL_UI_NONE;
    }
    if (down) {
        contact->x = x;
        contact->y = y;
        const int dx = (int)x - contact->first_x, dy = (int)y - contact->first_y;
        contact->travel = max(contact->travel, max(abs(dx), abs(dy)));
        return contact->slider ? opal_ui_drag(m, x, y) : OPAL_UI_NONE;
    }

    contact->active = false;
    m->drag = DRAG_NONE;
    if (contact->slider) return OPAL_UI_NONE;
    const int dx = (int)contact->x - contact->first_x, dy = (int)contact->y - contact->first_y;
    if (contact->first_y < 24 && dy >= 76 && dy > abs(dx) * 2 &&
        (m->page == OPAL_UI_HOME || m->page == OPAL_UI_IDLE)) {
        m->quick_back = m->page;
        return nav(m, OPAL_UI_QUICK);
    }
    const bool color_test = m->page == OPAL_UI_SCREEN_TEST && m->devices.screen_color;
    const bool back_edge = contact->first_x < 24 && contact->first_y >= 82 && contact->first_y < 374;
    if ((color_test || back_edge) && dx >= 80 && dx > abs(dy) * 2) return back_to(m);
    if (contact->travel > 17) return OPAL_UI_NONE;
    if (m->page == OPAL_UI_PWM && m->active_pwm_pin &&
        bottom_button((point_t){contact->first_x, contact->first_y}) !=
        bottom_button((point_t){contact->x, contact->y})) return OPAL_UI_NONE;
    switch (m->page) {
    case OPAL_UI_I2C_CONFIRM:
    case OPAL_UI_GPIO_CONFIRM:
    case OPAL_UI_PWM_CONFIRM:
    case OPAL_UI_POWER_CONFIRM:
        if (bottom_button((point_t){contact->first_x, contact->first_y}) !=
            bottom_button((point_t){contact->x, contact->y})) return OPAL_UI_NONE;
        break;
    default: break;
    }
    return opal_ui_touch(m, contact->first_x, contact->first_y);
}
