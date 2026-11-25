#include "opal_uart.h"

#include <string.h>
#include "driver/uart.h"
#include "freertos/queue.h"
#include "pin_map.h"

#define TOOL_UART UART_NUM_1
#define TOOL_UART_RX_BUFFER 2048
#define TOOL_UART_RX_SLICE 512U
#define TOOL_UART_EVENT_COUNT 16U

static opal_uart_status_t state;
static QueueHandle_t events;
static bool owns_driver;
static bool pins_touched;
static size_t rx_next;
static uint8_t tx_data[OPAL_UART_SEND_MAX];
static size_t tx_next;

static esp_err_t float_pin(gpio_num_t pin)
{
    esp_err_t err = gpio_reset_pin(pin);
    if (err == ESP_OK) err = gpio_set_pull_mode(pin, GPIO_FLOATING);
    if (err == ESP_OK) err = gpio_set_direction(pin, GPIO_MODE_INPUT);
    return err;
}

bool opal_uart_baud_valid(uint32_t baud)
{
    return baud >= OPAL_UART_BAUD_MIN && baud <= OPAL_UART_BAUD_MAX;
}

esp_err_t opal_uart_close(void)
{
    if (!owns_driver && !pins_touched) return ESP_OK;

    /* No pending bytes should go out once a page closes or the device shuts down. */
    esp_err_t tx_err = ESP_OK;
    esp_err_t rx_err = ESP_OK;
    if (pins_touched) {
        tx_err = float_pin(FREE_GPIO1);
        rx_err = float_pin(FREE_GPIO2);
        if (tx_err == ESP_OK && rx_err == ESP_OK) pins_touched = false;
    }
    esp_err_t driver_err = ESP_OK;
    if (owns_driver) {
        driver_err = uart_driver_delete(TOOL_UART);
        if (driver_err == ESP_OK) {
            owns_driver = false;
            events = NULL;
        }
    }
    const esp_err_t err = tx_err != ESP_OK ? tx_err : rx_err != ESP_OK ? rx_err : driver_err;
    state.open = false;
    state.faulted = err != ESP_OK;
    state.pending_tx = 0;
    state.last_error = err;
    ++state.revision;
    return err;
}

esp_err_t opal_uart_open(uint32_t baud)
{
    if (!opal_uart_baud_valid(baud)) return ESP_ERR_INVALID_ARG;
    if (owns_driver || pins_touched || uart_is_driver_installed(TOOL_UART)) return ESP_ERR_INVALID_STATE;

    const uint32_t revision = state.revision + 1U;
    memset(&state, 0, sizeof(state));
    state.revision = revision;
    uint32_t actual_baud = 0;
    rx_next = 0;
    tx_next = 0;

    const uart_config_t config = {
        .baud_rate = (int)baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(TOOL_UART, TOOL_UART_RX_BUFFER, 0, TOOL_UART_EVENT_COUNT, &events, 0);
    if (err == ESP_OK) {
        owns_driver = true;
        err = uart_param_config(TOOL_UART, &config);
        if (err == ESP_OK) err = uart_get_baudrate(TOOL_UART, &actual_baud);
        if (err == ESP_OK && !actual_baud) err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        pins_touched = true;
        /* Bias a disconnected TTL RX to the idle level. */
        err = gpio_set_pull_mode(FREE_GPIO2, GPIO_PULLUP_ONLY);
        if (err == ESP_OK) err = uart_set_pin(TOOL_UART, FREE_GPIO1, FREE_GPIO2, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err == ESP_OK) {
        state.baud = actual_baud;
        state.open = true;
        return ESP_OK;
    }
    const esp_err_t cleanup_err = opal_uart_close();
    state.last_error = cleanup_err == ESP_OK ? err : cleanup_err;
    return state.last_error;
}

esp_err_t opal_uart_send(const uint8_t *data, size_t length)
{
    if (!data || length == 0U || length > OPAL_UART_SEND_MAX) return ESP_ERR_INVALID_ARG;
    if (!state.open || state.pending_tx) return ESP_ERR_INVALID_STATE;
    memcpy(tx_data, data, length);
    tx_next = 0;
    state.pending_tx = (uint8_t)length;
    ++state.revision;
    return ESP_OK;
}

void opal_uart_poll(void)
{
    if (!state.open) return;

    bool changed = false;
    uint8_t data[TOOL_UART_RX_SLICE];
    const int received = uart_read_bytes(TOOL_UART, data, sizeof(data), 0);
    if (received > 0) {
        for (int i = 0; i < received; ++i) {
            state.rx[rx_next] = data[i];
            rx_next = (rx_next + 1U) % OPAL_UART_HISTORY_BYTES;
        }
        const size_t total = state.rx_length + (size_t)received;
        state.rx_length = (uint8_t)(total < OPAL_UART_HISTORY_BYTES ? total : OPAL_UART_HISTORY_BYTES);
        state.rx_total += (uint32_t)received;
        changed = true;
    }
    uart_event_t event;
    for (unsigned i = 0; i < TOOL_UART_EVENT_COUNT && xQueueReceive(events, &event, 0) == pdTRUE; ++i) {
        switch (event.type) {
        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
            ++state.overruns;
            changed = true;
            break;
        case UART_FRAME_ERR:
        case UART_PARITY_ERR:
            ++state.line_errors;
            changed = true;
            break;
        default:
            break;
        }
    }

    if (state.pending_tx) {
        /* UART1 has no TX ring and the app task is the sole writer. */
        const int sent = uart_tx_chars(TOOL_UART, (const char *)&tx_data[tx_next], state.pending_tx);
        if (sent > 0) {
            tx_next += (size_t)sent;
            state.pending_tx -= (uint8_t)sent;
            state.tx_total += (uint32_t)sent;
            changed = true;
        } else if (sent < 0) {
            state.pending_tx = 0;
            state.last_error = ESP_FAIL;
            changed = true;
        }
    }
    if (changed) ++state.revision;
}

void opal_uart_snapshot(opal_uart_status_t *out)
{
    if (!out) return;
    *out = state;
    if (state.rx_length == OPAL_UART_HISTORY_BYTES) {
        const size_t tail = OPAL_UART_HISTORY_BYTES - rx_next;
        memcpy(out->rx, state.rx + rx_next, tail);
        memcpy(out->rx + tail, state.rx, rx_next);
    }
}
