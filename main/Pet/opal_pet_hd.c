#include "opal_pet_hd.h"
#include "opal_pet_action_frames.h"

#include <limits.h>
#include <string.h>
#include "esp_jpeg_dec.h"
#include "esp_rom_crc.h"
#ifdef OPAL_ACTION_ATLAS_CROP_REF
#include "esp_heap_caps.h"
#endif

enum {
    HEADER_BYTES = 32,
    ENTRY_BYTES = 16,
    MIN_PAYLOAD_FIRST = HEADER_BYTES + OPAL_PET_HD_BASE_COUNT * ENTRY_BYTES,
    MASK_INDEX_BYTES = 2 * (OPAL_PET_HD_SIZE + 1),
    EYE_HEADER_BYTES = 4,
    EYE_ROW_BYTES = 6,
    PATCH_DIRECTORY_HEADER_BYTES = 4,
    PATCH_DIRECTORY_ENTRY_BYTES = 8,
    RGB565_ROW_BYTES = 2 * OPAL_PET_HD_SIZE,
};

static uint16_t read16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool payload_range(size_t minimum, size_t size, uint32_t offset, uint32_t length)
{
    return offset >= minimum && offset <= size && length <= size - offset;
}

size_t opal_pet_hd_extended_size(const uint8_t header[OPAL_PET_HD_HEADER_PREFIX_BYTES])
{
    if (memcmp(header, "OPH3", 4) || read16(header + 4U) != 3U ||
        read16(header + 6U) != OPAL_PET_HD_SIZE || read16(header + 10U) != ENTRY_BYTES) return 0;
    const unsigned count = read16(header + 8U);
    const uint32_t total = read32(header + 12U);
    if (count <= OPAL_PET_HD_COUNT || count > OPAL_PET_HD_MAX_POSES ||
        total < HEADER_BYTES + count * ENTRY_BYTES || total > OPAL_PET_HD_ASSET_LIMIT) return 0;
    return total;
}

unsigned opal_pet_hd_pose_count(const opal_pet_hd_t *atlas)
{
    return atlas && atlas->data && atlas->size >= MIN_PAYLOAD_FIRST ? read16(atlas->data + 8U) : 0;
}

unsigned opal_pet_hd_patch_count(const opal_pet_hd_t *atlas)
{
    const unsigned poses = opal_pet_hd_pose_count(atlas);
    if (!poses) return 0;
    if (poses < OPAL_PET_HD_HORIZONTAL_COUNT) return 1;
    return read16(atlas->data + read32(atlas->data + 28U));
}

static const uint8_t *entry_at(const opal_pet_hd_t *atlas, unsigned pose)
{
    if (pose >= opal_pet_hd_pose_count(atlas)) return NULL;
    return atlas->data + HEADER_BYTES + pose * ENTRY_BYTES;
}

static const uint8_t *alpha_runs(const uint8_t *mask, size_t size, unsigned row, unsigned *count)
{
    if (size < MASK_INDEX_BYTES || row >= OPAL_PET_HD_SIZE) return NULL;
    const uint16_t start = read16(mask + 2 * row);
    const uint16_t end = read16(mask + 2 * (row + 1));
    if (start >= end || end > size - MASK_INDEX_BYTES) return NULL;
    *count = end - start;
    return mask + MASK_INDEX_BYTES + start;
}

static bool decode_alpha_row(const uint8_t *mask, size_t size, unsigned row, uint8_t *out)
{
    unsigned length;
    const uint8_t *tokens = alpha_runs(mask, size, row, &length);
    if (!tokens) return false;

    unsigned x = 0;
    for (unsigned i = 0; i < length; ++i) {
        const unsigned token = tokens[i];
        unsigned count = 1, alpha;
        if (token < 128U) {
            count = token + 1U;
            alpha = 0;
        } else if (token < 240U) {
            count = token - 127U;
            alpha = 15;
        } else if (token < 254U) {
            alpha = token - 239U;
        } else {
            return false;
        }
        if (count > OPAL_PET_HD_SIZE - x) return false;
        if (out) memset(out + x, (int)alpha, count);
        x += count;
    }
    return x == OPAL_PET_HD_SIZE;
}

static bool patch_is_valid(const uint8_t *eye, size_t size)
{
    if (size < EYE_HEADER_BYTES) return false;
    const unsigned y = read16(eye);
    const unsigned rows = read16(eye + 2U);
    if (!rows || y >= OPAL_PET_HD_SIZE || rows > OPAL_PET_HD_SIZE - y) return false;

    const size_t colors_start = EYE_HEADER_BYTES + rows * EYE_ROW_BYTES;
    if (colors_start > size) return false;
    for (unsigned i = 0; i < rows; ++i) {
        const uint8_t *record = eye + EYE_HEADER_BYTES + i * EYE_ROW_BYTES;
        const unsigned x = read16(record);
        const unsigned width = read16(record + 2U);
        const unsigned offset = read16(record + 4U);
        if (x >= OPAL_PET_HD_SIZE || width > OPAL_PET_HD_SIZE - x ||
            offset > size - colors_start || 2U * width > size - colors_start - offset) {
            return false;
        }
    }
    return true;
}

bool opal_pet_hd_open(opal_pet_hd_t *atlas, const uint8_t *data, size_t size)
{
    if (!atlas) return false;
    *atlas = (opal_pet_hd_t){0};
    if (!data || size < MIN_PAYLOAD_FIRST || read16(data + 6U) != OPAL_PET_HD_SIZE ||
        read16(data + 10U) != ENTRY_BYTES) return false;
    const unsigned version = read16(data + 4U);
    const unsigned count = read16(data + 8U);
    const uint32_t directory_offset = read32(data + 28U);
    const bool legacy = version == 1U && count == OPAL_PET_HD_BASE_COUNT && !directory_offset && !memcmp(data, "OPH1", 4);
    const bool current = version == 2U && (count == OPAL_PET_HD_HORIZONTAL_COUNT || count == OPAL_PET_HD_COUNT) &&
                         directory_offset && !memcmp(data, "OPH2", 4);
    const bool extended = directory_offset && opal_pet_hd_extended_size(data);
    if (!legacy && !current && !extended) return false;
    const size_t payload_first = HEADER_BYTES + count * ENTRY_BYTES;

    const uint32_t total = read32(data + 12U);
    const uint32_t eye_offset = read32(data + 20U);
    const uint32_t eye_size = read32(data + 24U);
    const size_t limit = extended ? OPAL_PET_HD_ASSET_LIMIT : OPAL_PET_HD_EMBEDDED_LIMIT;
    if (total < payload_first || total > size || total > limit ||
        !payload_range(payload_first, total, eye_offset, eye_size) ||
        esp_rom_crc32_le(0, data + HEADER_BYTES, total - HEADER_BYTES) != read32(data + 16U) ||
        !patch_is_valid(data + eye_offset, eye_size)) return false;

    if (legacy && eye_offset + eye_size != total) return false;
    if (!legacy) {
        if (!payload_range(eye_offset + eye_size, total, directory_offset, PATCH_DIRECTORY_HEADER_BYTES)) return false;
        const uint8_t *directory = data + directory_offset;
        const unsigned patch_count = read16(directory);
        const unsigned max_patches = extended ? OPAL_PET_HD_MAX_PATCHES : OPAL_PET_HD_PATCH_COUNT - 1U;
        if (patch_count < OPAL_PET_HD_PATCH_WIDEN || patch_count > max_patches || read16(directory + 2U))
            return false;
        const size_t directory_size = PATCH_DIRECTORY_HEADER_BYTES + patch_count * PATCH_DIRECTORY_ENTRY_BYTES;
        if (!payload_range(eye_offset + eye_size, total, directory_offset, directory_size) ||
            directory_offset + directory_size != total) return false;
        const uint8_t *first = directory + PATCH_DIRECTORY_HEADER_BYTES;
        if (read32(first) != eye_offset || read32(first + 4U) != eye_size) return false;
        uint32_t next_patch = eye_offset + eye_size;
        for (unsigned patch = 1; patch < patch_count; ++patch) {
            const uint8_t *entry = first + patch * PATCH_DIRECTORY_ENTRY_BYTES;
            const uint32_t offset = read32(entry);
            const uint32_t length = read32(entry + 4U);
            if (offset != next_patch || !payload_range(next_patch, directory_offset, offset, length) ||
                !patch_is_valid(data + offset, length)) return false;
            next_patch = offset + length;
        }
        if (next_patch != directory_offset) return false;
    }

    /* The closed expression uses the exact same source image and alpha. */
    if (memcmp(data + HEADER_BYTES, data + HEADER_BYTES + ENTRY_BYTES, ENTRY_BYTES)) return false;
    const opal_pet_hd_t next = {.data = data, .size = total};
    for (unsigned pose = 0; pose < count; ++pose) {
        if (pose == OPAL_PET_HD_CLOSED) continue;
        const uint8_t *entry = entry_at(&next, pose);
        const uint32_t jpeg_offset = read32(entry);
        const uint32_t jpeg_size = read32(entry + 4U);
        const uint32_t mask_offset = read32(entry + 8U);
        const uint32_t mask_size = read32(entry + 12U);
        if (jpeg_size < 4U || jpeg_size > INT_MAX || !payload_range(payload_first, eye_offset, jpeg_offset, jpeg_size) ||
            mask_size < MASK_INDEX_BYTES || !payload_range(payload_first, eye_offset, mask_offset, mask_size)) return false;
        const uint8_t *jpg = data + jpeg_offset;
        if (jpg[0] != 0xFF || jpg[1] != 0xD8 || jpg[jpeg_size - 2U] != 0xFF || jpg[jpeg_size - 1U] != 0xD9)
            return false;

        const uint8_t *mask = data + mask_offset;
        if (read16(mask) != 0U || read16(mask + MASK_INDEX_BYTES - 2U) != mask_size - MASK_INDEX_BYTES) return false;
        for (unsigned row = 0; row < OPAL_PET_HD_SIZE; ++row) {
            if (!decode_alpha_row(mask, mask_size, row, NULL)) return false;
        }
    }
    *atlas = next;
    return true;
}

#ifdef OPAL_ACTION_ATLAS_CROP_REF
_Static_assert((RGB565_ROW_BYTES & 15U) == 0, "Cropped JPEG destination must be 16-byte aligned");
_Static_assert(OPAL_ACTION_ATLAS_CROP_MAX_TOP > 0 && OPAL_ACTION_ATLAS_CROP_MAX_TOP < OPAL_PET_HD_SIZE &&
               (OPAL_ACTION_ATLAS_CROP_MAX_TOP & 15U) == 0, "Compact JPEG prefix height must be MCU aligned");
_Static_assert(OPAL_ACTION_ATLAS_CROP_REF < OPAL_PET_HD_MAX_POSES, "Compact reference pose must be in the atlas");

/* Owned only by the core-0 JPEG worker. This prefix belongs to the one pinned
 * archive and remains valid when the current view buffers are released. */
static uint8_t *s_crop_prefix;

static bool prepare_crop_prefix(const opal_pet_hd_t *atlas, unsigned pose, unsigned rows, uint8_t *frame)
{
    if (!rows || rows > OPAL_ACTION_ATLAS_CROP_MAX_TOP || (rows & 15U) ||
        pose < OPAL_ACTION_ATLAS_CROP_FIRST || pose == OPAL_ACTION_ATLAS_CROP_REF ||
        atlas->size != OPAL_ACTION_ATLAS_BYTES || read32(atlas->data + 16U) != OPAL_ACTION_ATLAS_CRC)
        return false;
    if (s_crop_prefix) {
        memcpy(frame, s_crop_prefix, rows * RGB565_ROW_BYTES);
        return true;
    }
    if (!opal_pet_hd_decode(atlas, OPAL_ACTION_ATLAS_CROP_REF, frame, OPAL_PET_HD_FRAME_BYTES)) return false;
    const size_t prefix_bytes = OPAL_ACTION_ATLAS_CROP_MAX_TOP * RGB565_ROW_BYTES;
    s_crop_prefix = heap_caps_aligned_alloc(16, prefix_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_crop_prefix) memcpy(s_crop_prefix, frame, prefix_bytes);
    return true;
}
#endif

bool opal_pet_hd_decode(const opal_pet_hd_t *atlas, unsigned pose, uint8_t *frame, size_t capacity)
{
    const uint8_t *entry = entry_at(atlas, pose);
    if (!entry || !frame || (uintptr_t)frame % 16U || capacity < OPAL_PET_HD_FRAME_BYTES) return false;
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_BE;
    jpeg_dec_handle_t decoder = NULL;
    if (jpeg_dec_open(&config, &decoder) != JPEG_ERR_OK) return false;
    jpeg_dec_io_t io = {
        .inbuf = (uint8_t *)(atlas->data + read32(entry)),
        .inbuf_len = (int)read32(entry + 4U),
        .outbuf = frame,
    };
    jpeg_dec_header_info_t info = {0};
    int output_size = 0;
    bool ok = jpeg_dec_parse_header(decoder, &io, &info) == JPEG_ERR_OK &&
              info.width == OPAL_PET_HD_SIZE && info.height > 0 && info.height <= OPAL_PET_HD_SIZE &&
              jpeg_dec_get_outbuf_len(decoder, &output_size) == JPEG_ERR_OK &&
              output_size == (int)(info.height * RGB565_ROW_BYTES);
    if (ok && info.height != OPAL_PET_HD_SIZE) {
#ifdef OPAL_ACTION_ATLAS_CROP_REF
        const unsigned rows = OPAL_PET_HD_SIZE - info.height;
        ok = prepare_crop_prefix(atlas, pose, rows, frame);
        io.outbuf = frame + rows * RGB565_ROW_BYTES;
#else
        ok = false;
#endif
    }
    ok = ok && jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
    jpeg_dec_close(decoder);
    return ok;
}

bool opal_pet_hd_alpha_row(const opal_pet_hd_t *atlas, unsigned pose, unsigned row,
                           uint8_t alpha[OPAL_PET_HD_SIZE])
{
    const uint8_t *entry = entry_at(atlas, pose);
    if (!entry || !alpha || row >= OPAL_PET_HD_SIZE) return false;
    return decode_alpha_row(atlas->data + read32(entry + 8U), read32(entry + 12U), row, alpha);
}

const uint8_t *opal_pet_hd_alpha_runs(const opal_pet_hd_t *atlas, unsigned pose, unsigned row,
                                      unsigned *count)
{
    const uint8_t *entry = entry_at(atlas, pose);
    if (!entry || !count) return NULL;
    return alpha_runs(atlas->data + read32(entry + 8U), read32(entry + 12U), row, count);
}

static const uint8_t *patch_data(const opal_pet_hd_t *atlas, unsigned patch)
{
    const unsigned poses = opal_pet_hd_pose_count(atlas);
    if (!poses || !patch || patch > OPAL_PET_HD_MAX_PATCHES) return NULL;
    if (patch == OPAL_PET_HD_PATCH_BLINK) return atlas->data + read32(atlas->data + 20U);
    if (poses < OPAL_PET_HD_HORIZONTAL_COUNT) return NULL;
    const uint8_t *directory = atlas->data + read32(atlas->data + 28U);
    if (patch > read16(directory)) return NULL;
    const uint8_t *entry = directory + PATCH_DIRECTORY_HEADER_BYTES + (patch - 1U) * PATCH_DIRECTORY_ENTRY_BYTES;
    return atlas->data + read32(entry);
}

bool opal_pet_hd_patch_bounds(const opal_pet_hd_t *atlas, unsigned patch, unsigned *first, unsigned *end)
{
    const uint8_t *data = patch_data(atlas, patch);
    if (!data || !first || !end) return false;
    *first = read16(data);
    *end = *first + read16(data + 2U);
    return true;
}

const uint8_t *opal_pet_hd_patch_row(const opal_pet_hd_t *atlas, unsigned patch, unsigned row,
                                     unsigned *x, unsigned *width)
{
    if (!x || !width || row >= OPAL_PET_HD_SIZE) return NULL;
    const uint8_t *eye = patch_data(atlas, patch);
    if (!eye) return NULL;
    const unsigned first = read16(eye);
    const unsigned rows = read16(eye + 2U);
    if (row < first || row - first >= rows) return NULL;

    const uint8_t *record = eye + EYE_HEADER_BYTES + (row - first) * EYE_ROW_BYTES;
    const unsigned count = read16(record + 2U);
    if (!count) return NULL;
    *x = read16(record);
    *width = count;
    return eye + EYE_HEADER_BYTES + rows * EYE_ROW_BYTES + read16(record + 4U);
}

const uint8_t *opal_pet_hd_eye_row(const opal_pet_hd_t *atlas, unsigned row, unsigned *x, unsigned *width)
{
    return opal_pet_hd_patch_row(atlas, OPAL_PET_HD_PATCH_BLINK, row, x, width);
}
