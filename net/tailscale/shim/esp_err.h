/* ESP-IDF error codes for the vendored MicroLink sources (net/tailscale shim). */
#pragma once

typedef int esp_err_t;

#define ESP_OK          0
#define ESP_FAIL        (-1)
#define ESP_NO_MEM      (-2)
#define ESP_TIMEOUT     (-3)
#define ESP_ERR_INVALID_MAC (-4)   /* AEAD tag mismatch (ml_noise.c) */
