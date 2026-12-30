/* Kernel-private browser command adapter. Never part of the ELF ABI. */
#pragma once

/* Consecutive float uniform updates only. The caller validates the full
 * payload spans before enqueueing, keeps them immutable through the call
 * and drains the batch before the next non-uniform operation. Data may
 * be unaligned. Kinds 1..4 are vectors and 10, 9, 16 are mat2, mat3, mat4. */
typedef struct {
    int loc, kind, count;
    const void *data;
} cz_webgl_uniform_t;

void cz_webgl_uniform_batch(const cz_webgl_uniform_t *items, unsigned n);
