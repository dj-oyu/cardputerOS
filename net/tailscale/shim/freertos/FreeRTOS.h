/* FreeRTOS base header stand-in (net/tailscale shim).
 *
 * Only what the vendored sources need:
 *   - semaphores (wireguard-lwip's two static mutexes) -> cz_mutex_t
 *   - short critical sections (nacl_box.c's shared-secret cache) -> IRQ
 *     masking through cz_irq_save()/cz_irq_restore(), which is what a
 *     single-core ESP-IDF portMUX does too. The vendored section never
 *     blocks and never nests, so saving flags in the handle is correct.
 * CardputerOS has no task pinning or tick-based delays, so nothing else is
 * provided; MicroLink's five-task model is replaced by cz_thread_create(). */
#pragma once

#include "cz/kernel.h"
#include "freertos/semphr.h"

typedef void *TaskHandle_t;

/* ---- portMUX (short non-blocking critical sections) ---------------------- */
typedef struct {
    cz_irqflags_t flags;
} portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED { 0 }

static inline void taskENTER_CRITICAL(portMUX_TYPE *mux)
{
    mux->flags = cz_irq_save();
}

static inline void taskEXIT_CRITICAL(portMUX_TYPE *mux)
{
    cz_irq_restore(mux->flags);
}
