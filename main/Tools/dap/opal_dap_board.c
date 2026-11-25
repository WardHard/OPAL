#include "opal_dap_board.h"

#include <stddef.h>
#include <stdatomic.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "pin_map.h"
#include "DAP_config.h"
#include "DAP.h"
#include "opal_dap_checked.h"
#include "opal_dap_session.h"

enum {
    START = 1U << 0, STOP = 1U << 1, SAFE = 1U << 2,
    ARMING = 1U << 3, ARMED = 1U << 4, OPEN = 1U << 5,
    STOPPING = 1U << 6, QUARANTINED = 1U << 7,
    STATUS = SAFE | ARMING | ARMED | OPEN | STOPPING | QUARANTINED,
    WORKER_STACK_BYTES = 4096, RX_RING_BYTES = 1024,
};

_Static_assert(FREE_GPIO1 == 42 && FREE_GPIO2 == 41 && FREE_GPIO3 == 40 && FREE_GPIO4 == 39,
               "OPAL UART1/SWD must stay on the four explicitly leased pads");

static StaticEventGroup_t event_store;
static EventGroupHandle_t events;
static StaticTask_t task_store;
static StackType_t task_stack[WORKER_STACK_BYTES / sizeof(StackType_t)];
static atomic_bool cancel_swd;

/* All physical-driver state is private to the worker. */
static bool uart_owned, pads_touched, swd_connected;
static esp_err_t swd_error;
static opal_dap_session_t session;
static opal_dap_checked_t checked;
static const char *const tag = "opal_dap";

static bool cancel_requested(void)
{
    return atomic_load_explicit(&cancel_swd, memory_order_relaxed);
}

static void set_status(EventBits_t value)
{
    xEventGroupClearBits(events, STATUS);
    xEventGroupSetBits(events, value);
}

static void keep_first_error(esp_err_t *error, esp_err_t next)
{
    if (*error == ESP_OK) *error = next;
}

static esp_err_t float_pads(uint64_t mask)
{
    const gpio_config_t config = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    return gpio_config(&config);
}

static esp_err_t float_swd(void)
{
    swd_connected = false;
    return float_pads((1ULL << FREE_GPIO3) | (1ULL << FREE_GPIO4));
}

void opal_dap_swd_connect(void)
{
    if (!pads_touched || swd_error != ESP_OK || swd_connected || cancel_requested()) return;
    esp_err_t error = gpio_set_level(FREE_GPIO3, 1);
    if (error == ESP_OK) error = gpio_set_level(FREE_GPIO4, 1);
    if (error == ESP_OK) error = gpio_set_direction(FREE_GPIO4, GPIO_MODE_INPUT_OUTPUT);
    if (error == ESP_OK) error = gpio_set_direction(FREE_GPIO3, GPIO_MODE_INPUT_OUTPUT);
    if (error != ESP_OK) {
        (void)float_swd();
        swd_error = error;
        return;
    }
    swd_connected = true;
}

void opal_dap_swd_disconnect(void)
{
    if (pads_touched) keep_first_error(&swd_error, float_swd());
}

static bool swd_io_allowed(void)
{
    return swd_connected && swd_error == ESP_OK && !cancel_requested();
}

void opal_dap_swd_clock(uint32_t level)
{
    if (swd_io_allowed()) swd_error = gpio_set_level(FREE_GPIO3, level);
}

void opal_dap_swd_write(uint32_t level)
{
    if (swd_io_allowed()) swd_error = gpio_set_level(FREE_GPIO4, level);
}

uint32_t opal_dap_swd_clock_input(void)
{
    return swd_io_allowed() ? gpio_get_level(FREE_GPIO3) : 0U;
}

uint32_t opal_dap_swd_read(void)
{
    return swd_io_allowed() ? gpio_get_level(FREE_GPIO4) : 0U;
}

void opal_dap_swd_direction(bool output)
{
    if (swd_io_allowed())
        swd_error = gpio_set_direction(FREE_GPIO4, output ? GPIO_MODE_INPUT_OUTPUT : GPIO_MODE_INPUT);
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool dispatch(void *context, const uint8_t *request, size_t request_size,
                     uint8_t *response, size_t response_capacity, size_t *response_size)
{
    if (swd_error != ESP_OK || cancel_requested()) return false;
    return opal_dap_checked_dispatch(context, request, request_size, response,
                                     response_capacity, response_size) && swd_error == ESP_OK;
}

static esp_err_t start_drivers(void)
{
    /* A conflicting driver must be left entirely alone. The ordinary Tools
     * UART checks the lease too. This catches an unexpected outside owner. */
    if (cancel_requested() || uart_is_driver_installed(UART_NUM_1)) return ESP_ERR_INVALID_STATE;
    esp_err_t error = uart_driver_install(UART_NUM_1, RX_RING_BYTES, 0, 0, NULL, 0);
    if (error != ESP_OK) return error;
    uart_owned = pads_touched = true;
    swd_error = ESP_OK;
    error = float_swd();
    if (error != ESP_OK) return error;
    const uart_config_t config = {
        .baud_rate = OPAL_DAP_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (cancel_requested()) return ESP_ERR_INVALID_STATE;
    error = uart_param_config(UART_NUM_1, &config);
    if (error != ESP_OK) return error;
    error = gpio_set_pull_mode(FREE_GPIO2, GPIO_PULLUP_ONLY);
    if (error != ESP_OK) return error;
    if (cancel_requested()) return ESP_ERR_INVALID_STATE;
    error = uart_set_pin(UART_NUM_1, FREE_GPIO1, FREE_GPIO2, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (error != ESP_OK) return error;
    return uart_flush_input(UART_NUM_1);
}

static esp_err_t stop_drivers(void)
{
    esp_err_t error = ESP_OK;
    if (pads_touched) error = float_swd();
    if (uart_owned) {
        const esp_err_t next = uart_driver_delete(UART_NUM_1);
        if (next == ESP_OK) uart_owned = false;
        keep_first_error(&error, next);
    }
    if (pads_touched) {
        /* IDF 5.5.6's UART release mask is 32 bits. gpio_reset_pin()
         * clears the remaining GPIO reservation for the upper-bank TX. */
        if (!uart_owned) {
            keep_first_error(&error, gpio_reset_pin(FREE_GPIO1));
            keep_first_error(&error, gpio_reset_pin(FREE_GPIO2));
        }
        keep_first_error(&error, float_pads((1ULL << FREE_GPIO1) | (1ULL << FREE_GPIO2)));
    }
    if (error == ESP_OK) pads_touched = false;
    return error;
}

static void serve_session(void)
{
    uint8_t input[OPAL_DAP_FEED_LIMIT];
    size_t length = 0, offset = 0, written = 0;
    opal_dap_phase_t previous_phase = OPAL_DAP_ARMED;
    set_status(ARMED);
    while (!cancel_requested() && swd_error == ESP_OK) {
        const uint32_t now = now_ms();
        opal_dap_session_poll(&session, now);
        if (opal_dap_session_shutdown_ready(&session, now)) break;
        if (session.phase != previous_phase) {
            set_status(session.phase == OPAL_DAP_OPEN ? OPEN : STOPPING);
            previous_phase = session.phase;
        }

        size_t reply_size;
        const uint8_t *reply = opal_dap_session_reply(&session, &reply_size);
        if (reply) {
            if (written < reply_size) {
                const int count = uart_tx_chars(UART_NUM_1, (const char *)reply + written,
                                                reply_size - written);
                if (count < 0) break;
                written += (size_t)count;
            }
            if (written == reply_size && uart_wait_tx_done(UART_NUM_1, 0) == ESP_OK) {
                opal_dap_session_reply_sent(&session);
                written = 0;
            } else {
                vTaskDelay(1);
            }
            continue;
        }

        if (offset == length) {
            const int count = uart_read_bytes(UART_NUM_1, input, sizeof(input), 1);
            if (count < 0) break;
            length = (size_t)count;
            offset = 0;
        }
        if (offset < length)
            offset += opal_dap_session_feed(&session, input + offset, length - offset, now_ms());
        /* A continuous stream of malformed frames may never block UART RX. */
        vTaskDelay(1);
    }
    opal_dap_session_stop(&session, now_ms());
}

static void worker(void *unused)
{
    (void)unused;
    for (;;) {
        const EventBits_t request = xEventGroupWaitBits(events, START | STOP, pdTRUE, pdFALSE, portMAX_DELAY);
        if (!(request & START) && !pads_touched && !uart_owned) continue;
        if ((request & START) && !(request & STOP)) {
            const esp_err_t error = start_drivers();
            if (error == ESP_OK && !cancel_requested()) {
                session = (opal_dap_session_t){0};
                DAP_Setup();
                opal_dap_checked_init(&checked, DAP_ProcessCommand);
                if (opal_dap_session_arm(&session, dispatch, &checked, now_ms())) serve_session();
                if (swd_error != ESP_OK)
                    ESP_LOGW(tag, "SWD: %s", esp_err_to_name(swd_error));
            } else if (!cancel_requested()) {
                ESP_LOGW(tag, "UART1 start: %s", esp_err_to_name(error));
            }
        }
        set_status(STOPPING);
        const esp_err_t cleanup = stop_drivers();
        if (cleanup == ESP_OK) {
            /* A later arm starts a new logical session. Physical teardown
             * is already complete before publishing SAFE to the lease owner. */
            xEventGroupClearBits(events, STOP);
            set_status(SAFE);
        } else {
            ESP_LOGW(tag, "Pads still leased: %s", esp_err_to_name(cleanup));
            set_status(QUARANTINED);
        }
    }
}

esp_err_t opal_dap_board_start(void)
{
    if (!events) {
        events = xEventGroupCreateStatic(&event_store);
        if (!events) return ESP_ERR_NO_MEM;
        if (!xTaskCreateStaticPinnedToCore(worker, "opal-dap", sizeof(task_stack), NULL, 1,
                                           task_stack, &task_store, 0)) {
            vEventGroupDelete(events);
            events = NULL;
            return ESP_ERR_NO_MEM;
        }
        set_status(SAFE);
    }
    if (!opal_dap_board_safe()) return ESP_ERR_INVALID_STATE;
    xEventGroupClearBits(events, STOP);
    atomic_store_explicit(&cancel_swd, false, memory_order_relaxed);
    set_status(ARMING);
    xEventGroupSetBits(events, START);
    return ESP_OK;
}

bool opal_dap_board_safe(void)
{
    return !events || (xEventGroupGetBits(events) & SAFE);
}

esp_err_t opal_dap_board_stop(void)
{
    if (opal_dap_board_safe()) return ESP_OK;
    atomic_store_explicit(&cancel_swd, true, memory_order_relaxed);
    xEventGroupClearBits(events, QUARANTINED);
    xEventGroupSetBits(events, STOP);
    const EventBits_t status = xEventGroupWaitBits(events, SAFE | QUARANTINED,
                                                  pdFALSE, pdFALSE, pdMS_TO_TICKS(350));
    if (status & SAFE) return ESP_OK;
    return (status & QUARANTINED) ? ESP_FAIL : ESP_ERR_TIMEOUT;
}

const char *opal_dap_board_status(void)
{
    if (!events) return "off";
    const EventBits_t status = xEventGroupGetBits(events);
    if (status & SAFE) return "off";
    if (status & QUARANTINED) return "cleanup pending";
    if (status & OPEN) return "open";
    if (status & ARMED) return "armed";
    if (status & ARMING) return "arming";
    return "stopping";
}
