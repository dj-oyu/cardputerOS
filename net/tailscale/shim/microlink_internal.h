/* CardputerOS stand-in for MicroLink's microlink_internal.h.
 *
 * The upstream header (tools/cache/ref/microlink/components/microlink/include/)
 * describes the five-task ESP-IDF architecture: FreeRTOS queues/event groups,
 * mbedTLS session state, esp_netif, NVS. None of that transfers to a bare-metal
 * cooperative kernel, so this file carries only what ml_noise.c actually reads,
 * with identical field names and sizes (upstream lines 416-429 plus the
 * protocol constants at lines 132 and the Noise length defines).
 *
 * Vendored files that need more than this (ml_coord.c, ml_derp.c, ml_h2.c) are
 * deliberately NOT compiled yet - they will fail loudly rather than silently
 * mis-bind. docs/modules/tailscale.md lists which parts are wired. */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>            /* ml_noise.c builds the prologue with snprintf */
#include <string.h>

#include "esp_err.h"
#include "sdkconfig.h"

/* ---- control plane constants (upstream microlink_internal.h:126-132) ------ */
#ifdef CONFIG_ML_CTRL_HOST
#define ML_CTRL_HOST        CONFIG_ML_CTRL_HOST
#else
#define ML_CTRL_HOST        "controlplane.tailscale.com"
#endif
#define ML_CTRL_PORT        443
#define ML_CTRL_PROTOCOL_VER 131

/* ---- Noise protocol state (upstream lines 416-429, same layout) ----------- */
#define ML_NOISE_HASH_LEN   32
#define ML_NOISE_KEY_LEN    32
#define ML_NOISE_STATIC_KEY_LEN 32

typedef struct {
    uint8_t h[ML_NOISE_HASH_LEN];
    uint8_t ck[ML_NOISE_KEY_LEN];
    uint8_t local_static_private[32];
    uint8_t local_static_public[32];
    uint8_t local_ephemeral_private[32];
    uint8_t local_ephemeral_public[32];
    uint8_t remote_static_public[32];
    uint8_t tx_key[ML_NOISE_KEY_LEN];
    uint8_t rx_key[ML_NOISE_KEY_LEN];
    uint64_t tx_nonce;
    uint64_t rx_nonce;
    bool handshake_complete;
} ml_noise_state_t;

/* ---- Noise API used by ml_noise.c (upstream declarations, same shapes) --- */
void ml_noise_init(ml_noise_state_t *state,
                   const uint8_t *local_private, const uint8_t *local_public,
                   const uint8_t *remote_public);
esp_err_t ml_noise_write_msg1(ml_noise_state_t *state, uint8_t *out, size_t *out_len);
esp_err_t ml_noise_read_msg2(ml_noise_state_t *state, const uint8_t *msg, size_t len);
esp_err_t ml_noise_encrypt(const uint8_t *key, uint64_t nonce,
                          const uint8_t *ad, size_t ad_len,
                          const uint8_t *plaintext, size_t pt_len, uint8_t *ciphertext);
esp_err_t ml_noise_decrypt(const uint8_t *key, uint64_t nonce,
                          const uint8_t *ad, size_t ad_len,
                          const uint8_t *ciphertext, size_t ct_len, uint8_t *plaintext);
