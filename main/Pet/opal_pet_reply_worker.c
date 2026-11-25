#include "opal_pet_reply_worker.h"

#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum {
    WORKER_CORE = 0,
    WORKER_PRIORITY = tskIDLE_PRIORITY + 1,
    WORKER_STACK_BYTES = 2304,
    HISTORY_SIZE = 6,
    MAX_ATTEMPTS = 4,
};

typedef struct {
    uint32_t id;
    uint32_t seed;
    uint8_t gesture, context;
} reply_request_t;

static StaticTask_t worker_tcb;
static _Alignas(portBYTE_ALIGNMENT) StackType_t worker_stack[WORKER_STACK_BYTES / sizeof(StackType_t)];
static TaskHandle_t worker_task;

static StaticQueue_t request_queue_header;
static StaticQueue_t result_queue_header;
static reply_request_t request_queue_storage;
static opal_pet_reply_result_t result_queue_storage;
static QueueHandle_t requests;
static QueueHandle_t results;
static char history[HISTORY_SIZE][OPAL_PET_REPLY_CAPACITY];
static unsigned history_index;

static unsigned repetition(const char *text, size_t length)
{
    if (!length) return 255;
    unsigned score = 0;
    for (unsigned i = 0; i < HISTORY_SIZE; ++i) {
        if (!history[i][0]) continue;
        const size_t previous = strlen(history[i]);
        if (length >= 12 && previous == length && !memcmp(text, history[i], length - 3)) {
            score += 12;
        } else {
            if (length >= 15 && previous >= 15 && !memcmp(text, history[i], 12)) score += 2;
            if (length >= 18 && previous >= 18 &&
                !memcmp(text + length - 15, history[i] + previous - 15, 12)) score += 1;
        }
    }
    return score;
}

static void reply_worker(void *arg)
{
    (void)arg;
    for (;;) {
        reply_request_t request;
        if (xQueueReceive(requests, &request, portMAX_DELAY) != pdTRUE) continue;

        opal_pet_reply_result_t result = {
            .request_id = request.id, .gesture = request.gesture, .context = request.context,
        };
        const int64_t started = esp_timer_get_time();
        unsigned best = 255;
        uint32_t seed = request.seed;
        for (unsigned attempt = 0; attempt < MAX_ATTEMPTS; ++attempt) {
            char text[OPAL_PET_REPLY_CAPACITY] = {0};
            const size_t size = opal_pet_reply_generate_context(request.gesture, request.context, seed, text);
            const unsigned score = repetition(text, size);
            ++result.attempts;
            if (score < best) {
                best = score;
                memcpy(result.text, text, sizeof(result.text));
            }
            if (score == 0) break;
            seed += UINT32_C(0x9e3779b9);
            if (!seed) seed = 1;
        }
        if (result.text[0]) {
            memcpy(history[history_index], result.text, sizeof(result.text));
            history_index = (history_index + 1U) % HISTORY_SIZE;
        }
        const int64_t elapsed = esp_timer_get_time() - started;
        result.elapsed_us = elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
        xQueueOverwrite(results, &result);
    }
}

bool opal_pet_reply_worker_start(void)
{
    if (worker_task != NULL) return true;
    requests = xQueueCreateStatic(1, sizeof(request_queue_storage),
                                  (uint8_t *)&request_queue_storage, &request_queue_header);
    results = xQueueCreateStatic(1, sizeof(result_queue_storage),
                                 (uint8_t *)&result_queue_storage, &result_queue_header);
    if (requests == NULL || results == NULL) return false;

    worker_task = xTaskCreateStaticPinnedToCore(reply_worker, "pet_reply", sizeof(worker_stack),
                                               NULL, WORKER_PRIORITY, worker_stack,
                                               &worker_tcb, WORKER_CORE);
    return worker_task != NULL;
}

bool opal_pet_reply_request(uint8_t gesture, uint8_t context, uint32_t seed, uint32_t request_id)
{
    if (worker_task == NULL) return false;
    const reply_request_t request = {.id = request_id, .seed = seed, .gesture = gesture, .context = context};
    return xQueueOverwrite(requests, &request) == pdPASS;
}

bool opal_pet_reply_receive(opal_pet_reply_result_t *out)
{
    return worker_task != NULL && out != NULL && xQueueReceive(results, out, 0) == pdTRUE;
}
