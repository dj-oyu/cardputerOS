/* Internal trusted compiler output only. Never expose as an application ABI. */
#pragma once
#include <cz/v3d_batch.h>

enum { SL_NATIVE_WORDS = 512, SL_NATIVE_INPUTS = 128,
       SL_NATIVE_WIDTH = 256, SL_NATIVE_HEIGHT, SL_NATIVE_TEX0, SL_NATIVE_TEX1 };
typedef struct {
    u64 code[SL_NATIVE_WORDS];
    u32 words, count;
    u16 input[SL_NATIVE_INPUTS]; /* scalar uniform offsets, or tokens above.
                                  WIDTH/HEIGHT are float pixel dimensions. */
} sl_native_code_t;
typedef struct {
    sl_native_code_t cs, vs, fs;
    u32 vary; /* actual vertex varying scalar count */
} sl_native_t;
typedef struct {
    const sl_native_t *program;
    const u32 *vertex_uniforms, *fragment_uniforms; /* 64 scalar slots each */
    const float *vertices; /* 8 floats per vertex, triangles */
    unsigned count, width, height;
    u16 *out;
    u16 clear;
    bool depth; /* LESS with writes, initial depth 1, otherwise always/no writes */
    bool lequal;
    float *depth_out; /* if depth, full frame of normalized depth values */
    const cz_v3d_batch_t *texture; /* optional atlas fields */
} cz_v3d_linked_draw_t;
int cz_v3d_submit_linked(const cz_v3d_linked_draw_t *draw);
