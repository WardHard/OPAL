#include "opal_dap_checked.h"

#include <string.h>

enum {
    PACKET_SIZE = 64, INFO = 0x00, HOST_STATUS = 0x01, CONNECT = 0x02, DISCONNECT = 0x03,
    TRANSFER_CONFIGURE = 0x04, TRANSFER = 0x05, TRANSFER_BLOCK = 0x06, WRITE_ABORT = 0x08,
    SWJ_PINS = 0x10, SWJ_CLOCK = 0x11, SWJ_SEQUENCE = 0x12, SWD_CONFIGURE = 0x13, SWD_SEQUENCE = 0x1d,
    SWD_PORT = 1, INVALID = 0xff, AP = 0x01, READ = 0x02, ADDRESS_MASK = 0x0f,
    SEQUENCE_CAPTURE = 0x80, SEQUENCE_RESERVED = 0x40,
    MAX_WAIT_RETRIES = 64, MAX_IDLE_CYCLES = 32, MIN_CLOCK_HZ = 100000, MAX_CLOCK_HZ = 2000000,
};

static unsigned le16(const uint8_t *data)
{
    return (unsigned)data[0] | ((unsigned)data[1] << 8);
}

static uint32_t le32(const uint8_t *data)
{
    return le16(data) | ((uint32_t)le16(data + 2) << 16);
}

static bool word_supported(const uint8_t *word)
{
#if defined(__GNUC__) && defined(__XTENSA__) && !defined(__clang__)
    /* The Xtensa GCC build uses GCC's documented signed left shift semantics.
     * The unchanged profile assembles words with the cast after the shift. */
    (void)word;
    return true;
#else
    return word[3] < 0x80U;
#endif
}

/* A failed flush of a posted AP read can leave the upstream cancellation
 * pointer at the current write operand. Its skip-only loop still expects
 * one descriptor per remaining transfer. Prove that this alternate walk
 * fits in the actual bytes before allowing the unmodified dispatcher. */
static bool canceled_suffix_fits(const uint8_t *request, size_t size, size_t offset, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (offset >= size) return false;
        const uint8_t flags = request[offset++];
        if (!(flags & READ) || (flags & 0x10U)) {
            if (size - offset < 4) return false;
            offset += 4;
        }
    }
    return true;
}

static unsigned transfer_bound(const uint8_t *request, size_t size)
{
    if (size < 4 || request[1] != 0 || request[2] == 0) return 0;
    size_t offset = 3;
    unsigned response = 3;
    bool posted = false;
    const unsigned count = request[2];
    for (unsigned i = 0; i < count; ++i) {
        if (offset >= size) return 0;
        const uint8_t flags = request[offset++];
        if (flags & ~ADDRESS_MASK) return 0;
        if (flags & READ) {
            response += 4;
            if (response > PACKET_SIZE) return 0;
        } else {
            if (size - offset < 4 || !word_supported(request + offset)) return 0;
            if (posted && !canceled_suffix_fits(request, size, offset, count - i - 1)) return 0;
            offset += 4;
        }
        posted = (flags & (AP | READ)) == (AP | READ);
    }
    return offset == size ? response : 0;
}

static unsigned block_bound(const uint8_t *request, size_t size)
{
    if (size < 5 || request[1] != 0 || (request[4] & ~ADDRESS_MASK)) return 0;
    const unsigned count = le16(request + 2);
    if (!count) return 0;
    if (request[4] & READ) return size == 5 && count <= (PACKET_SIZE - 4) / 4 ? 4 + count * 4 : 0;
    if (count > (PACKET_SIZE - 5) / 4 || size != 5 + count * 4) return 0;
    for (unsigned i = 0; i < count; ++i) if (!word_supported(request + 5 + i * 4)) return 0;
    return 4;
}

static unsigned sequence_bound(const uint8_t *request, size_t size)
{
    if (size < 3 || request[1] == 0) return 0;
    size_t offset = 2;
    unsigned response = 2;
    for (unsigned i = 0; i < request[1]; ++i) {
        if (offset >= size) return 0;
        const uint8_t info = request[offset++];
        if (info & SEQUENCE_RESERVED) return 0;
        const unsigned count = info & 0x3fU;
        const unsigned bytes = count ? (count + 7U) / 8U : 8U;
        if (info & SEQUENCE_CAPTURE) {
            response += bytes;
            if (response > PACKET_SIZE) return 0;
        } else {
            if (bytes > size - offset) return 0;
            offset += bytes;
        }
    }
    return offset == size ? response : 0;
}

static unsigned response_bound(const opal_dap_checked_t *state, const uint8_t *request, size_t size)
{
    switch (request[0]) {
    case CONNECT:
        return size == 2 && request[1] <= SWD_PORT ? 2 : 0;
    case DISCONNECT:
        return size == 1 ? 2 : 0;
    case TRANSFER_CONFIGURE:
        return size == 6 && request[1] <= MAX_IDLE_CYCLES && le16(request + 2) <= MAX_WAIT_RETRIES &&
               le16(request + 4) == 0 ? 2 : 0;
    case TRANSFER:
        return state->swd_open && state->configured ? transfer_bound(request, size) : 0;
    case TRANSFER_BLOCK:
        return state->swd_open && state->configured ? block_bound(request, size) : 0;
    case WRITE_ABORT:
        return state->swd_open && size == 6 && request[1] == 0 && word_supported(request + 2) ? 2 : 0;
    case SWJ_PINS:
        return state->swd_open && size == 7 && !(request[2] & ~3U) && le32(request + 3) == 0 ? 2 : 0;
    case SWJ_CLOCK:
        if (size == 5) {
            const uint32_t rate = le32(request + 1);
            if (rate >= MIN_CLOCK_HZ && rate <= MAX_CLOCK_HZ) return 2;
        }
        return 0;
    case SWJ_SEQUENCE:
        if (!state->swd_open || size < 3) return 0;
        return size == 2 + (request[1] ? (request[1] + 7U) / 8U : 32U) ? 2 : 0;
    case SWD_CONFIGURE:
        return size == 2 && !(request[1] & ~7U) ? 2 : 0;
    case SWD_SEQUENCE:
        return state->swd_open ? sequence_bound(request, size) : 0;
    default:
        return 0;
    }
}

static bool rejected(uint8_t *response, size_t *size)
{
    response[0] = INVALID;
    *size = 1;
    return true;
}

static bool info(uint8_t id, uint8_t *response, size_t capacity, size_t *size)
{
    static const uint8_t manufacturer[] = "OPAL";
    static const uint8_t product[] = "OPAL SWD";
    static const uint8_t version[] = "2.1.2";
    static const uint8_t capability[] = {1, 0};
    static const uint8_t packet_count[] = {1};
    static const uint8_t packet_size[] = {PACKET_SIZE, 0};
    const uint8_t *data = NULL;
    unsigned length = 0;
    switch (id) {
    case 1: data = manufacturer; length = sizeof(manufacturer); break;
    case 2: data = product; length = sizeof(product); break;
    case 4: data = version; length = sizeof(version); break;
    case 0xf0: data = capability; length = sizeof(capability); break;
    case 0xfe: data = packet_count; length = sizeof(packet_count); break;
    case 0xff: data = packet_size; length = sizeof(packet_size); break;
    }
    if (capacity < 2 + length) return rejected(response, size);
    response[0] = INFO;
    response[1] = (uint8_t)length;
    if (length) memcpy(response + 2, data, length);
    *size = 2 + length;
    return true;
}

void opal_dap_checked_init(opal_dap_checked_t *state, opal_dap_raw_dispatch_t raw)
{
    if (state) *state = (opal_dap_checked_t){.raw = raw};
}

bool opal_dap_checked_dispatch(void *context, const uint8_t *request, size_t request_size,
                               uint8_t *response, size_t response_capacity, size_t *response_size)
{
    if (!response_size) return false;
    *response_size = 0;
    if (!context || !request || !response || !response_capacity) return false;
    if (!request_size || request_size > PACKET_SIZE) return rejected(response, response_size);
    opal_dap_checked_t *state = context;
    const uint8_t command = request[0];
    if (command == INFO) {
        return request_size == 2 ? info(request[1], response, response_capacity, response_size) :
                                   rejected(response, response_size);
    }
    if (command == HOST_STATUS) {
        if (response_capacity < 2 || request_size != 3 || request[1] > 1 || request[2] > 1)
            return rejected(response, response_size);
        response[0] = HOST_STATUS;
        response[1] = 0;
        *response_size = 2;
        return true;
    }
    const unsigned bound = response_bound(state, request, request_size);
    if (!bound || bound > response_capacity) return rejected(response, response_size);
    if (!state->raw) return false;

    uint8_t input[PACKET_SIZE] = {0}, output[PACKET_SIZE] = {0};
    memcpy(input, request, request_size);
    const uint32_t result = state->raw(input, output);
    const unsigned consumed = result >> 16;
    const unsigned written = result & 0xffffU;
    const unsigned minimum = command == TRANSFER ? 3 : command == TRANSFER_BLOCK ? 4 : 2;
    if (written < minimum || written > bound || output[0] != command) return false;
    if (consumed != request_size && (command != TRANSFER || consumed < 3 || consumed > request_size ||
        output[1] >= input[2] || output[2] == 1)) return false;
    if (command == TRANSFER && (output[1] > input[2] || (written - 3U) % 4U)) return false;
    if (command == TRANSFER_BLOCK && (le16(output + 1) > le16(input + 2) ||
        written != 4U + ((input[4] & READ) ? 4U * le16(output + 1) : 0U))) return false;

    if (command == CONNECT) state->swd_open = output[1] == SWD_PORT;
    if (command == DISCONNECT && output[1] == 0) state->swd_open = false;
    if (command == TRANSFER_CONFIGURE && output[1] == 0) state->configured = true;
    memcpy(response, output, written);
    *response_size = written;
    return true;
}
