#include "opal_dap_session.h"

#include <string.h>

enum {
    VERSION = 1, OPEN = 1, DATA = 2, CLOSE = 3, KEEPALIVE = 4, REPLY = 0x80, ERROR = 0xFF,
    NOT_ARMED = 1, BAD_KIND = 2, BAD_LENGTH = 3, BUSY = 4, DISPATCH = 5,
    HEADER_SIZE = 12, CRC_SIZE = 4, RAW_SIZE = HEADER_SIZE + OPAL_DAP_PACKET_BYTES + CRC_SIZE,
};

static const uint8_t open_magic[] = {'O', 'P', 'A', 'L', '-', 'D', 'A', 'P'};

_Static_assert(RAW_SIZE < 254, "wire COBS uses only single-octet runs");
_Static_assert(OPAL_DAP_ENCODED_BYTES == RAW_SIZE + 1, "encoded frame bound");
_Static_assert(OPAL_DAP_WIRE_BYTES == OPAL_DAP_ENCODED_BYTES + 2, "two frame separators");

static uint64_t read_le(const uint8_t *bytes, unsigned size)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < size; ++i) value |= (uint64_t)bytes[i] << (8U * i);
    return value;
}

static void write_le(uint8_t *bytes, uint64_t value, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) bytes[i] = (uint8_t)(value >> (8U * i));
}

static uint32_t crc32(const uint8_t *bytes, size_t size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (mask & UINT32_C(0xEDB88320));
        }
    }
    return crc ^ UINT32_MAX;
}

static size_t decode(const uint8_t *encoded, size_t size, uint8_t raw[RAW_SIZE])
{
    size_t read = 0, written = 0;
    while (read < size) {
        const uint8_t run = encoded[read++];
        if (!run || run - 1U > size - read || run - 1U > RAW_SIZE - written) return 0;
        for (unsigned i = 1; i < run; ++i) raw[written++] = encoded[read++];
        if (run != 255 && read < size) {
            if (written == RAW_SIZE) return 0;
            raw[written++] = 0;
        }
    }
    return written;
}

static void reply(opal_dap_session_t *session, uint8_t kind, uint64_t txn, const uint8_t *body, unsigned size)
{
    uint8_t raw[RAW_SIZE] = {VERSION, kind};
    write_le(raw + 2, txn, 8);
    write_le(raw + 10, size, 2);
    if (size) memcpy(raw + HEADER_SIZE, body, size);
    const unsigned checksum_at = HEADER_SIZE + size;
    write_le(raw + checksum_at, crc32(raw, checksum_at), CRC_SIZE);

    uint8_t *out = session->tx;
    out[0] = 0;
    size_t run_at = 1, write = 2;
    for (unsigned i = 0; i < checksum_at + CRC_SIZE; ++i) {
        if (raw[i] == 0) {
            out[run_at] = (uint8_t)(write - run_at);
            run_at = write++;
        } else {
            out[write++] = raw[i];
        }
    }
    out[run_at] = (uint8_t)(write - run_at);
    out[write++] = 0;
    session->tx_size = (uint8_t)write;
}

static void failure(opal_dap_session_t *session, uint64_t txn, uint8_t error)
{
    reply(session, ERROR, txn, &error, 1);
}

static void remember(opal_dap_session_t *session, uint8_t kind, uint64_t txn, const uint8_t *body, unsigned size)
{
    session->previous_txn = txn;
    session->previous_kind = kind;
    session->previous_payload_size = (uint8_t)size;
    session->previous_response_size = session->tx_size;
    if (size) memcpy(session->previous_payload, body, size);
    memcpy(session->previous_response, session->tx, session->tx_size);
    session->previous_valid = true;
}

static bool info_query(const uint8_t *request, size_t size, uint8_t *response, size_t *response_size)
{
    if (size != 2 || request[0] != 0 || request[1] < 0xFEU) return false;
    response[0] = 0;
    if (request[1] == 0xFEU) {
        response[1] = 1;
        response[2] = 1; /* DAP_Info packet count, one in-flight request. */
        *response_size = 3;
    } else {
        response[1] = 2;
        response[2] = OPAL_DAP_PACKET_BYTES;
        response[3] = 0;
        *response_size = 4;
    }
    return true;
}

static void handle(opal_dap_session_t *session, const uint8_t *raw, size_t size, uint32_t now_ms)
{
    if (size < HEADER_SIZE + CRC_SIZE || raw[0] != VERSION) return;
    const unsigned length = (unsigned)read_le(raw + 10, 2);
    if (length > OPAL_DAP_PACKET_BYTES || size != HEADER_SIZE + length + CRC_SIZE) return;
    if (crc32(raw, size - CRC_SIZE) != read_le(raw + size - CRC_SIZE, CRC_SIZE)) return;

    const uint8_t kind = raw[1];
    const uint64_t txn = read_le(raw + 2, 8);
    const uint32_t group = (uint32_t)(txn >> 32);
    const uint32_t counter = (uint32_t)txn;
    const uint8_t *body = raw + HEADER_SIZE;

    if (session->previous_valid && txn == session->previous_txn) {
        if (session->previous_kind != kind || session->previous_payload_size != length ||
            memcmp(body, session->previous_payload, length)) {
            failure(session, txn, BUSY);
            return;
        }
        memcpy(session->tx, session->previous_response, session->previous_response_size);
        session->tx_size = session->previous_response_size;
        return;
    }

    if (kind < OPEN || kind > KEEPALIVE) {
        failure(session, txn, BAD_KIND);
        return;
    }
    if (!group || !counter) {
        failure(session, txn, BAD_LENGTH);
        return;
    }
    if (kind == OPEN) {
        if (session->phase != OPAL_DAP_ARMED) {
            failure(session, txn, BUSY);
            return;
        }
        if (counter != 1 || length != sizeof(open_magic) || memcmp(body, open_magic, length)) {
            failure(session, txn, BAD_LENGTH);
            return;
        }
        const uint8_t capacity[] = {OPAL_DAP_PACKET_BYTES, 0};
        session->phase = OPAL_DAP_OPEN;
        reply(session, OPEN | REPLY, txn, capacity, sizeof(capacity));
    } else if (session->phase != OPAL_DAP_OPEN) {
        failure(session, txn, NOT_ARMED);
        return;
    } else if (group != (uint32_t)(session->previous_txn >> 32) || counter <= (uint32_t)session->previous_txn) {
        failure(session, txn, BUSY);
        return;
    } else if (kind == DATA) {
        if (length == 0) {
            failure(session, txn, BAD_LENGTH);
            return;
        }
        uint8_t response[OPAL_DAP_PACKET_BYTES] = {0};
        size_t response_size = 0;
        const bool ok = info_query(body, length, response, &response_size) ||
                        session->dispatch(session->dispatch_context, body, length, response,
                                          sizeof(response), &response_size);
        if (!ok || !response_size || response_size > sizeof(response)) {
            failure(session, txn, DISPATCH);
            remember(session, kind, txn, body, length);
            return;
        }
        reply(session, DATA | REPLY, txn, response, (unsigned)response_size);
    } else {
        if (length) {
            failure(session, txn, BAD_LENGTH);
            return;
        }
        if (kind == CLOSE) {
            session->phase = OPAL_DAP_CLOSING;
            session->closing_ms = now_ms;
        }
        reply(session, kind | REPLY, txn, NULL, 0);
    }
    remember(session, kind, txn, body, length);
    session->last_activity_ms = now_ms;
}

bool opal_dap_session_arm(opal_dap_session_t *session, opal_dap_dispatch_t dispatch,
                          void *context, uint32_t now_ms)
{
    if (!session || !dispatch || session->phase != OPAL_DAP_OFF) return false;
    *session = (opal_dap_session_t){.dispatch = dispatch, .dispatch_context = context,
                                    .last_activity_ms = now_ms, .phase = OPAL_DAP_ARMED};
    return true;
}

void opal_dap_session_stop(opal_dap_session_t *session, uint32_t now_ms)
{
    if (!session || session->phase == OPAL_DAP_OFF) return;
    session->phase = OPAL_DAP_CLOSING;
    session->closing_ms = now_ms;
    session->tx_size = session->rx_size = 0;
    session->skip_to_separator = false;
}

void opal_dap_session_poll(opal_dap_session_t *session, uint32_t now_ms)
{
    if (!session || (session->phase != OPAL_DAP_ARMED && session->phase != OPAL_DAP_OPEN)) return;
    if (now_ms - session->last_activity_ms >= OPAL_DAP_SESSION_IDLE_MS) {
        opal_dap_session_stop(session, now_ms);
        return;
    }
    if (session->rx_size && now_ms - session->last_rx_ms >= OPAL_DAP_FRAME_GAP_MS) {
        session->rx_size = 0;
        session->skip_to_separator = true;
    }
}

size_t opal_dap_session_feed(opal_dap_session_t *session, const uint8_t *bytes, size_t size, uint32_t now_ms)
{
    if (!session || !bytes) return 0;
    opal_dap_session_poll(session, now_ms);
    if (session->phase == OPAL_DAP_OFF || session->phase == OPAL_DAP_CLOSING || session->tx_size) return 0;
    if (size > OPAL_DAP_FEED_LIMIT) size = OPAL_DAP_FEED_LIMIT;
    size_t consumed = 0;
    while (consumed < size && !session->tx_size) {
        const uint8_t byte = bytes[consumed++];
        if (!byte) {
            if (!session->skip_to_separator && session->rx_size) {
                uint8_t raw[RAW_SIZE];
                const size_t decoded = decode(session->rx, session->rx_size, raw);
                handle(session, raw, decoded, now_ms);
            }
            session->rx_size = 0;
            session->skip_to_separator = false;
        } else if (!session->skip_to_separator) {
            if (session->rx_size == sizeof(session->rx)) {
                session->rx_size = 0;
                session->skip_to_separator = true;
            } else {
                session->rx[session->rx_size++] = byte;
                session->last_rx_ms = now_ms;
            }
        }
    }
    return consumed;
}

const uint8_t *opal_dap_session_reply(const opal_dap_session_t *session, size_t *size)
{
    if (size) *size = session ? session->tx_size : 0;
    return session && session->tx_size ? session->tx : NULL;
}

void opal_dap_session_reply_sent(opal_dap_session_t *session)
{
    if (session) session->tx_size = 0;
}

bool opal_dap_session_shutdown_ready(const opal_dap_session_t *session, uint32_t now_ms)
{
    return session && session->phase == OPAL_DAP_CLOSING &&
           (!session->tx_size || now_ms - session->closing_ms >= OPAL_DAP_CLOSE_GRACE_MS);
}

bool opal_dap_session_shutdown_complete(opal_dap_session_t *session, uint32_t now_ms)
{
    if (!opal_dap_session_shutdown_ready(session, now_ms)) return false;
    *session = (opal_dap_session_t){0};
    return true;
}
