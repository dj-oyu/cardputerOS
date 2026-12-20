/* ESP-IDF randomness mapped onto CardputerOS (net/tailscale shim). */
#pragma once

#include "cz/crypto.h"                  /* cz_random_bytes() */
#include <stddef.h>
#include <stdint.h>

static inline void esp_fill_random(void *buf, size_t len)
{
    cz_random_bytes(buf, len);
}
