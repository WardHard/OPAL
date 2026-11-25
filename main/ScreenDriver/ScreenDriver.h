#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "pin_map.h"

#define LCD_HOST SPI2_HOST
#define LCD_BIT_PER_PIXEL 16
#define EXAMPLE_LCD_H_RES 460
#define EXAMPLE_LCD_V_RES 460
#define SCREEN_STRIP_ROWS 46
#define SCREEN_BUFFER_BYTES (EXAMPLE_LCD_H_RES * SCREEN_STRIP_ROWS * 2U)
#define SCREEN_QSPI_CLOCK_HZ (CONFIG_OPAL_LCD_QSPI_MHZ * 1000000)
#define SCREEN_NORMAL_BRIGHTNESS 0x9FU


typedef struct {
    uint32_t frames_completed;
    uint32_t strips_completed;
    uint32_t bytes_completed;
    uint32_t te_timeouts;
    uint32_t dma_timeouts;
    uint32_t submit_errors;
    uint32_t last_frame_us;
    uint32_t actual_clock_hz;
    uint64_t te_wait_us;
    uint64_t dma_wait_us;
    uint64_t submit_us;
} screen_stats_t;

/* All streaming calls belong to the task that calls screen_init(). */
esp_err_t screen_init(void);
/* Returns NULL while this slot is owned by DMA. Never write a submitted slot. */
uint8_t *screen_get_buffer(unsigned slot);
/* Caller handles pacing; accept a fresh TE edge near target_us or wait briefly. */
esp_err_t screen_begin_frame(int64_t target_us);
/* Full-width update over the half-open, even-aligned panel row range. */
esp_err_t screen_begin_region(int64_t target_us, uint16_t first_y, uint16_t end_y);
/* Strips must cover the frame or region in increasing y order, with even y/row counts.
 * Decode into the other slot before submitting: this overlaps the previous DMA.
 */
esp_err_t screen_submit_strip(unsigned slot, uint16_t y, uint16_t rows);
/* Drains the final DMA. A partial frame is closed but returns INVALID_SIZE.
 * On DMA timeout ownership stays with the driver; the buffers remain allocated.
 */
esp_err_t screen_end_frame(void);
/* Drain a failed/partial frame before another renderer takes over. A timeout
 * keeps DMA ownership intact; retry later without touching its buffer. */
esp_err_t screen_abort_frame(void);
/* Global brightness updates are only allowed between completed pixel frames. */
esp_err_t screen_wait_vblank(int64_t target_us);
esp_err_t screen_set_brightness(uint8_t level);
void screen_get_stats(screen_stats_t *stats);

