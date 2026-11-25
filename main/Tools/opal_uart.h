#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define OPAL_UART_TX_PIN 1U
#define OPAL_UART_RX_PIN 2U
#define OPAL_UART_HISTORY_BYTES 96U
#define OPAL_UART_SEND_MAX 32U
/* ESP32-S3 UART1 on its default 80 MHz APB clock: a 4095 x 256
 * maximum integer divider and a 5 Mbaud peripheral limit. */
#define OPAL_UART_BAUD_MIN 77U
#define OPAL_UART_BAUD_MAX 5000000U

typedef struct {
    bool open;
    bool faulted;
    uint32_t baud;
    uint32_t revision;
    uint32_t rx_total;
    uint32_t tx_total; /* Bytes accepted by the hardware FIFO. */
    uint32_t overruns; /* Observed FIFO/ring overflow events. */
    uint32_t line_errors;
    esp_err_t last_error;
    uint8_t rx_length;
    uint8_t pending_tx;
    uint8_t rx[OPAL_UART_HISTORY_BYTES]; /* Oldest to newest. */
} opal_uart_status_t;

/* Driver operations are restricted to the opal_tools task after it claims both pins. */
bool opal_uart_baud_valid(uint32_t baud);
esp_err_t opal_uart_open(uint32_t baud);
esp_err_t opal_uart_close(void);
esp_err_t opal_uart_send(const uint8_t *data, size_t length);
void opal_uart_poll(void);
void opal_uart_snapshot(opal_uart_status_t *out);
