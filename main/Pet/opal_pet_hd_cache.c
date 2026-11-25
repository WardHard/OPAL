#include "opal_pet_hd_cache.h"
#include "opal_pet_action_frames.h"
#include "sdkconfig.h"

#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <string.h>

enum {
    STACK_BYTES = 4096, NO_KEY = UINT16_MAX, HALF_KEY = 256, LEGACY_SLOT_BYTES = 0x50000,
    STOCK_OTA_BYTES = 0x800000, STOCK_ART_OFFSET = 0x0A0000, STOCK_ART_BYTES = OPAL_PET_HD_ASSET_LIMIT,
    STOCK_PROVISIONED_ART_BYTES = 0x6B3000, ART_SECTOR_BYTES = 4096,
    PREVIOUS_ART_OFFSET = 0x5A0000, PREVIOUS_ART_BYTES = 0x155000,
    FALLBACK_SLOTS = 2, RESIDENT_SLOTS = 6, HALFWAY_SLOTS = 10, PREFETCH_SLOTS = 11,
    NO_SLOT = PREFETCH_SLOTS,
    RESIDENT_HEADROOM_BYTES = 64 * 1024, WARM_DWELL_US = 60000,
    HALFWAY_DWELL_US = 26000, INTERMEDIATE_TIMEOUT_US = 180000,
    HALFWAY_ASSET_BYTES = 279664,
    HALFWAY_BUNDLE_OFFSET = (OPAL_ACTION_ATLAS_BYTES + ART_SECTOR_BYTES - 1U) & ~(ART_SECTOR_BYTES - 1U),
    STOCK_BUNDLE_BYTES = HALFWAY_BUNDLE_OFFSET + HALFWAY_ASSET_BYTES,
    POSE_WORDS = (OPAL_PET_HD_MAX_POSES + 63U) / 64U,
};

typedef struct {
    uint8_t *buffer;
    unsigned key;
    const uint8_t *from_pixels;
    unsigned from_pose;
} decode_request_t;

typedef struct {
    unsigned key, microseconds;
    bool valid;
    opal_pet_hd_row_delta_t row_delta;
} decode_result_t;

typedef struct {
    uint8_t *pixels;
    unsigned key;
    uint32_t last_used;
    opal_pet_hd_row_delta_t row_delta;
} cache_slot_t;

static const char *TAG = "pet_hd";
static opal_pet_hd_t s_atlas;
static opal_pet_hd_t s_halfway_atlas;
static esp_partition_mmap_handle_t s_map;
static StaticTask_t s_task;
static StackType_t s_stack[STACK_BYTES] __attribute__((aligned(16)));
static StaticQueue_t s_request_queue, s_result_queue;
static uint8_t s_request_storage[sizeof(decode_request_t)] __attribute__((aligned(4)));
static uint8_t s_result_storage[sizeof(decode_result_t)] __attribute__((aligned(4)));
static QueueHandle_t s_requests, s_results;
static bool s_ready, s_visible, s_memory_failed, s_interactions_ready, s_halfway_bundled;
/* Only the UI owner accesses slot metadata. Until the one outstanding result
 * arrives, core 0 owns its destination and can read the immutable source slot.
 * No new decode or buffer close can recycle either slot during that interval. */
static cache_slot_t s_slots[PREFETCH_SLOTS];
static uint8_t *s_resident;
static unsigned s_slot_count, s_front = NO_SLOT, s_pending = NO_SLOT, s_last_pose = NO_KEY;
static unsigned s_presented = NO_KEY, s_intermediate = NO_KEY;
static uint32_t s_sequence;
static int64_t s_warm_after_us, s_selected_us, s_presented_us, s_intermediate_us;
static uint64_t s_invalid_poses[2][POSE_WORDS], s_reported_poses[2][POSE_WORDS];
static bool s_skip_intermediate;
_Static_assert(OPAL_PET_HD_MAX_POSES < HALF_KEY, "pose index must fit below the half-angle flag");
_Static_assert(STOCK_ART_OFFSET + STOCK_ART_BYTES <= STOCK_OTA_BYTES, "archive must fit inactive slot");
_Static_assert(STOCK_BUNDLE_BYTES <= STOCK_PROVISIONED_ART_BYTES, "sidecar must fit verified art carve");
_Static_assert(OPAL_PET_HD_FRAME_BYTES % 16U == 0, "resident decode destinations need 16-byte alignment");

static unsigned key_pose(unsigned key)
{
    return key & (HALF_KEY - 1U);
}

static const opal_pet_hd_t *key_atlas(unsigned key)
{
    return key & HALF_KEY ? &s_halfway_atlas : &s_atlas;
}

static bool directional_pose(unsigned pose)
{
    return pose >= OPAL_PET_HD_LOOK_LEFT && pose <= OPAL_PET_HD_LOOK_DOWN;
}

static bool key_failed(unsigned key)
{
    const unsigned pose = key_pose(key);
    return pose >= OPAL_PET_HD_MAX_POSES ||
           (s_invalid_poses[!!(key & HALF_KEY)][pose / 64U] & (UINT64_C(1) << (pose % 64U))) != 0;
}

static bool adjacent_gesture_poses(unsigned a, unsigned b)
{
    const unsigned lo = a < b ? a : b, hi = a < b ? b : a;
    /* App playback order can interleave original and appended frame IDs.
     * Any two distinct full interaction cels can be compared exactly. */
    if (lo >= OPAL_PET_HD_INTERACTION_FIRST && hi < OPAL_PET_HD_MAX_POSES) return lo != hi;
    if (hi - lo != 1U) return false;
    return (lo >= OPAL_PET_HD_YAWN_LIFT && hi <= OPAL_PET_HD_YAWN_LOWER) ||
           (lo >= OPAL_PET_HD_THUMB_LIFT && hi <= OPAL_PET_HD_THUMB_LOWER) ||
           (lo >= OPAL_PET_HD_REACH_LIFT && hi <= OPAL_PET_HD_REACH_LOWER);
}

static bool gesture_row_equal(const decode_request_t *request, unsigned row)
{
    unsigned old_count, new_count;
    const uint8_t *old_runs = opal_pet_hd_alpha_runs(&s_atlas, request->from_pose, row, &old_count);
    const uint8_t *new_runs = opal_pet_hd_alpha_runs(&s_atlas, request->key, row, &new_count);
    if (!old_runs || !new_runs || old_count != new_count || memcmp(old_runs, new_runs, old_count))
        return false;

    /* opal_pet_hd_open already validated the row's tokens and total width.
     * RGB at zero-alpha pixels is unobservable. Compare only visible spans. */
    const uint8_t *old_colors = request->from_pixels + row * OPAL_PET_HD_SIZE * 2U;
    const uint8_t *new_colors = request->buffer + row * OPAL_PET_HD_SIZE * 2U;
    unsigned x = 0, first = 0;
    for (unsigned i = 0; i < old_count; ++i) {
        const unsigned token = old_runs[i];
        if (token < 128U) {
            if (x > first && memcmp(old_colors + 2U * first, new_colors + 2U * first, 2U * (x - first)))
                return false;
            x += token + 1U;
            first = x;
        } else {
            x += token < 240U ? token - 127U : 1U;
        }
    }
    return x == first || memcmp(old_colors + 2U * first, new_colors + 2U * first, 2U * (x - first)) == 0;
}

static opal_pet_hd_row_delta_t gesture_changed_rows(const decode_request_t *request)
{
    unsigned first = 0, end = OPAL_PET_HD_SIZE;
    while (first < end && gesture_row_equal(request, first)) ++first;
    if (first == end) return (opal_pet_hd_row_delta_t){0};
    while (end > first + 1U && gesture_row_equal(request, end - 1U)) --end;
    return (opal_pet_hd_row_delta_t){request->from_pixels, first, end, request->from_pose};
}

static void decode_task(void *context)
{
    (void)context;
    decode_request_t request;
    for (;;) {
        if (xQueueReceive(s_requests, &request, portMAX_DELAY) != pdTRUE) continue;
        const int64_t start = esp_timer_get_time();
        const bool valid = opal_pet_hd_decode(key_atlas(request.key), key_pose(request.key),
                                              request.buffer, OPAL_PET_HD_FRAME_BYTES);
        decode_result_t result = {
            .key = request.key, .microseconds = (unsigned)(esp_timer_get_time() - start), .valid = valid,
        };
        if (valid && request.from_pixels) result.row_delta = gesture_changed_rows(&request);
        xQueueOverwrite(s_results, &result);
    }
}

static bool map_atlas(const esp_partition_t *part, size_t offset, size_t size, bool legacy_fallback)
{
    const void *data = NULL;
    if (esp_partition_mmap(part, offset, size, ESP_PARTITION_MMAP_DATA, &data, &s_map) != ESP_OK)
        return false;
    if (opal_pet_hd_open(&s_atlas, data, size) ||
        (legacy_fallback && opal_pet_hd_open(&s_atlas, (const uint8_t *)data + size - LEGACY_SLOT_BYTES,
                                             LEGACY_SLOT_BYTES))) return true;
    esp_partition_munmap(s_map);
    return false;
}

static bool map_extended_atlas(const esp_partition_t *part, size_t offset, size_t capacity, bool stock_current)
{
    uint8_t header[OPAL_PET_HD_HEADER_PREFIX_BYTES];
    if (esp_partition_read(part, offset, header, sizeof(header)) != ESP_OK) return false;
    const size_t size = opal_pet_hd_extended_size(header);
    if (!size || size > capacity) return false;
    /* Only the stock current archive has the separate matching companion.
     * A failed larger mapping must not prevent use of the main atlas. */
    if (stock_current && size == OPAL_ACTION_ATLAS_BYTES &&
        STOCK_BUNDLE_BYTES <= capacity && map_atlas(part, offset, STOCK_BUNDLE_BYTES, false)) {
        s_halfway_bundled = true;
        return true;
    }
    return map_atlas(part, offset, size, false);
}

static const esp_partition_t *find_extended_atlas(const esp_partition_t *running)
{
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                           ESP_PARTITION_SUBTYPE_ANY, "petart");
    if (part && map_extended_atlas(part, 0, part->size, false)) return part;

    /* On the stock layout the installer can provision an erased range in the
     * inactive slot. An OTA image takes precedence over the external atlas. */
    if (!running || running->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0) return NULL;
    part = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    uint8_t image_magic;
    if (!part || part->size != STOCK_OTA_BYTES || running->size != STOCK_OTA_BYTES ||
        esp_partition_read(part, 0, &image_magic, sizeof(image_magic)) != ESP_OK || image_magic == ESP_IMAGE_HEADER_MAGIC)
        return NULL;
    if (map_extended_atlas(part, STOCK_ART_OFFSET, STOCK_ART_BYTES, true)) return part;
    return map_extended_atlas(part, PREVIOUS_ART_OFFSET, PREVIOUS_ART_BYTES, false) ? part : NULL;
}

static uint32_t archive_crc(const uint8_t *header)
{
    return (uint32_t)header[16] | ((uint32_t)header[17] << 8) |
           ((uint32_t)header[18] << 16) | ((uint32_t)header[19] << 24);
}

static void open_halfway_atlas(void)
{
    if (!s_interactions_ready) return;
    if (s_halfway_bundled) {
        const uint8_t *halfway = s_atlas.data + HALFWAY_BUNDLE_OFFSET;
        if (archive_crc(halfway) == UINT32_C(0x8d8dbf8b) &&
            opal_pet_hd_open(&s_halfway_atlas, halfway, HALFWAY_ASSET_BYTES)) {
            ESP_LOGI(TAG, "verified four matching half-angle views and cross-direction gaze");
            return;
        }
    }
    ESP_LOGW(TAG, "half-angle sidecar unavailable; use outer views");
}

bool opal_pet_hd_cache_init(void)
{
    s_halfway_bundled = false;
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *part = find_extended_atlas(running);
    if (!part) {
        part = running;
        if (!part || part->size <= OPAL_PET_HD_SLOT_BYTES ||
            !map_atlas(part, part->size - OPAL_PET_HD_SLOT_BYTES, OPAL_PET_HD_SLOT_BYTES, true)) {
            ESP_LOGW(TAG, "HD art unavailable; use built-in art");
            return false;
        }
    }
    s_requests = xQueueCreateStatic(1, sizeof(decode_request_t), s_request_storage, &s_request_queue);
    s_results = xQueueCreateStatic(1, sizeof(decode_result_t), s_result_storage, &s_result_queue);
    s_ready = s_requests && s_results &&
        xTaskCreateStaticPinnedToCore(decode_task, "pet_hd_decode", sizeof(s_stack), NULL, 2,
                                     s_stack, &s_task, 0) != NULL;
    if (!s_ready) {
        esp_partition_munmap(s_map);
        ESP_LOGW(TAG, "HD decode task unavailable");
    } else {
        s_interactions_ready = s_atlas.size == OPAL_ACTION_ATLAS_BYTES &&
                               archive_crc(s_atlas.data) == OPAL_ACTION_ATLAS_CRC;
        open_halfway_atlas();
        ESP_LOGI(TAG, "HD art verified on %s, %u poses of %u pixels square, %u expression patches; cache core 0",
                 part->label, opal_pet_hd_pose_count(&s_atlas), OPAL_PET_HD_SIZE,
                 opal_pet_hd_patch_count(&s_atlas));
    }
    return s_ready;
}

static void close_buffers(void)
{
    if (s_resident) {
        heap_caps_free(s_resident);
        s_resident = NULL;
    } else {
        for (unsigned i = 0; i < FALLBACK_SLOTS; ++i) heap_caps_free(s_slots[i].pixels);
    }
    for (unsigned i = 0; i < PREFETCH_SLOTS; ++i) s_slots[i] = (cache_slot_t){0};
    s_slot_count = 0;
    s_front = NO_SLOT;
    s_sequence = 0;
}

static bool open_resident(unsigned slots, uint32_t caps, size_t largest)
{
    const size_t bytes = slots * OPAL_PET_HD_FRAME_BYTES;
    if (largest < bytes || heap_caps_get_free_size(caps) < bytes + RESIDENT_HEADROOM_BYTES) return false;
    s_resident = heap_caps_aligned_alloc(16, bytes, caps);
    if (!s_resident) return false;
    s_slot_count = slots;
    for (unsigned i = 0; i < slots; ++i) {
        s_slots[i] = (cache_slot_t){.pixels = s_resident + i * OPAL_PET_HD_FRAME_BYTES, .key = NO_KEY};
    }
    ESP_LOGI(TAG, "allocated %u resident PSRAM view slots (%u B)", s_slot_count, (unsigned)bytes);
    return true;
}

static bool open_buffers(void)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const size_t largest = heap_caps_get_largest_free_block(caps);
    if (s_halfway_atlas.data && (open_resident(PREFETCH_SLOTS, caps, largest) ||
                                open_resident(HALFWAY_SLOTS, caps, largest))) return true;
    if (opal_pet_hd_pose_count(&s_atlas) > OPAL_PET_HD_LOOK_DOWN &&
        open_resident(RESIDENT_SLOTS, caps, largest)) return true;
    for (unsigned i = 0; i < FALLBACK_SLOTS; ++i) {
        s_slots[i] = (cache_slot_t){
            .pixels = heap_caps_aligned_alloc(16, OPAL_PET_HD_FRAME_BYTES, caps), .key = NO_KEY,
        };
        if (!s_slots[i].pixels) {
            close_buffers();
            ESP_LOGW(TAG, "HD cache allocation failed; largest PSRAM %u B", (unsigned)largest);
            return false;
        }
    }
    s_slot_count = FALLBACK_SLOTS;
    ESP_LOGI(TAG, "allocated two %u B PSRAM buffers", OPAL_PET_HD_FRAME_BYTES);
    return true;
}

static unsigned find_pose(unsigned key)
{
    for (unsigned i = 0; i < s_slot_count; ++i) {
        if (i != s_pending && s_slots[i].key == key) return i;
    }
    return NO_SLOT;
}

static bool show_slot(unsigned slot, int64_t now)
{
    if (slot == NO_SLOT || slot == s_front) return false;
    s_front = slot;
    s_slots[slot].last_used = ++s_sequence;
    s_selected_us = now;
    return true;
}

static unsigned free_destination(bool warm)
{
    unsigned best = NO_SLOT, best_rank = 3;
    uint32_t best_age = 0;
    for (unsigned i = 0; i < s_slot_count; ++i) {
        if (i == s_front || i == s_pending) continue;
        const unsigned key = s_slots[i].key;
        if (key == NO_KEY) return i;
        if (key == s_presented) continue;
        const unsigned pose = key_pose(key);
        const unsigned rank = pose == OPAL_PET_HD_NEUTRAL ? 2U : directional_pose(pose) ? 1U : 0U;
        if (warm && rank) continue;
        const uint32_t age = s_sequence - s_slots[i].last_used;
        if (rank < best_rank || (rank == best_rank && age > best_age)) {
            best = i;
            best_rank = rank;
            best_age = age;
        }
    }
    return best;
}

static void request_pose(unsigned key, bool warm)
{
    if (s_pending != NO_SLOT) return;
    const unsigned slot = free_destination(warm);
    if (slot == NO_SLOT) return;
    decode_request_t request = {.buffer = s_slots[slot].pixels, .key = key};
    if (s_front != NO_SLOT && adjacent_gesture_poses(s_slots[s_front].key, key)) {
        request.from_pixels = s_slots[s_front].pixels;
        request.from_pose = s_slots[s_front].key;
    }
    if (xQueueSend(s_requests, &request, 0) == pdTRUE) {
        s_slots[slot].key = NO_KEY;
        s_slots[slot].row_delta = (opal_pet_hd_row_delta_t){0};
        s_pending = slot;
    }
}

static void receive_pose(bool visible)
{
    decode_result_t result;
    if (s_pending == NO_SLOT || xQueueReceive(s_results, &result, 0) != pdTRUE) return;
    const unsigned slot = s_pending;
    s_pending = NO_SLOT;
    const unsigned source = !!(result.key & HALF_KEY);
    const unsigned pose = key_pose(result.key);
    const unsigned word = pose / 64U;
    const uint64_t pose_bit = UINT64_C(1) << (pose % 64U);
    if (!result.valid) {
        s_invalid_poses[source][word] |= pose_bit;
        ESP_LOGW(TAG, "pose %u/%u decode failed after %u us", source, pose, result.microseconds);
        return;
    }
    if (!visible) return;
    s_slots[slot].key = result.key;
    s_slots[slot].row_delta = result.row_delta;
    if (!(s_reported_poses[source][word] & pose_bit)) {
        s_reported_poses[source][word] |= pose_bit;
        ESP_LOGI(TAG, "pose %u/%u decoded in %u us on core 0", source, pose, result.microseconds);
    }
}

static void warm_directional_views(void)
{
    if (!key_failed(OPAL_PET_HD_NEUTRAL) && find_pose(OPAL_PET_HD_NEUTRAL) == NO_SLOT) {
        request_pose(OPAL_PET_HD_NEUTRAL, true);
        return;
    }
    for (unsigned pose = OPAL_PET_HD_LOOK_LEFT; pose <= OPAL_PET_HD_LOOK_DOWN; ++pose) {
        if (s_slot_count >= HALFWAY_SLOTS && !key_failed(pose | HALF_KEY) && find_pose(pose | HALF_KEY) == NO_SLOT) {
            request_pose(pose | HALF_KEY, true);
            return;
        }
        if (!key_failed(pose) && find_pose(pose) == NO_SLOT) {
            request_pose(pose, true);
            return;
        }
    }
}

/* Advance one geometric step from the last acknowledged screen transfer. */
static unsigned next_key(unsigned from, unsigned goal)
{
    if (from == goal) return goal;
    if (from == NO_KEY) return OPAL_PET_HD_NEUTRAL;
    if (from & HALF_KEY) return key_pose(from) == goal ? goal : OPAL_PET_HD_NEUTRAL;
    if (directional_pose(from)) return from | HALF_KEY;
    if (from == OPAL_PET_HD_NEUTRAL && directional_pose(goal)) return goal | HALF_KEY;
    return OPAL_PET_HD_NEUTRAL;
}

static unsigned choose_key(unsigned goal, bool progressive, bool hold_halfway, int64_t now)
{
    if (!progressive || s_slot_count < HALFWAY_SLOTS || s_skip_intermediate) return goal;
    if (s_front != NO_SLOT && s_slots[s_front].key != s_presented) {
        if (now - s_selected_us < INTERMEDIATE_TIMEOUT_US) return s_slots[s_front].key;
        s_skip_intermediate = true;
        return goal;
    }
    if (s_presented != NO_KEY && (s_presented & HALF_KEY) &&
        (now - s_presented_us < HALFWAY_DWELL_US || (hold_halfway && key_pose(s_presented) == goal))) {
        return s_presented;
    }
    const unsigned step = next_key(s_presented, goal);
    if (step == goal) return goal;
    if (s_intermediate != step) {
        s_intermediate = step;
        s_intermediate_us = now;
    }
    if (key_failed(step) || (find_pose(step) == NO_SLOT && now - s_intermediate_us >= INTERMEDIATE_TIMEOUT_US)) {
        s_skip_intermediate = true;
        return goal;
    }
    return step;
}

bool opal_pet_hd_cache_poll(bool visible, unsigned pose, bool progressive, bool hold_halfway,
                            unsigned next_pose)
{
    if (!s_ready) return false;
    if (pose == OPAL_PET_HD_CLOSED || pose >= opal_pet_hd_pose_count(&s_atlas)) pose = OPAL_PET_HD_NEUTRAL;
    if (s_visible != visible) {
        s_memory_failed = false;
        s_last_pose = s_presented = NO_KEY;
        s_front = NO_SLOT;
        s_visible = visible;
    }
    receive_pose(visible);
    if (!visible) {
        if (s_pending == NO_SLOT && s_slot_count) close_buffers();
        return false;
    }
    if (s_memory_failed) return false;
    if (!s_slot_count && !open_buffers()) {
        s_memory_failed = true;
        return false;
    }
    const int64_t now = esp_timer_get_time();
    if (s_last_pose != pose) {
        s_last_pose = pose;
        s_warm_after_us = now + WARM_DWELL_US;
        s_intermediate = NO_KEY;
        s_skip_intermediate = false;
    }
    const unsigned key = choose_key(pose, progressive, hold_halfway, now);
    const unsigned ready = find_pose(key);
    const bool changed = show_slot(ready, now);
    if (s_pending != NO_SLOT) return changed;
    if (ready == NO_SLOT) {
        if (!key_failed(key)) request_pose(key, false);
    } else if (s_slot_count == PREFETCH_SLOTS && next_pose &&
               next_pose < opal_pet_hd_pose_count(&s_atlas)) {
        if (!key_failed(next_pose) && find_pose(next_pose) == NO_SLOT) request_pose(next_pose, true);
    } else if (s_resident && now >= s_warm_after_us) {
        warm_directional_views();
    }
    return changed;
}

unsigned opal_pet_hd_cache_pose_count(void)
{
    return s_ready ? opal_pet_hd_pose_count(&s_atlas) : 0;
}

unsigned opal_pet_hd_cache_patch_count(void)
{
    return s_ready ? opal_pet_hd_patch_count(&s_atlas) : 0;
}

bool opal_pet_hd_cache_interactions_ready(void)
{
    return s_ready && s_interactions_ready;
}

bool opal_pet_hd_cache_drained(void)
{
    return s_pending == NO_SLOT && s_slot_count == 0;
}

opal_pet_hd_view_t opal_pet_hd_cache_view(void)
{
    if (!s_visible || s_front == NO_SLOT) return (opal_pet_hd_view_t){0};
    const unsigned key = s_slots[s_front].key;
    const unsigned pose = key_pose(key);
    return (opal_pet_hd_view_t){
        .atlas = key_atlas(key), .pixels = s_slots[s_front].pixels, .pose = pose,
        .halfway = !!(key & HALF_KEY),
        .gaze_atlas = directional_pose(pose) && s_halfway_atlas.data ? &s_halfway_atlas : NULL,
        .row_delta = s_slots[s_front].row_delta,
    };
}

bool opal_pet_hd_cache_presented(const opal_pet_hd_view_t *view)
{
    if (!view || !s_visible || s_front == NO_SLOT || view->pixels != s_slots[s_front].pixels) return false;
    const unsigned key = s_slots[s_front].key;
    if (view->atlas != key_atlas(key) || view->pose != key_pose(key) || view->halfway != !!(key & HALF_KEY)) return false;
    if (s_presented == key) return false;
    s_presented = key;
    s_presented_us = esp_timer_get_time();
    return true;
}
