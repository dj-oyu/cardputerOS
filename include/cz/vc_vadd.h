/* Synchronous VC4 vector addition. Inputs and output are ordinary CPU memory.
 * Exact input/output aliasing is allowed. On error the output is unchanged. */
#pragma once
#include <cz/types.h>

typedef enum {
    VC_VEC_ADD, VC_VEC_SUB, VC_VEC_MUL, VC_VEC_MIN, VC_VEC_MAX,
    VC_VEC_AND, VC_VEC_OR, VC_VEC_XOR, VC_VEC_COUNT
} vc_vec_op;

/* Internal TinyGL lowering. A successful CPU pass writes dst directly.
 * Otherwise *base is a new guarded allocation (payload at byte 64).
 * A failed transfer with -CZ_EIO pins the source buffers until reboot. */
int cz_vc_dispatch_ssbo(u8 **base, float *dst, const float *a, const float *b,
                        unsigned count, vc_vec_op op, float scale);

/* Driver contract for GL-owned storage. The caller keeps the inputs and
 * their backing allocations alive through completion. On -CZ_EIO the caller
 * must quarantine both inputs until reboot. On success, *base is a cz_free
 * allocation with the result at byte 64. count is a multiple of 16. */
int cz_vc_vadd_shared(u8 **base, const float *a, const float *b, unsigned count);

int cz_vc_vadd(float *out, const float *a, const float *b, unsigned count);
