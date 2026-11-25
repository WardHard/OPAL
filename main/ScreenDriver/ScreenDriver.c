#include "ScreenDriver.h"

#include <stdbool.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "BrightnessSet.h"

#define DMA_TIMEOUT_MS 100
#define TE_TIMEOUT_MS 20
#define TE_FRESH_US 2000
#define LCD_X_OFFSET 10

static const char *TAG = "screen";
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static uint8_t *s_buffers[2];
static TaskHandle_t s_owner;
static bool s_ready;
static bool s_frame_open;
static uint16_t s_next_y, s_end_y;
static int64_t s_frame_start_us;
static int64_t s_te_retry_us;
static uint32_t s_used_te_sequence;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static screen_stats_t s_stats;
static int64_t s_te_timestamp_us;
static uint32_t s_te_sequence;
static bool s_inflight;
static unsigned s_pending_slot;
static uint32_t s_pending_bytes;
static bool s_pending_last;
static StaticSemaphore_t s_dma_sem_storage;
static StaticSemaphore_t s_te_sem_storage;
static SemaphoreHandle_t s_dma_done;
static SemaphoreHandle_t s_te_edge;

_Static_assert(SCREEN_STRIP_ROWS % 2 == 0, "CO5300 strip rows must be even");
_Static_assert(SCREEN_BUFFER_BYTES % 4 == 0, "DMA lengths must be word aligned");

static const co5300_lcd_init_cmd_t lcd_init_cmds[] = {
    {0x11, (uint8_t []){0x00}, 0, 80},
    {0xC4, (uint8_t []){0x80}, 1, 0},
    {0x44, (uint8_t []){0x01, 0xD1}, 2, 0},
    /* CO5300 datasheet p170: M=0 is V-blank only; M=1 also emits line TE. */
    {0x35, (uint8_t []){0x00}, 1, 0},
    {0x36, (uint8_t []){0xC0}, 1, 2},
    {0x53, (uint8_t []){0x20}, 1, 1},
    {0x63, (uint8_t []){0xFF}, 1, 1},
    {0x51, (uint8_t []){0x00}, 1, 1},
    {0x2A, (uint8_t []){0x00,0x0A,0x01,0xD5}, 4, 0},
    {0x2B, (uint8_t []){0x00,0x00,0x01,0xCB}, 4, 0},
    {0x29, (uint8_t []){0x00}, 0, 10},
    {0x51, (uint8_t []){0x9F}, 1, 0},
};

static void IRAM_ATTR te_interrupt(void *unused)
{
    (void)unused;
    const int64_t timestamp = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_lock);
    s_te_timestamp_us = timestamp;
    ++s_te_sequence;
    portEXIT_CRITICAL_ISR(&s_lock);
    BaseType_t task_woken = pdFALSE;
    xSemaphoreGiveFromISR(s_te_edge, &task_woken);
    if (task_woken) portYIELD_FROM_ISR();
}

static bool IRAM_ATTR color_done(esp_lcd_panel_io_handle_t io,
                                esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void)io; (void)event; (void)context;
    const int64_t completed_us = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_lock);
    ++s_stats.strips_completed;
    s_stats.bytes_completed += s_pending_bytes;
    if (s_pending_last) {
        ++s_stats.frames_completed;
        s_stats.last_frame_us = (uint32_t)(completed_us - s_frame_start_us);
    }
    s_inflight = false;
    portEXIT_CRITICAL_ISR(&s_lock);
    BaseType_t task_woken = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_done, &task_woken);
    /* ESP-IDF 5.5 SPI LCD post_cb ignores this callback's return value. */
    if (task_woken) portYIELD_FROM_ISR();
    return task_woken == pdTRUE;
}

static bool owns_stream(void)
{
    return s_ready && xTaskGetCurrentTaskHandle() == s_owner;
}

static esp_err_t wait_dma(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool pending = s_inflight;
    portEXIT_CRITICAL(&s_lock);
    if (!pending) return ESP_OK;
    const int64_t started_us = esp_timer_get_time();
    const BaseType_t received = xSemaphoreTake(s_dma_done, pdMS_TO_TICKS(DMA_TIMEOUT_MS));
    const uint32_t elapsed_us = (uint32_t)(esp_timer_get_time() - started_us);
    portENTER_CRITICAL(&s_lock);
    s_stats.dma_wait_us += elapsed_us;
    const bool still_pending = s_inflight;
    if (received != pdTRUE && still_pending) ++s_stats.dma_timeouts;
    portEXIT_CRITICAL(&s_lock);
    /* A late ISR can finish exactly when the RTOS timeout expires. */
    return still_pending ? ESP_ERR_TIMEOUT : ESP_OK;
}

static void wait_te(int64_t target_us)
{
    int64_t now_us = esp_timer_get_time();
    if (now_us < s_te_retry_us) return;
    const int64_t started_us = now_us;
    const int64_t limit_us = now_us + TE_TIMEOUT_MS * 1000;
    for (;;) {
        portENTER_CRITICAL(&s_lock);
        const uint32_t sequence = s_te_sequence;
        const int64_t edge_us = s_te_timestamp_us;
        portEXIT_CRITICAL(&s_lock);
        now_us = esp_timer_get_time();
        if (sequence != s_used_te_sequence && now_us - edge_us <= TE_FRESH_US &&
            edge_us >= target_us - TE_FRESH_US) {
            s_used_te_sequence = sequence;
            s_te_retry_us = 0;
            break;
        }
        if (now_us >= limit_us) {
            portENTER_CRITICAL(&s_lock);
            ++s_stats.te_timeouts;
            portEXIT_CRITICAL(&s_lock);
            /* Keep playback alive without adding a missing-TE timeout each frame. */
            s_te_retry_us = now_us + 1000000;
            break;
        }
        TickType_t ticks = pdMS_TO_TICKS((uint32_t)((limit_us - now_us + 999) / 1000));
        if (ticks == 0) ticks = 1;
        xSemaphoreTake(s_te_edge, ticks);
    }
    const uint32_t elapsed_us = (uint32_t)(esp_timer_get_time() - started_us);
    portENTER_CRITICAL(&s_lock);
    s_stats.te_wait_us += elapsed_us;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t screen_init(void)
{
    if (s_ready) return xTaskGetCurrentTaskHandle() == s_owner ? ESP_OK : ESP_ERR_INVALID_STATE;
    esp_err_t err;
    bool bus_ready = false, te_handler_ready = false;
    s_owner = xTaskGetCurrentTaskHandle();
    s_dma_done = xSemaphoreCreateBinaryStatic(&s_dma_sem_storage);
    s_te_edge = xSemaphoreCreateBinaryStatic(&s_te_sem_storage);
    if (!s_dma_done || !s_te_edge) return ESP_ERR_NO_MEM;
    for (unsigned slot = 0; slot < 2; ++slot) {
        s_buffers[slot] = heap_caps_malloc(SCREEN_BUFFER_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
        if (!s_buffers[slot]) { err = ESP_ERR_NO_MEM; goto fail; }
    }
    const gpio_config_t te = {
        .pin_bit_mask = 1ULL << AMOLED_TE, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    err = gpio_config(&te);
    if (err != ESP_OK) goto fail;
    err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) goto fail;
    err = gpio_isr_handler_add(AMOLED_TE, te_interrupt, NULL);
    if (err != ESP_OK) goto fail;
    te_handler_ready = true;
    const gpio_config_t power = {
        .pin_bit_mask = 1ULL << AMOLED_PWREN, .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&power);
    if (err != ESP_OK) goto fail;
    const spi_bus_config_t bus = CO5300_PANEL_BUS_QSPI_CONFIG(AMOLED_CLK, AMOLED_D0,
        AMOLED_D1, AMOLED_D2, AMOLED_D3, SCREEN_BUFFER_BYTES);
    err = spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) goto fail;
    bus_ready = true;
    esp_lcd_panel_io_spi_config_t io = CO5300_PANEL_IO_QSPI_CONFIG(AMOLED_CS, color_done, NULL);
    /* Use exact 40/80 MHz choices; an intermediate 60 MHz request rounds down. */
    io.pclk_hz = SCREEN_QSPI_CLOCK_HZ;
    io.trans_queue_depth = 2;
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io, &s_io);
    if (err != ESP_OK) goto fail;
    brightness_bind_panel_io(s_io);
    co5300_vendor_config_t vendor = {
        .init_cmds = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
        .flags.use_qspi_interface = 1,
    };
    const esp_lcd_panel_dev_config_t panel = {
        .reset_gpio_num = AMOLED_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL, .vendor_config = &vendor,
    };
    err = esp_lcd_new_panel_co5300(s_io, &panel, &s_panel);
    if (err != ESP_OK) goto fail;
    err = gpio_set_level(AMOLED_PWREN, 1);
    if (err != ESP_OK) goto fail;
    err = esp_lcd_panel_reset(s_panel);
    if (err != ESP_OK) goto fail;
    err = esp_lcd_panel_init(s_panel);
    if (err != ESP_OK) goto fail;
    /* Keep the existing MADCTL=0xC0 from the panel initialization table.
     * LVGL registration never invoked its runtime rotation callback. */
    err = esp_lcd_panel_disp_on_off(s_panel, true);
    if (err != ESP_OK) goto fail;
    err = set_screen_brightness(0x9F);
    if (err != ESP_OK) goto fail;
    /* Both supported choices divide the 80 MHz source exactly. */
    s_stats.actual_clock_hz = SCREEN_QSPI_CLOCK_HZ;
    s_ready = true;
    ESP_LOGI(TAG, "Direct QSPI %lu Hz, two internal DMA buffers of %u bytes",
             (unsigned long)s_stats.actual_clock_hz, (unsigned)SCREEN_BUFFER_BYTES);
    return ESP_OK;
fail:
    if (s_panel) { esp_lcd_panel_del(s_panel); s_panel = NULL; }
    if (s_io) { esp_lcd_panel_io_del(s_io); s_io = NULL; }
    brightness_bind_panel_io(NULL);
    if (bus_ready) spi_bus_free(LCD_HOST);
    if (te_handler_ready) gpio_isr_handler_remove(AMOLED_TE);
    for (unsigned slot = 0; slot < 2; ++slot) {
        heap_caps_free(s_buffers[slot]); s_buffers[slot] = NULL;
    }
    s_owner = NULL;
    return err;
}

uint8_t *screen_get_buffer(unsigned slot)
{
    if (!owns_stream() || slot >= 2) return NULL;
    portENTER_CRITICAL(&s_lock);
    const bool busy = s_inflight && s_pending_slot == slot;
    portEXIT_CRITICAL(&s_lock);
    return busy ? NULL : s_buffers[slot];
}

esp_err_t screen_begin_frame(int64_t target_us)
{
    return screen_begin_region(target_us, 0, EXAMPLE_LCD_V_RES);
}

esp_err_t screen_begin_region(int64_t target_us, uint16_t first_y, uint16_t end_y)
{
    if (!owns_stream()) return ESP_ERR_INVALID_STATE;
    if ((first_y & 1U) || (end_y & 1U) || first_y >= end_y ||
        end_y > EXAMPLE_LCD_V_RES) return ESP_ERR_INVALID_ARG;
    esp_err_t err = wait_dma();
    if (err != ESP_OK) return err;
    /* Starting a new frame also recovers from a previous, drained partial frame. */
    s_frame_open = false;
    s_next_y = first_y;
    s_end_y = end_y;
    wait_te(target_us);
    s_frame_start_us = esp_timer_get_time();
    s_frame_open = true;
    return ESP_OK;
}

esp_err_t screen_submit_strip(unsigned slot, uint16_t y, uint16_t rows)
{
    if (!owns_stream() || !s_frame_open) return ESP_ERR_INVALID_STATE;
    if (slot >= 2 || rows == 0 || rows > SCREEN_STRIP_ROWS || (y & 1) || (rows & 1) ||
        y != s_next_y || y + rows > s_end_y) return ESP_ERR_INVALID_ARG;
    esp_err_t err = wait_dma();
    if (err != ESP_OK) return err;
    xSemaphoreTake(s_dma_done, 0);
    portENTER_CRITICAL(&s_lock);
    s_pending_slot = slot;
    s_pending_bytes = EXAMPLE_LCD_H_RES * rows * 2U;
    s_pending_last = y + rows == s_end_y;
    s_inflight = true;
    portEXIT_CRITICAL(&s_lock);
    const int64_t started_us = esp_timer_get_time();
    /* Every strip establishes its own verified CASET/RASET/RAMWR sequence.
     * The decoder has already filled the alternate buffer during previous DMA. */
    err = esp_lcd_panel_draw_bitmap(s_panel, LCD_X_OFFSET, y,
                                    LCD_X_OFFSET + EXAMPLE_LCD_H_RES, y + rows, s_buffers[slot]);
    const uint32_t elapsed_us = (uint32_t)(esp_timer_get_time() - started_us);
    portENTER_CRITICAL(&s_lock);
    s_stats.submit_us += elapsed_us;
    if (err != ESP_OK) {
        /* One strip fits one transaction. A failed enqueue has no DMA owner. */
        s_inflight = false;
        ++s_stats.submit_errors;
    }
    portEXIT_CRITICAL(&s_lock);
    if (err == ESP_OK) s_next_y += rows;
    else s_frame_open = false;
    return err;
}

esp_err_t screen_end_frame(void)
{
    if (!owns_stream()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = wait_dma();
    if (err != ESP_OK) return err;
    const bool complete = s_frame_open && s_next_y == s_end_y;
    s_frame_open = false;
    return complete ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

void screen_get_stats(screen_stats_t *stats)
{
    if (!stats) return;
    portENTER_CRITICAL(&s_lock);
    *stats = s_stats;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t screen_abort_frame(void)
{
    if (!owns_stream()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = wait_dma();
    if (err != ESP_OK) return err;
    s_frame_open = false;
    s_next_y = s_end_y = 0;
    return ESP_OK;
}

esp_err_t screen_wait_vblank(int64_t target_us)
{
    if (!owns_stream() || s_frame_open) return ESP_ERR_INVALID_STATE;
    esp_err_t result = wait_dma();
    if (result != ESP_OK) return result;
    wait_te(target_us);
    return ESP_OK;
}

esp_err_t screen_set_brightness(uint8_t level)
{
    if (!owns_stream() || s_frame_open) return ESP_ERR_INVALID_STATE;
    esp_err_t result = wait_dma();
    if (result != ESP_OK) return result;
    return set_screen_brightness(level);
}
