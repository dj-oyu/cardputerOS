/* FreeRTOS primitives mapped onto CardputerOS cooperative threads.
 *
 * wireguard-lwip holds two static binary mutexes (wireguardif.c). The
 * scheduler is cooperative and the WireGuard work runs on one thread (the
 * net thread in this port), so a recursive cz_mutex_t gives the same
 * semantics without any blocking across scheduling points. */
#pragma once

#include "cz/kernel.h"

typedef cz_mutex_t StaticSemaphore_t;    /* storage, initialised in place */
typedef cz_mutex_t *SemaphoreHandle_t;

#define portMAX_DELAY (-1)               /* wait forever, like ESP-IDF */

static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf)
{
    cz_mutex_init(buf);
    return buf;
}

static inline int xSemaphoreTake(SemaphoreHandle_t s, int ticks_to_wait)
{
    (void)ticks_to_wait;                 /* cooperative: lock never spins */
    cz_mutex_lock(s);
    return 1;                            /* pdTRUE */
}

static inline int xSemaphoreGive(SemaphoreHandle_t s)
{
    cz_mutex_unlock(s);
    return 1;                            /* pdTRUE */
}
