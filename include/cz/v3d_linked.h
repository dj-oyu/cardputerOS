/* Internal trusted compiler output only. Never expose as an application ABI. */
#pragma once
#include <cz/v3d_batch.h>

/* Linked programs use the same stage budget as the VC4 scheduler.
 * ELF links keep their separate private-compiler work bound. */
enum { SL_NATIVE_WORDS = CZ_V3D_USER_MAX_WORDS, SL_ELF_STAGE_WORDS = 512,
       SL_NATIVE_INPUTS = 128,
       SL_NATIVE_VERTEX_WORDS = 512, SL_NATIVE_WIDTH = SL_NATIVE_VERTEX_WORDS, SL_NATIVE_HEIGHT, SL_NATIVE_TEX0, SL_NATIVE_TEX1,
       SL_NATIVE_TEXTURES = 8, SL_NATIVE_INV_W = SL_NATIVE_TEX0 + 2 * SL_NATIVE_TEXTURES, SL_NATIVE_INV_H,
       SL_NATIVE_CUBE_STRIDE, SL_NATIVE_INDEXED, SL_NATIVE_PICKS = 8 };
enum { SL_NATIVE_GATHER = SL_NATIVE_INDEXED + SL_NATIVE_PICKS };
enum { SL_NATIVE_HDR = SL_NATIVE_GATHER + SL_NATIVE_PICKS,
       SL_NATIVE_INSTANCE = SL_NATIVE_HDR + 4 * SL_NATIVE_TEXTURES,
       SL_NATIVE_SAMPLE = SL_NATIVE_INSTANCE + 32 };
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
/* Shape and filter mode are compile-time parameters. Only trusted
 * host-side draw descriptors carry the memory addresses. */
enum { SL_CHANNELS_RGB, SL_CHANNELS_ALPHA, SL_CHANNELS_LUMINANCE, SL_CHANNELS_565 };
enum { SL_AXIS_CLAMP, SL_AXIS_REPEAT, SL_AXIS_MIRROR };
typedef struct {
    u16 w, h, depth;
    u8 word_bytes, linear;
    u8 wrap[3], array;
    u8 fp, components, channels, next_mip; /* 0/2/4 bytes per floating component, or normalized */
    float fraction; /* next_mip is a one-based direct descriptor, zero disables blending */
} sl_native_image_t;
typedef struct {
    const u8 *base;
    u32 bytes;
} sl_native_plane_t;
typedef struct {
    sl_native_code_t cs, vs, fs;
    bool sprites;
    u8 attribute_words; /* packed scalar inputs, zero defaults to eight */
    u32 vary; /* actual vertex varying scalar count */
    /* Fixed slice per sampler. A nonzero selector is one plus the FS
     * uniform slot, otherwise layer_bits contains a binary32 literal. */
    u32 layer_bits[SL_NATIVE_TEXTURES];
    u8 layer_selector[SL_NATIVE_TEXTURES];
    sl_native_image_t direct[SL_NATIVE_TEXTURES];
    unsigned lod_mask, implicit_mask;
    u8 gradient[SL_NATIVE_TEXTURES]; /* two bits per axis, 0 constant, 1 X, 2 Y, 255 unknown */
    u8 lod_selector[SL_NATIVE_TEXTURES];
    u32 lod_bits[SL_NATIVE_TEXTURES];
    u32 instance_mask; /* attribute scalar slots supplied once per instance */
} sl_native_t;

/* Each range is a run of consecutive vertices with a private set of
 * uniforms. Images, program, vertex format and pipeline state stay fixed. */
typedef struct {
    const u32 *vertex_uniforms, *fragment_uniforms;
    unsigned count;
} cz_v3d_linked_range_t;

/* Shared with the fixed function records. Reserve 128 words per range
 * on average for the two matrix streams and fragment uniforms. */
enum { CZ_V3D_LINKED_MAX_RANGES = 1024, CZ_V3D_LINKED_FIFO_WORDS = 128 * 1024 };

static inline unsigned cz_v3d_linked_stage_stride(const sl_native_code_t *s)
{
    /* Leave an addressable block even for stages without uniforms. */
    return s->count ? (s->count + 3u) & ~3u : 4u;
}

static inline unsigned cz_v3d_linked_range_limit(const sl_native_t *p)
{
    if (p->cs.count > SL_NATIVE_INPUTS || p->vs.count > SL_NATIVE_INPUTS ||
        p->fs.count > SL_NATIVE_INPUTS) return 0;
    unsigned words = cz_v3d_linked_stage_stride(&p->cs) + cz_v3d_linked_stage_stride(&p->vs)
                   + cz_v3d_linked_stage_stride(&p->fs);
    unsigned capacity = CZ_V3D_LINKED_FIFO_WORDS / words;
    return capacity < CZ_V3D_LINKED_MAX_RANGES ? capacity : CZ_V3D_LINKED_MAX_RANGES;
}

typedef struct {
    const sl_native_t *program;
    const u32 *vertex_uniforms, *fragment_uniforms; /* 64 fragment slots, vertex extent below */
    const float *vertices; /* interleaved floats, triangles */
    unsigned count, width, height;
    float line_width; /* positive for independent line pairs, zero for triangles */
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
    const sl_native_plane_t *direct; /* kernel-owned, never user addresses */
    u8 depth_func; /* 1..8 = NEVER..ALWAYS, zero selects legacy LESS/LEQUAL */
    bool depth_read_only, msaa4;
    u8 stencil_words;
    u32 stencil_setup[3]; /* trusted front, back, write mask setup */
    u8 sample_index; /* 1..4 select a retained sample, 0 is pixel centre */
    const float *instance; /* 32 scalar slots, read during submission */
    const cz_v3d_linked_range_t *ranges;
    unsigned range_count; /* zero uses the single pair of uniform pointers above */
    /* Optional kernel-owned u16 stream. Both count and range counts then
     * measure indices. The indices address the whole vertex buffer. Each
     * uniform range gets a separate, ascending span of vertex IDs. */
    const u16 *indices;
    unsigned vertex_count;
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

/* Trusted compiler output only. Each scalar occupies a 16-lane row.
 * The caller pads the final block and consumes only live output lanes. */
int cz_v3d_feedback(const sl_native_code_t *s, const u32 *values, unsigned count,
                    const float *inputs, unsigned in_rows, float *outputs, unsigned out_rows);
#if defined(CZ_FOX_BENCH) && !defined(CZ_USER_LIB)
/* Private diagnostics. Borrowed pointers expire on yield or cache reset. */
unsigned cz__gl_linked_count(void);
const sl_native_t *cz__gl_linked_get(unsigned i, const void **key, size_t *len);
void cz__gl_linked_reset(void);
void cz__gl_linked_stats(u32 *hits, u32 *misses, u32 *bytes);
#endif
