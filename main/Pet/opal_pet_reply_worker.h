#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "opal_pet_reply.h"

typedef struct {
    uint32_t request_id;
    uint32_t elapsed_us;
    uint8_t gesture, context, attempts;
    char text[OPAL_PET_REPLY_CAPACITY];
} opal_pet_reply_result_t;

/* Call from the app's startup task before any request or receive. */
bool opal_pet_reply_worker_start(void);

/* These task-context calls never wait. A new request replaces pending work.
 * An in-flight reply can complete with its original request ID. */
bool opal_pet_reply_request(uint8_t gesture, uint8_t context, uint32_t seed, uint32_t request_id);
bool opal_pet_reply_receive(opal_pet_reply_result_t *out);
