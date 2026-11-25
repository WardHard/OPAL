#ifndef OPAL_BOOT_H
#define OPAL_BOOT_H

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Repeat the full-screen opening using two direct-DMA strip buffers.
 * Call from a worker after display initialization. Returns only on error. */
esp_err_t opal_boot_loop(void);

/* Run a finite number of cycles (zero means repeat). The optional hook runs
 * between complete frames and fade updates, never while DMA owns a frame.
 * Return false to stop; ESP_OK then means a clean, drained early exit. */
typedef bool (*opal_boot_poll_fn)(void *context);
esp_err_t opal_boot_play(uint32_t cycles, opal_boot_poll_fn poll, void *context);

#ifdef __cplusplus
}
#endif

#endif
