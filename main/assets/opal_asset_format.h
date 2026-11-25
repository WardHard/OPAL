#ifndef OPAL_ASSET_FORMAT_H
#define OPAL_ASSET_FORMAT_H

#include <stdint.h>

/* Little-endian fields. No casting of potentially unaligned embedded data. */
#define OPAL_ASSET_MAGIC "OPAL"
#define OPAL_ASSET_HEADER_BYTES 24U
#define OPAL_ASSET_ENTRY_BYTES 8U
#define OPAL_ASSET_JPEG_VERSION 1U
#define OPAL_ASSET_RGB565_ZLIB_VERSION 2U
#define OPAL_ASSET_RGB565_BE_LZ4_STRIPES_VERSION 3U
#define OPAL_ASSET_RGB565_BE_LZ4_ALIAS_VERSION 4U
#define OPAL_ASSET_STRIPE_RAW_FLAG UINT32_C(0x80000000)
#define OPAL_ASSET_STRIPE_SIZE_MASK UINT32_C(0x7fffffff)
#define OPAL_ASSET_STRIPE_ALIAS_FLAG UINT32_C(0x40000000)
#define OPAL_ASSET_STRIPE_ALIAS_MASK UINT32_C(0x3fffffff)
#define OPAL_ASSET_STRIPE_HEADER_BYTES 4U

typedef struct {
    uint8_t magic[4];
    uint16_t version;
    uint16_t width;
    uint16_t height;
    uint16_t stripe_rows; /* v3: even rows per independently decoded stripe. v1/v2: reserved. */
    uint32_t frame_count;
    uint32_t fps_num;
    uint32_t fps_den;
} opal_asset_header_t;

typedef struct {
    uint32_t offset;
    uint32_t size;
} opal_asset_entry_t;

/* v3 and v4 entries: ceil(height/stripe_rows) blocks per frame. Each block begins
 * with a little-endian uint32 stored size (bit31 marks an uncompressed block),
 * then its bytes. LZ4 blocks are independent, bounded, and decode to
 * width * min(stripe_rows, remaining_rows) * 2 bytes. RGB565 big-endian output
 * is in native panel wire order; do not swap at runtime. No frame dependencies.
 * v4 bit30 marks a standalone reference to a preceding literal block header,
 * using an absolute asset offset in bits 0..29. The referenced header cannot
 * itself be a reference. A reference uses four bytes with no adjacent payload.
 * v2 entries: independent zlib streams, exact output width*height*2 bytes.
 * Pixels are RGB565 little endian; LVGL/panel byte swapping is done at runtime.
 * v1 entries: independent, nonprogressive baseline JPEG images.
 */

#endif
