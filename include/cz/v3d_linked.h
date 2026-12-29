/* Internal trusted compiler output only. Never expose as an application ABI. */
#pragma once
#include <cz/v3d_batch.h>

enum { SL_NATIVE_WORDS = 512, SL_NATIVE_INPUTS = 128,
       SL_NATIVE_VERTEX_WORDS = 512, SL_NATIVE_WIDTH = SL_NATIVE_VERTEX_WORDS, SL_NATIVE_HEIGHT, SL_NATIVE_TEX0, SL_NATIVE_TEX1,
       SL_NATIVE_TEXTURES = 8, SL_NATIVE_INV_W = SL_NATIVE_TEX0 + 2 * SL_NATIVE_TEXTURES, SL_NATIVE_INV_H,
       SL_NATIVE_CUBE_STRIDE, SL_NATIVE_INDEXED, SL_NATIVE_PICKS = 8 };
enum { SL_NATIVE_GATHER = SL_NATIVE_INDEXED + SL_NATIVE_PICKS };
typedef struct {
    u16 base, stride, elements, selector;
} sl_native_pick_t;
typedef struct {
    u64 code[SL_NATIVE_WORDS];
    u32 words, count;
    u16 input[SL_NATIVE_INPUTS]; /* scalar uniform offsets, or tokens above.
                                  WIDTH/HEIGHT are float pixel dimensions. */
    sl_native_pick_t pick[SL_NATIVE_PICKS];
} sl_native_code_t;

/* A draw-uniform array index costs one FIFO word per live component.
 * Mirror the compiler's select chain: non-integral and out-of-range
 * selectors leave element zero selected. Never use an unchecked offset. */
static inline bool cz_v3d_linked_pick(const sl_native_pick_t *p, const u32 *values,
                                      unsigned count, u32 *word)
{
    if (!values || p->selector >= count || p->base >= count || !p->elements ||
        !p->stride || p->elements - 1u > (count - 1u - p->base) / p->stride) return false;
    union { u32 bits; float value; } index = { .bits = values[p->selector] };
    unsigned i = 0;
    if (index.value >= 1.f && index.value < (float)p->elements &&
        (float)(unsigned)index.value == index.value) i = (unsigned)index.value;
    *word = values[p->base + i * p->stride];
    return true;
}
typedef struct {
    sl_native_code_t cs, vs, fs;
    bool sprites;
    u8 attribute_words; /* packed scalar inputs, zero defaults to eight */
    u32 vary; /* actual vertex varying scalar count */
    /* Fixed slice per sampler. A nonzero selector is one plus the FS
     * uniform slot, otherwise layer_bits contains a binary32 literal. */
    u32 layer_bits[SL_NATIVE_TEXTURES];
    u8 layer_selector[SL_NATIVE_TEXTURES];
} sl_native_t;
typedef struct {
    const sl_native_t *program;
    const u32 *vertex_uniforms, *fragment_uniforms; /* 64 fragment slots, vertex extent below */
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
    bool retain; /* reload the existing colour tiles. */
    bool rgba; /* out points to 4 bytes/pixel in linear RGBA mode */
    u32 clear_rgba;
    unsigned vertex_stride; /* bytes between vertices, zero defaults to 32 */
    /* Top-left raster coordinates, half-open. All zero means full target. */
    u16 clip_x, clip_y, clip_w, clip_h;
    u16 vp_x, vp_y, vp_w, vp_h; /* top-left, zero selects full target */
    u8 source_over; /* 1 premultiplied, 2 straight, 3 straight RGB / premultiplied alpha */
    bool reload_depth, packed_depth; /* load/store Z24S8 directly */
    unsigned vertex_uniform_count; /* scalar slots, zero defaults to the legacy 64 */
} cz_v3d_linked_draw_t;

/* GL scissor is measured from the lower left. Clip before narrowing, even
 * when a legal GLint origin plus GLsizei extent exceeds INT_MAX. A false
 * result means no draw, never a zero-sized hardware clip packet. */
static inline bool cz_v3d_linked_scissor(cz_v3d_linked_draw_t *d, const int box[4])
{
    i64 left = CZ_MAX(0, box[0]), bottom = CZ_MAX(0, box[1]);
    i64 right = CZ_MIN((i64)d->width, (i64)box[0] + box[2]);
    i64 top = CZ_MIN((i64)d->height, (i64)box[1] + box[3]);
    if (left >= right || bottom >= top) return false;
    d->clip_x = (u16)left;
    d->clip_y = (u16)(d->height - top);
    d->clip_w = (u16)(right - left);
    d->clip_h = (u16)(top - bottom);
    return true;
}

int cz_v3d_submit_linked(const cz_v3d_linked_draw_t *draw);
#if defined(CZ_FOX_BENCH) && !defined(CZ_USER_LIB)
/* Private diagnostics. Borrowed pointers expire on yield or cache reset. */
unsigned cz__gl_linked_count(void);
const sl_native_t *cz__gl_linked_get(unsigned i, const void **key, size_t *len);
void cz__gl_linked_reset(void);
void cz__gl_linked_stats(u32 *hits, u32 *misses, u32 *bytes);
#endif
