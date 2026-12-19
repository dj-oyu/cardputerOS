/* Fast-key-erasure ChaCha20 DRBG core (portable, internal to lib/crypto).
 *
 *   refill:   ks = ChaCha20(key, nonce 0, counter 0)[0..256)
 *             key = ks[0..32), buf = ks[32..256)        (old key erased)
 *   small:    served from buf; served bytes are wiped immediately
 *   large:    K = key; key = ChaCha20(K, counter 0)[0..32);
 *             out = ChaCha20(K, counter 1...); K wiped
 *   mix:      key = SHA-512("cz-drbg" || key || input)[0..32); buf dropped
 *
 * Backtracking resistance: after any call the state no longer contains
 * anything that allows recomputing earlier output.                       */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define CZ__DRBG_BUF 224

typedef struct {
    uint8_t  key[32];
    uint8_t  buf[CZ__DRBG_BUF];
    size_t   avail;          /* unread bytes are the LAST avail bytes of buf */
    uint64_t generated;      /* bytes output since the last mix */
} cz__drbg_t;

void cz__drbg_mix(cz__drbg_t *d, const void *input, size_t len);
/* Buffered path, cheap for small requests (len <= CZ__DRBG_BUF). */
void cz__drbg_small(cz__drbg_t *d, uint8_t *out, size_t len);
/* Large path step 1: take the current key into k (caller wipes it) and
 * advance the state key.  Step 2 (no state access, may run with IRQs on):
 * cz__drbg_stream(k, out, len). */
void cz__drbg_ratchet(cz__drbg_t *d, uint8_t k[32], size_t len);
void cz__drbg_stream(const uint8_t k[32], uint8_t *out, size_t len);
/* Convenience: either path. */
void cz__drbg_generate(cz__drbg_t *d, uint8_t *out, size_t len);
