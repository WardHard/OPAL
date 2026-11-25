#include "photo_atlas.h"

#include <limits.h>
#include <string.h>
#include "esp_jpeg_dec.h"

enum { HEADER_BYTES = 24, ENTRY_BYTES = 8, MAX_GRID_SIDE = 31 };

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool block_range(const photo_atlas_t *atlas, size_t index,
                        uint32_t *offset, uint32_t *length)
{
    const uint8_t *entry = atlas->data + HEADER_BYTES + index * ENTRY_BYTES;
    *offset = le32(entry);
    *length = le32(entry + 4);
    const size_t payload_bytes = atlas->size - atlas->payload;
    return *offset <= payload_bytes &&
           *length >= 4 && *length <= INT_MAX &&
           *length <= payload_bytes - *offset;
}

bool photo_atlas_open(photo_atlas_t *atlas, const uint8_t *data, size_t size)
{
    if (!atlas) return false;
    *atlas = (photo_atlas_t){0};
    if (!data || size < HEADER_BYTES || memcmp(data, "OPJ1", 4) ||
        le16(data + 4) != 1 || le16(data + 6) != PHOTO_WIDTH ||
        le16(data + 8) != PHOTO_HEIGHT || le16(data + 14) != 0) return false;

    const uint16_t cols = le16(data + 10), rows = le16(data + 12);
    if (!(cols & 1U) || !(rows & 1U) || cols > MAX_GRID_SIDE || rows > MAX_GRID_SIDE) return false;
    const size_t count = (size_t)cols * rows;
    const size_t payload = le32(data + 20);
    if (le32(data + 16) != count || payload < HEADER_BYTES + count * ENTRY_BYTES ||
        payload >= size) return false;

    const photo_atlas_t candidate = {.data=data, .size=size, .payload=payload, .cols=cols, .rows=rows};
    for (size_t i = 0; i < count; ++i) {
        uint32_t offset, length;
        if (!block_range(&candidate, i, &offset, &length)) return false;
        const uint8_t *block = data + payload + offset;
        if (block[0] != 0xff || block[1] != 0xd8 ||
            block[length - 2] != 0xff || block[length - 1] != 0xd9) return false;
    }
    *atlas = candidate;
    return true;
}

bool photo_atlas_decode(const photo_atlas_t *atlas, uint16_t col, uint16_t row,
                        uint8_t *frame, size_t frame_capacity)
{
    if (!atlas || !atlas->data || !frame || frame_capacity < PHOTO_FRAME_BYTES ||
        ((uintptr_t)frame & 15U) || col >= atlas->cols || row >= atlas->rows) return false;
    uint32_t offset, length;
    if (!block_range(atlas, (size_t)row * atlas->cols + col, &offset, &length)) return false;

    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_BE;
    jpeg_dec_handle_t decoder = NULL;
    if (jpeg_dec_open(&config, &decoder) != JPEG_ERR_OK) return false;
    jpeg_dec_io_t io = {
        .inbuf=(uint8_t *)(atlas->data + atlas->payload + offset),
        .inbuf_len=(int)length,
        .outbuf=frame,
    };
    jpeg_dec_header_info_t info = {0};
    int output_bytes = 0;
    const bool result = jpeg_dec_parse_header(decoder, &io, &info) == JPEG_ERR_OK &&
        info.width == PHOTO_WIDTH && info.height == PHOTO_HEIGHT &&
        jpeg_dec_get_outbuf_len(decoder, &output_bytes) == JPEG_ERR_OK &&
        output_bytes == PHOTO_FRAME_BYTES &&
        jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
    jpeg_dec_close(decoder);
    return result;
}
