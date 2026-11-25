#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OPAL_PET_HD_SIZE 320U
#define OPAL_PET_HD_FRAME_BYTES (OPAL_PET_HD_SIZE * OPAL_PET_HD_SIZE * 2U)
#define OPAL_PET_HD_BASE_COUNT 9U
#define OPAL_PET_HD_HORIZONTAL_COUNT 11U
#define OPAL_PET_HD_COUNT 13U
#define OPAL_PET_HD_MAX_POSES 240U
#define OPAL_PET_HD_MAX_PATCHES 86U
#define OPAL_PET_HD_EMBEDDED_LIMIT 0x70000U
#define OPAL_PET_HD_ASSET_LIMIT 0x760000U
#define OPAL_PET_HD_HEADER_PREFIX_BYTES 16U

enum {
    OPAL_PET_HD_NEUTRAL,
    OPAL_PET_HD_CLOSED,
    OPAL_PET_HD_HAPPY,
    OPAL_PET_HD_CURIOUS,
    OPAL_PET_HD_WAVE_LOW,
    OPAL_PET_HD_WAVE_UP,
    OPAL_PET_HD_WAVE_OUT,
    OPAL_PET_HD_SOOTHE_HALF,
    OPAL_PET_HD_SOOTHE_CLOSED,
    OPAL_PET_HD_LOOK_LEFT,
    OPAL_PET_HD_LOOK_RIGHT,
    OPAL_PET_HD_LOOK_UP,
    OPAL_PET_HD_LOOK_DOWN,
    OPAL_PET_HD_CLAP_ANTICIPATE,
    OPAL_PET_HD_CLAP_APPROACH,
    OPAL_PET_HD_CLAP_CONTACT,
    OPAL_PET_HD_CLAP_SETTLE,
    OPAL_PET_HD_PEEK_LEAN,
    OPAL_PET_HD_PEEK_FINGER,
    OPAL_PET_HD_PEEK_THUMBS_UP,
    OPAL_PET_HD_PEEK_SETTLE,
    OPAL_PET_HD_DROWSY_LOWER,
    OPAL_PET_HD_DROWSY_YAWN,
    OPAL_PET_HD_DROWSY_REST,
    OPAL_PET_HD_DROWSY_AWAKE,
    OPAL_PET_HD_GLINT_POINT,
    OPAL_PET_HD_GLINT_TAP,
    OPAL_PET_HD_GLINT_CUP,
    OPAL_PET_HD_GLINT_SETTLE,
    OPAL_PET_HD_MOOD_FOCUSED,
    OPAL_PET_HD_MOOD_WORRIED,
    OPAL_PET_HD_MOOD_SURPRISED,
    OPAL_PET_HD_YAWN_LIFT = 42,
    OPAL_PET_HD_YAWN_LOWER = 48,
    OPAL_PET_HD_THUMB_LIFT = 49,
    OPAL_PET_HD_THUMB_LOWER = 55,
    OPAL_PET_HD_REACH_LIFT = 56,
    OPAL_PET_HD_REACH_LOWER = 62,
    OPAL_PET_HD_INTERACTION_FIRST = 63,
    OPAL_PET_HD_INTERACTION_CELS = 11, /* stable stride of the original pose ranges */
    OPAL_PET_HD_INTERACTION_MAX_CELS = 15,
};

enum {
    OPAL_PET_HD_PATCH_NONE,
    OPAL_PET_HD_PATCH_BLINK,
    OPAL_PET_HD_PATCH_GLANCE_LEFT,
    OPAL_PET_HD_PATCH_GLANCE_RIGHT,
    OPAL_PET_HD_PATCH_SQUINT,
    OPAL_PET_HD_PATCH_WIDEN,
    OPAL_PET_HD_PATCH_SMILE,
    OPAL_PET_HD_PATCH_POUT,
    OPAL_PET_HD_PATCH_SHY_SMILE,
    OPAL_PET_HD_PATCH_OPEN_LAUGH,
    OPAL_PET_HD_PATCH_YAWN,
    OPAL_PET_HD_PATCH_COUNT,
};

typedef struct {
    const uint8_t *data;
    size_t size;
} opal_pet_hd_t;

/* Keep the mapped asset and atlas unchanged while decode or rendering uses it. */
bool opal_pet_hd_open(opal_pet_hd_t *atlas, const uint8_t *data, size_t size);
/* Read the mapped length from an OPH3 prefix. A full open still verifies it. */
size_t opal_pet_hd_extended_size(const uint8_t header[OPAL_PET_HD_HEADER_PREFIX_BYTES]);
/* OPH1 and OPH2 retain their fixed counts. */
unsigned opal_pet_hd_pose_count(const opal_pet_hd_t *atlas);
/* Count the available overlays, excluding NONE. IDs begin at one. */
unsigned opal_pet_hd_patch_count(const opal_pet_hd_t *atlas);
/* RGB565 big-endian output. Frame address must be aligned to 16 bytes.
 * CLOSED decodes neutral pixels. The dedicated eye overlay completes that pose. */
bool opal_pet_hd_decode(const opal_pet_hd_t *atlas, unsigned pose, uint8_t *frame, size_t capacity);
/* Independently decodable straight alpha. Each sample is in the range 0..15. */
bool opal_pet_hd_alpha_row(const opal_pet_hd_t *atlas, unsigned pose, unsigned row,
                           uint8_t alpha[OPAL_PET_HD_SIZE]);
/* The validated alpha stream's transparent/opaque runs or individual edge pixels. */
const uint8_t *opal_pet_hd_alpha_runs(const opal_pet_hd_t *atlas, unsigned pose, unsigned row,
                                      unsigned *count);
/* Overlays are authored against neutral/closed. The result may be unaligned and contains width packed
 * RGB565 big-endian pixels at source x. Return NULL for an unavailable/empty row. */
const uint8_t *opal_pet_hd_patch_row(const opal_pet_hd_t *atlas, unsigned patch, unsigned row,
                                     unsigned *x, unsigned *width);
bool opal_pet_hd_patch_bounds(const opal_pet_hd_t *atlas, unsigned patch, unsigned *first, unsigned *end);
/* Legacy wrapper. The result may be unaligned and contains width packed
 * RGB565 big-endian pixels at source x. Return NULL for a row without changes. */
const uint8_t *opal_pet_hd_eye_row(const opal_pet_hd_t *atlas, unsigned row, unsigned *x, unsigned *width);
