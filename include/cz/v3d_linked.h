/* Internal trusted compiler output only. Never expose as an application ABI. */
#pragma once
#include <cz/v3d_batch.h>

enum { SL_NATIVE_WORDS = 512, SL_NATIVE_INPUTS = 128,
       SL_NATIVE_WIDTH = 256, SL_NATIVE_HEIGHT, SL_NATIVE_TEX0, SL_NATIVE_TEX1,
       SL_NATIVE_TEXTURES = 8, SL_NATIVE_INV_W = SL_NATIVE_TEX0 + 2 * SL_NATIVE_TEXTURES, SL_NATIVE_INV_H };
typedef struct {
    u64 code[SL_NATIVE_WORDS];
    u32 words, count;
    u16 input[SL_NATIVE_INPUTS]; /* scalar uniform offsets, or tokens above.
                                  WIDTH/HEIGHT are float pixel dimensions. */
} sl_native_code_t;
typedef struct {
    sl_native_code_t cs, vs, fs;
    bool sprites;
    u8 attribute_words; /* packed scalar inputs, zero defaults to eight */
    u32 vary; /* actual vertex varying scalar count */
} sl_native_t;
typedef struct {
    const sl_native_t *program;
    const u32 *vertex_uniforms, *fragment_uniforms; /* 64 scalar slots each */
    const float *vertices; /* interleaved floats, triangles */
    unsigned count, width, height;
    u16 *out;
    u16 clear;
    bool depth; /* LESS with writes, initial depth 1, otherwise always/no writes */
    bool lequal;
    float *depth_out; /* optional normalized depth readback. NULL discards tile depth */
    const cz_v3d_batch_t *texture; /* array of texture_count entries */
    unsigned texture_count; /* zero with a non-null texture means one */
    u8 faces; /* enabled raster faces: 1 CCW, 2 CW, 3 both. Zero defaults to both. */
    bool retain; /* reload the existing colour tiles. No depth reload. */
    bool rgba; /* out points to 4 bytes/pixel in linear RGBA mode */
    u32 clear_rgba;
    unsigned vertex_stride; /* bytes between vertices, zero defaults to 32 */
} cz_v3d_linked_draw_t;
int cz_v3d_submit_linked(const cz_v3d_linked_draw_t *draw);
#if defined(CZ_FOX_BENCH) && !defined(CZ_USER_LIB)
/* Private diagnostics. Borrowed pointers expire on yield or cache reset. */
unsigned cz__gl_linked_count(void);
const sl_native_t *cz__gl_linked_get(unsigned i, const void **key, size_t *len);
void cz__gl_linked_reset(void);
void cz__gl_linked_stats(u32 *hits, u32 *misses, u32 *bytes);
#endif
