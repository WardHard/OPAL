#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    OPAL_DAP_BAUD = 460800,
    OPAL_DAP_PACKET_BYTES = 64,
    OPAL_DAP_ENCODED_BYTES = 81,
    OPAL_DAP_WIRE_BYTES = 83,
    OPAL_DAP_FRAME_GAP_MS = 250,
    OPAL_DAP_SESSION_IDLE_MS = 10000,
    OPAL_DAP_CLOSE_GRACE_MS = 100,
    OPAL_DAP_FEED_LIMIT = 256,
};

typedef enum {
    OPAL_DAP_OFF,
    OPAL_DAP_ARMED,
    OPAL_DAP_OPEN,
    OPAL_DAP_CLOSING,
} opal_dap_phase_t;

/* One synchronous call from the owner task. Consume `request_size` bytes at
 * most, and write at most `response_capacity`. Do not keep either pointer. */
typedef bool (*opal_dap_dispatch_t)(void *context, const uint8_t *request, size_t request_size,
                                    uint8_t *response, size_t response_capacity, size_t *response_size);

typedef struct {
    opal_dap_dispatch_t dispatch;
    void *dispatch_context;
    uint64_t previous_txn;
    uint32_t last_activity_ms, last_rx_ms, closing_ms;
    uint8_t rx[OPAL_DAP_ENCODED_BYTES], tx[OPAL_DAP_WIRE_BYTES];
    uint8_t previous_response[OPAL_DAP_WIRE_BYTES], previous_payload[OPAL_DAP_PACKET_BYTES];
    uint8_t rx_size, tx_size, previous_response_size, previous_payload_size, previous_kind;
    bool skip_to_separator, previous_valid;
    opal_dap_phase_t phase;
} opal_dap_session_t;

/* Start from a zero-initialized instance. Arm only after the local controls
 * have granted an exclusive lease and a separate UART1 owner is ready. */
bool opal_dap_session_arm(opal_dap_session_t *session, opal_dap_dispatch_t dispatch,
                          void *context, uint32_t now_ms);
void opal_dap_session_poll(opal_dap_session_t *session, uint32_t now_ms);
/* Returns bytes consumed. Retain a suffix while a reply is pending. */
size_t opal_dap_session_feed(opal_dap_session_t *session, const uint8_t *bytes, size_t size, uint32_t now_ms);
const uint8_t *opal_dap_session_reply(const opal_dap_session_t *session, size_t *size);
void opal_dap_session_reply_sent(opal_dap_session_t *session);
void opal_dap_session_stop(opal_dap_session_t *session, uint32_t now_ms);
bool opal_dap_session_shutdown_ready(const opal_dap_session_t *session, uint32_t now_ms);
/* Use only once the driver and SWD pins are known safe and the lease is released. */
bool opal_dap_session_shutdown_complete(opal_dap_session_t *session, uint32_t now_ms);
