#include "opal_animation.h"

#include <limits.h>
#include <string.h>
#include "lz4.h"
#include "opal_asset_format.h"

static uint16_t u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool opal_animation_frame(const opal_animation_t *a, uint32_t index, opal_frame_t *f)
{
    if (!a || !f || index >= a->frame_count) return false;
    const uint8_t *entry = a->data + OPAL_ASSET_HEADER_BYTES + index * OPAL_ASSET_ENTRY_BYTES;
    const uint32_t offset = u32(entry), bytes = u32(entry + 4);
    const size_t start = OPAL_ASSET_HEADER_BYTES + a->frame_count * OPAL_ASSET_ENTRY_BYTES;
    if (offset < start || offset > a->size || bytes == 0 || bytes > a->size - offset) return false;
    *f = (opal_frame_t){.cursor = a->data + offset, .end = a->data + offset + bytes};
    return true;
}

bool opal_animation_strip(const opal_animation_t *a, opal_frame_t *f, opal_strip_t *s)
{
    if (!a || !f || !s || f->y >= a->height || f->cursor > f->end ||
        (size_t)(f->end - f->cursor) < OPAL_ASSET_STRIPE_HEADER_BYTES) return false;
    uint32_t descriptor = u32(f->cursor);
    const bool aliases = a->version == OPAL_ASSET_RGB565_BE_LZ4_ALIAS_VERSION;
    const bool reference = aliases && (descriptor & OPAL_ASSET_STRIPE_ALIAS_FLAG) != 0;
    const uint32_t mask = aliases ? OPAL_ASSET_STRIPE_ALIAS_MASK : OPAL_ASSET_STRIPE_SIZE_MASK;
    const uint8_t *const header = f->cursor;
    f->cursor += OPAL_ASSET_STRIPE_HEADER_BYTES;
    const uint8_t *payload = f->cursor;
    size_t available = (size_t)(f->end - f->cursor);
    if (reference) {
        const size_t offset = descriptor & mask;
        const size_t start = OPAL_ASSET_HEADER_BYTES + a->frame_count * OPAL_ASSET_ENTRY_BYTES;
        const size_t current = (size_t)(header - a->data);
        if ((descriptor & OPAL_ASSET_STRIPE_RAW_FLAG) || offset < start ||
            offset >= current || current - offset < OPAL_ASSET_STRIPE_HEADER_BYTES) return false;
        const uint8_t *literal = a->data + offset;
        descriptor = u32(literal);
        if (descriptor & OPAL_ASSET_STRIPE_ALIAS_FLAG) return false;
        payload = literal + OPAL_ASSET_STRIPE_HEADER_BYTES;
        available = current - offset - OPAL_ASSET_STRIPE_HEADER_BYTES;
    }
    const uint32_t bytes = descriptor & mask;
    const uint16_t remaining = a->height - f->y;
    const uint16_t rows = remaining < a->strip_rows ? remaining : a->strip_rows;
    const bool raw = (descriptor & OPAL_ASSET_STRIPE_RAW_FLAG) != 0;
    if (!bytes || bytes > INT_MAX || bytes > available ||
        (raw && bytes != (uint32_t)a->width * rows * 2U)) return false;
    *s = (opal_strip_t){.data = payload, .size = bytes, .y = f->y, .rows = rows, .raw = raw};
    if (!reference) f->cursor += bytes;
    f->y += rows;
    return f->y != a->height || f->cursor == f->end;
}

bool opal_animation_open(opal_animation_t *a, const uint8_t *data, size_t size)
{
    if (!a || !data || size < OPAL_ASSET_HEADER_BYTES || memcmp(data, OPAL_ASSET_MAGIC, 4)) return false;
    const uint16_t version = u16(data + 4);
    if (version != OPAL_ASSET_RGB565_BE_LZ4_STRIPES_VERSION &&
        version != OPAL_ASSET_RGB565_BE_LZ4_ALIAS_VERSION) return false;
    *a = (opal_animation_t){.data = data, .size = size, .width = u16(data + 6),
        .height = u16(data + 8), .strip_rows = u16(data + 10), .version = version, .frame_count = u32(data + 12),
        .fps_num = u32(data + 16), .fps_den = u32(data + 20)};
    if (!a->width || a->width > 460 || !a->height || a->height > 460 ||
        (a->width & 1) || (a->height & 1) || !a->strip_rows || (a->strip_rows & 1) ||
        a->strip_rows > a->height || !a->frame_count || a->frame_count > 600 ||
        !a->fps_num || !a->fps_den || a->fps_den > 1001 || a->fps_num > a->fps_den * 120U ||
        a->frame_count > (size - OPAL_ASSET_HEADER_BYTES) / OPAL_ASSET_ENTRY_BYTES) return false;
    const uint64_t duration = (uint64_t)a->frame_count * a->fps_den * 1000000 / a->fps_num;
    if (!duration || duration > 10000000) return false;
    for (uint32_t index = 0; index < a->frame_count; ++index) {
        opal_frame_t f;
        opal_strip_t strip;
        if (!opal_animation_frame(a, index, &f)) return false;
        while (f.y < a->height) if (!opal_animation_strip(a, &f, &strip)) return false;
    }
    return true;
}

int opal_animation_decode_result(const opal_animation_t *a, const opal_strip_t *s,
                           uint8_t *output, size_t capacity)
{
    if (!a || !s || !output || !s->data || !s->rows || s->rows > a->strip_rows ||
        s->y >= a->height || s->rows > a->height - s->y || s->size > INT_MAX) return INT_MIN;
    const size_t bytes = (size_t)a->width * s->rows * 2U;
    if (bytes > capacity || bytes > INT_MAX) return INT_MIN;
    if (s->raw) {
        if (s->size != bytes) return INT_MIN;
        memcpy(output, s->data, bytes);
        return (int)bytes;
    }
    return LZ4_decompress_safe((const char *)s->data, (char *)output, (int)s->size, (int)bytes);
}

bool opal_animation_decode(const opal_animation_t *a, const opal_strip_t *s,
                           uint8_t *output, size_t capacity)
{
    const int decoded = opal_animation_decode_result(a, s, output, capacity);
    return decoded >= 0 && (size_t)decoded == (size_t)a->width * s->rows * 2U;
}

uint64_t opal_animation_deadline(const opal_animation_t *a, uint64_t frame)
{
    const uint64_t unit = (uint64_t)a->fps_den * 1000000;
    return (frame / a->fps_num) * unit + (frame % a->fps_num) * unit / a->fps_num;
}

uint64_t opal_animation_next(const opal_animation_t *a, uint64_t previous, uint64_t elapsed_us)
{
    const uint64_t unit = (uint64_t)a->fps_den * 1000000;
    uint64_t next = (elapsed_us / unit) * a->fps_num + (elapsed_us % unit) * a->fps_num / unit;
    if (next <= previous) next = previous + 1;
    /* Preserve frame zero at a loop boundary, even when late, without replaying a backlog. */
    if (next / a->frame_count > previous / a->frame_count) next -= next % a->frame_count;
    return next;
}

uint8_t opal_animation_fade_level(uint64_t elapsed_us, uint64_t duration_us, uint8_t peak)
{
    if (!duration_us || elapsed_us >= duration_us) return 0;
    /* The validated animation is at most ten seconds, so the product fits. */
    return (uint8_t)(((duration_us - elapsed_us) * peak + duration_us / 2) / duration_us);
}

