#include "opal_boot.h"

#include <inttypes.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ScreenDriver.h"
#include "opal_animation.h"
#include "boot_integrity.h"

extern const uint8_t boot_start[] asm("_binary_boot_opal_start");
extern const uint8_t boot_end[] asm("_binary_boot_opal_end");
static const char *TAG = "opal_boot";
/* One internal input window; the LCD DMA only owns the separate output buffers. */
static uint8_t compressed_input[OPAL_BOOT_MAX_STORED_BYTES] __attribute__((aligned(4)));

static esp_err_t stage_input(const uint8_t *resource, const opal_strip_t *strip, uint32_t frame_index,
                             unsigned strip_index, bool verify, uint64_t *copy_us, uint64_t *crc_us)
{
    if (strip->size > sizeof(compressed_input) || strip_index >= OPAL_BOOT_STRIPES_PER_FRAME)
        return ESP_ERR_INVALID_SIZE;
    const uint32_t expected = opal_boot_stripe_crc[frame_index * OPAL_BOOT_STRIPES_PER_FRAME + strip_index];
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        int64_t started = esp_timer_get_time();
        memcpy(compressed_input, strip->data, strip->size);
        if (copy_us) *copy_us += esp_timer_get_time() - started;
        if (!verify) return ESP_OK;
        started = esp_timer_get_time();
        const uint32_t crc = esp_rom_crc32_le(0, compressed_input, strip->size);
        if (crc_us) *crc_us += esp_timer_get_time() - started;
        if (crc == expected) return ESP_OK;
        ESP_LOGE(TAG, "stage=input_crc frame=%" PRIu32 " strip=%u offset=%u size=%" PRIu32
                 " expected=%08" PRIx32 " got=%08" PRIx32 " attempt=%u",
                 frame_index, strip_index, (unsigned)(strip->data - resource), strip->size,
                 expected, crc, attempt + 1);
    }
    return ESP_ERR_INVALID_CRC;
}

static esp_err_t verify_resource(const opal_animation_t *animation)
{
    for (uint32_t index = 0; index < animation->frame_count; ++index) {
        opal_frame_t frame;
        if (!opal_animation_frame(animation, index, &frame)) return ESP_ERR_INVALID_SIZE;
        while (frame.y < animation->height) {
            const unsigned stripe = frame.y / animation->strip_rows;
            opal_strip_t strip;
            if (!opal_animation_strip(animation, &frame, &strip)) return ESP_ERR_INVALID_SIZE;
            esp_err_t result = stage_input(animation->data, &strip, index, stripe, true, NULL, NULL);
            if (result != ESP_OK) return result;
        }
        vTaskDelay(1);
    }
    ESP_LOGI(TAG, "Startup CRC verified: all %u stripes", OPAL_BOOT_FRAME_COUNT * OPAL_BOOT_STRIPES_PER_FRAME);
    return ESP_OK;
}

static void wait_until(int64_t target)
{
    int64_t remaining;
    while ((remaining = target - esp_timer_get_time()) > 0) {
        TickType_t ticks = pdMS_TO_TICKS((remaining + 999) / 1000);
        vTaskDelay(ticks ? ticks : 1);
    }
}

#ifdef CONFIG_OPAL_HARDWARE_TAIL_FADE
static esp_err_t fade_to_black(int64_t start_us, int64_t end_us, uint32_t *updates,
                               opal_boot_poll_fn poll, void *context, bool *cancelled)
{
    wait_until(start_us);
    for (;;) {
        if (poll && !poll(context)) { *cancelled = true; return ESP_OK; }
        esp_err_t result = screen_wait_vblank(esp_timer_get_time());
        if (result != ESP_OK) return result;
        const int64_t now = esp_timer_get_time();
        const uint64_t elapsed = now > start_us ? (uint64_t)(now - start_us) : 0;
        const uint8_t level = opal_animation_fade_level(elapsed, end_us - start_us, SCREEN_NORMAL_BRIGHTNESS);
        result = screen_set_brightness(level);
        if (result != ESP_OK) return result;
        ++*updates;
        if (!level || now >= end_us) return ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(4) ? pdMS_TO_TICKS(4) : 1);
    }
}
#endif

static esp_err_t play_resource(const uint8_t *resource, size_t pack_size, const char *location,
                              uint32_t cycles, opal_boot_poll_fn poll, void *context)
{
    opal_animation_t animation;
    if (pack_size != OPAL_BOOT_PACK_BYTES ||
        esp_rom_crc32_le(0, resource, 24 + OPAL_BOOT_FRAME_COUNT * 8) != OPAL_BOOT_INDEX_CRC) {
        ESP_LOGE(TAG, "stage=index_crc: resource index mismatch");
        return ESP_ERR_INVALID_CRC;
    }
    if (!opal_animation_open(&animation, resource, pack_size) ||
        animation.width != EXAMPLE_LCD_H_RES || animation.height != EXAMPLE_LCD_V_RES ||
        animation.strip_rows != SCREEN_STRIP_ROWS || animation.frame_count != OPAL_BOOT_FRAME_COUNT) {
        ESP_LOGE(TAG, "stage=open: invalid animation structure or dimensions");
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t verified = verify_resource(&animation);
    if (verified != ESP_OK) return verified;
    ESP_LOGI(TAG, "Animation resource %s; %u bytes, v%u", location,
             (unsigned)pack_size, animation.version);
    ESP_LOGI(TAG, "Direct QSPI: %ux%u, %u frames, %u/%u fps, %u-row LZ4 strips; no frame buffer",
             animation.width, animation.height, (unsigned)animation.frame_count,
             (unsigned)animation.fps_num, (unsigned)animation.fps_den, animation.strip_rows);
    uint64_t frame_number = 0;
    int64_t epoch_us = esp_timer_get_time();
    int64_t report_us = epoch_us;
    uint32_t presented = 0;
    uint32_t pixel_frames = 0, fade_frames = 0, fade_updates = 0;
    uint64_t total_pixels = 0, total_fade = 0, total_skipped = 0;
    uint64_t skipped = 0, decode_us = 0;
    uint64_t copy_us = 0, crc_us = 0, lz4_us = 0;
    uint32_t max_decode_us = 0, max_frame_us = 0;
    screen_stats_t previous = {0};
    screen_get_stats(&previous);
    for (;;) {
        if (cycles && frame_number / animation.frame_count >= cycles) {
            ESP_LOGI(TAG, "Animation complete: pixels=%" PRIu64 " fade=%" PRIu64 " skip=%" PRIu64
                     " expected=%" PRIu64 " elapsed=%" PRId64 " us",
                     total_pixels, total_fade, total_skipped,
                     (uint64_t)cycles * animation.frame_count, esp_timer_get_time() - epoch_us);
            return ESP_OK;
        }
        if (poll && !poll(context)) return ESP_OK;
        opal_frame_t frame;
        const uint32_t frame_index = frame_number % animation.frame_count;
#ifdef CONFIG_OPAL_HARDWARE_TAIL_FADE
        if (CONFIG_OPAL_FADE_FIRST_FRAME < animation.frame_count && frame_index >= CONFIG_OPAL_FADE_FIRST_FRAME) {
            const uint64_t cycle = frame_number - frame_index;
            const int64_t cycle_end = epoch_us + opal_animation_deadline(&animation, cycle + animation.frame_count);
            const int64_t half_frame = (uint64_t)animation.fps_den * 500000 / animation.fps_num;
            const int64_t fade_start = epoch_us + opal_animation_deadline(&animation, cycle + CONFIG_OPAL_FADE_FIRST_FRAME) - half_frame;
            /* No pixel writes during fading: every row sees the same global level. */
            bool cancelled = false;
            esp_err_t faded = fade_to_black(fade_start, cycle_end, &fade_updates,
                                            poll, context, &cancelled);
            if (faded != ESP_OK) {
                ESP_LOGE(TAG, "stage=hardware_fade err=%s", esp_err_to_name(faded));
                return faded;
            }
            if (cancelled) return ESP_OK;
            const uint32_t tail = animation.frame_count - frame_index;
            presented += tail;
            fade_frames += tail;
            total_fade += tail;
            frame_number = cycle + animation.frame_count;
            continue;
        }
#endif
        if (!opal_animation_frame(&animation, frame_index, &frame)) {
            ESP_LOGE(TAG, "stage=frame_index frame=%" PRIu32 " absolute=%" PRIu64, frame_index, frame_number);
            return ESP_ERR_INVALID_SIZE;
        }
        unsigned slot = 0;
        uint32_t frame_decode_us = 0;
        bool frame_started = false;
        esp_err_t result = ESP_OK;
        int64_t frame_start_us = 0;
        const int64_t target = epoch_us + opal_animation_deadline(&animation, frame_number);
        while (frame.y < animation.height) {
            opal_strip_t strip;
            const unsigned strip_index = frame.y / animation.strip_rows;
            if (!opal_animation_strip(&animation, &frame, &strip)) {
                ESP_LOGE(TAG, "stage=strip_header frame=%" PRIu32 " strip=%u", frame_index, strip_index);
                result = ESP_ERR_INVALID_SIZE; break;
            }
            uint8_t *pixels = screen_get_buffer(slot);
            if (!pixels) { result = ESP_ERR_INVALID_STATE; break; }
            const int64_t decode_start = esp_timer_get_time();
            bool check_crc = strip_index == ((frame_number / animation.frame_count + frame_index) % OPAL_BOOT_STRIPES_PER_FRAME);
#ifdef CONFIG_OPAL_VERIFY_EVERY_STRIP
            check_crc = true;
#endif
            result = stage_input(resource, &strip, frame_index, strip_index, check_crc, &copy_us, &crc_us);
            if (result != ESP_OK) break;
            opal_strip_t staged = strip;
            staged.data = compressed_input;
            const int64_t lz4_start = esp_timer_get_time();
            const int decoded = opal_animation_decode_result(&animation, &staged, pixels, SCREEN_BUFFER_BYTES);
            lz4_us += esp_timer_get_time() - lz4_start;
            const int expected_bytes = animation.width * strip.rows * 2;
            if (decoded != expected_bytes) {
                const uint32_t expected_crc = opal_boot_stripe_crc[frame_index * OPAL_BOOT_STRIPES_PER_FRAME + strip_index];
                const uint32_t crc = esp_rom_crc32_le(0, compressed_input, strip.size);
                ESP_LOGE(TAG, "stage=lz4 frame=%" PRIu32 " strip=%u y=%u input=%" PRIu32
                         " decoded=%d expected=%d input_crc_ok=%u expected_crc=%08" PRIx32
                         " got_crc=%08" PRIx32 " stack_free=%u",
                         frame_index, strip_index, strip.y, strip.size, decoded, expected_bytes,
                         (unsigned)(crc == expected_crc), expected_crc, crc,
                         (unsigned)uxTaskGetStackHighWaterMark(NULL));
                result = crc == expected_crc ? ESP_FAIL : ESP_ERR_INVALID_CRC;
                break;
            }
            frame_decode_us += (uint32_t)(esp_timer_get_time() - decode_start);
            if (!frame_started) {
                /* First strip is ready before the frame deadline and TE edge. */
                wait_until(target);
                result = screen_begin_frame(target);
                if (result != ESP_OK) break;
                frame_started = true;
                frame_start_us = esp_timer_get_time();
                if (frame_number == 0) epoch_us = frame_start_us;
            }
            result = screen_submit_strip(slot, strip.y, strip.rows);
            if (result != ESP_OK) break;
            slot ^= 1;
        }
        if (frame_started) {
            esp_err_t finish = screen_end_frame();
            if (result == ESP_OK) result = finish;
        }
        if (result != ESP_OK) {
            screen_stats_t failure;
            screen_get_stats(&failure);
            ESP_LOGE(TAG, "frame_failed index=%" PRIu32 " absolute=%" PRIu64 " y=%u err=%s"
                     " SPI_errors=%" PRIu32 " DMA_timeouts=%" PRIu32,
                     frame_index, frame_number, frame.y, esp_err_to_name(result),
                     failure.submit_errors, failure.dma_timeouts);
            return result;
        }
        if (frame_index == 0) {
            /* Frame zero is black. Restore only after all its DMA has completed,
             * so the previous cycle's bright image can never flash back on. */
            result = screen_set_brightness(SCREEN_NORMAL_BRIGHTNESS);
            if (result != ESP_OK) return result;
        }
        const int64_t now_us = esp_timer_get_time();
        const uint32_t frame_us = (uint32_t)(now_us - frame_start_us);
        if (frame_us > max_frame_us) max_frame_us = frame_us;
        if (frame_decode_us > max_decode_us) max_decode_us = frame_decode_us;
        decode_us += frame_decode_us;
        ++presented;
        ++pixel_frames;
        ++total_pixels;
        uint64_t next = opal_animation_next(&animation, frame_number, now_us - epoch_us);
        skipped += next - frame_number - 1;
        total_skipped += next - frame_number - 1;
        frame_number = next;
        if (now_us - report_us >= 5000000) {
            screen_stats_t stats;
            screen_get_stats(&stats);
            const uint32_t fps10 = (uint64_t)presented * 10000000 / (now_us - report_us);
            ESP_LOGI(TAG, "present=%u.%u fps, skip=%" PRIu64 ", decode_avg/max=%u/%u us, "
                     "copy/crc/lz4=%u/%u/%u us/pixel-frame, pixel_frames=%u, fade_frames=%u, fade_updates=%u, frame_max=%u us, "
                     "TE_wait=%u us/sync, DMA_wait=%u us/pixel-frame, TE_timeout=%" PRIu32 ", DMA_timeout=%" PRIu32
                     ", errors=%" PRIu32 ", internal_free=%u, psram_free=%u",
                     (unsigned)(fps10 / 10), (unsigned)(fps10 % 10), skipped,
                     (unsigned)(decode_us / pixel_frames), (unsigned)max_decode_us,
                     (unsigned)(copy_us / pixel_frames), (unsigned)(crc_us / pixel_frames),
                     (unsigned)(lz4_us / pixel_frames), (unsigned)pixel_frames,
                     (unsigned)fade_frames, (unsigned)fade_updates, (unsigned)max_frame_us,
                     (unsigned)((stats.te_wait_us - previous.te_wait_us) / (pixel_frames + fade_updates)),
                     (unsigned)((stats.dma_wait_us - previous.dma_wait_us) / pixel_frames),
                     stats.te_timeouts, stats.dma_timeouts, stats.submit_errors,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            previous = stats;
            presented = 0; skipped = 0; decode_us = 0; max_decode_us = 0; max_frame_us = 0;
            copy_us = 0; crc_us = 0; lz4_us = 0;
            pixel_frames = 0; fade_frames = 0; fade_updates = 0;
            report_us = now_us;
        }
    }
}

esp_err_t opal_boot_play(uint32_t cycles, opal_boot_poll_fn poll, void *context)
{
    const size_t size = boot_end - boot_start;
#if defined(CONFIG_SPIRAM_FETCH_INSTRUCTIONS) && !defined(CONFIG_SPIRAM_RODATA)
    /* TEXT-only XIP leaves the bulk PSRAM free. Stage this boot's compressed
     * asset temporarily so the existing direct strip decoder sees PSRAM input. */
    const int64_t started = esp_timer_get_time();
    uint8_t *staged = heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (staged) {
        memcpy(staged, boot_start, size);
        ESP_LOGI(TAG, "Animation preloaded to PSRAM: %u bytes, allocation+copy=%" PRId64 " us",
                 (unsigned)size, esp_timer_get_time() - started);
        const esp_err_t result = play_resource(staged, size, "temporarily staged in PSRAM",
                                               cycles, poll, context);
        heap_caps_free(staged);
        ESP_LOGI(TAG, "Animation preload released, largest PSRAM block=%u bytes",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        return result;
    }
    ESP_LOGW(TAG, "Animation preload unavailable: %u bytes requested, largest PSRAM block=%u bytes",
             (unsigned)size,
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#endif
#ifdef CONFIG_SPIRAM_RODATA
    return play_resource(boot_start, size, "mapped to PSRAM by IDF XIP", cycles, poll, context);
#else
    return play_resource(boot_start, size, "read from mapped Flash", cycles, poll, context);
#endif
}

esp_err_t opal_boot_loop(void)
{
    return opal_boot_play(0, NULL, NULL);
}
