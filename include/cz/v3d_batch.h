/* Private bridge for TinyGL's textured NV path. */
#pragma once
#include <cz/v3d.h>

enum { CZ_V3D_BATCH_REPLACE, CZ_V3D_BATCH_PREMUL, CZ_V3D_BATCH_STRAIGHT };
/* Half-open bottom-up texel bounds, accumulated from the exact cached
 * revision. Zero base or a cache mismatch requests a complete upload. */
typedef struct {
    u64 base;
    u16 x0, y0, x1, y1;
} cz_v3d_dirty_t;

typedef struct {
    const void *vertices; /* packed NV position, RGBA, ST. Nine words each. */
    u16 x, y, w, h;      /* top-left clip window */
    u8 blend;
    bool retain;          /* reload resolved RGB565 tiles before this draw */
    const u8 *pixels;    /* bottom-up A8 (fixed pipeline) or RGBA8888 */
    unsigned width, height, bytes;
    u8 mode;             /* TMU word 1 bits 7:0 */
    u64 serial;          /* unique image revision, zero disables caching */
    /* Stencil-only pass. Read back the result into this w*h byte array.
     * Start with a uniform clear and use AG100-R Table 27 op codes. */
    u8 *stencil;
    u8 initial, op, ref;
    cz_v3d_dirty_t dirty;
    /* Kernel linked path only. Face order +X,-X,+Y,-Y,+Z,-Z. The accessor
     * borrows an image for the synchronous upload without copying a table. */
    bool cube;
    u8 last_level;
    void *object;
    const u8 *(*image)(void *object, unsigned face, unsigned level, u64 *serial);
} cz_v3d_batch_t;

/* Linear source storage and vertices remain valid until this returns. */
int cz_v3d_submit_batch(const cz_v3d_frame_t *frame, const cz_v3d_batch_t *batch);
