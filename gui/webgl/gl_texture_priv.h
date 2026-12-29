#pragma once
#include <cz/v3d_batch.h>
enum { TEX_UNITS = 8, TEX_LEVELS = 11, TEX_SIZE = 1 << (TEX_LEVELS - 1),
       GL_TARGET_SIZE = 512, TEX_COUNT = 64, FBO_COUNT = 8, RBO_COUNT = 8 };

typedef struct {
    int w, h, format, bytes, depth;
    u8 fp; /* 0 for normalized storage, otherwise bytes per floating component */
    bool srgb; /* unsigned-byte uploads decoded into linear half-float channels */
    bool fp_packed, fp_rejected; /* lossless TMU representation for this revision */
    u64 serial;     /* Identity of this image revision in the tiled cache. */
    u8 *rgba;       /* Bottom row first, A8, RGB565, RGBA8 or packed float components. */
    u8 *alpha;      /* Top-down alpha followed by low RGB bits in one allocation. */
    u8 *low;        /* Alias to alpha + w*h on RGBA attachments only. */
    u16 *dma;       /* Top row first, allocated for color attachments only. */
} gl_image_t;

typedef struct {
    int min, mag, wrap_s, wrap_t, wrap_r;
    float min_lod, max_lod;
    int compare_mode, compare_func;
} gl_sampler_t;
typedef struct {
    gl_image_t image[TEX_LEVELS]; /* 2D or cube positive X */
    gl_image_t (*extra)[TEX_LEVELS]; /* remaining five faces, only for cubes */
    union {
        gl_sampler_t sampler;
        struct { int min, mag, wrap_s, wrap_t, wrap_r; };
    };
    int target, immutable, base_level, max_level;
    cz_v3d_dirty_t dirty; /* partial updates for 2D base level */
} gl_texobj_t;

enum { GL_COLOR_SLOTS = 4 };
typedef struct {
    unsigned tex, color;
    int level, face;
} gl_attachment_t;
typedef struct {
    union {
        gl_attachment_t slot[GL_COLOR_SLOTS];
        struct { unsigned tex, color; int level, face; };
    };
    unsigned depth, stencil;
    unsigned draw_xor; /* zero-initialized FBO enables output 0 only */
    int read;          /* -1 disables reads */
} gl_fbo_t;

typedef struct {
    bool enabled;
    float uv[4], lod;
    int last_level;
    int pack, unpack, env, active;
    int row_length, skip_pixels, skip_rows;
    unsigned bound[TEX_UNITS], framebuffer, renderbuffer;
    unsigned cube_bound[TEX_UNITS], volume_bound[TEX_UNITS], array_bound[TEX_UNITS];
    bool samplers[TEX_COUNT + 1];
    gl_sampler_t sampler[TEX_COUNT + 1];
    unsigned sampler_bound[TEX_UNITS];
    bool cube_ready[TEX_UNITS], volume_ready[TEX_UNITS]; /* completeness snapshot at glBegin */
    bool cube[TEX_COUNT + 1];
    bool textures[TEX_COUNT + 1], fbos[FBO_COUNT + 1], rbos[RBO_COUNT + 1];
    bool texture_live[TEX_COUNT + 1], fb_live[FBO_COUNT + 1], rb_live[RBO_COUNT + 1];
    gl_texobj_t obj[TEX_COUNT + 1];
    gl_fbo_t fb[FBO_COUNT + 1];
    unsigned fragment_mask;
    float fragment[4*GL_COLOR_SLOTS];
    gl_image_t rb[RBO_COUNT + 1];
    unsigned read_framebuffer; /* framebuffer is the draw binding */
} gl_texture_t;

#ifdef CZ_GL_EXTENDED_IMPL
static inline const gl_sampler_t *tex_sampler(const gl_texture_t *t, unsigned unit, const gl_texobj_t *obj)
{
    unsigned name = t->sampler_bound[unit];
    return name ? &t->sampler[name] : &obj->sampler;
}
static int shader_volume(unsigned index);
static gl_image_t *tex_slot(gl_texture_t *t, unsigned binding, unsigned i);
static unsigned tex_draw_mask(const gl_texture_t *t);
static bool es_draw_none(cz_gl_ctx_t *c);
static void texture_init(cz_gl_ctx_t *c);
static void texture_destroy(cz_gl_ctx_t *c);
static bool texture_get(int pname, int *out);
static u16 *texture_target(cz_gl_ctx_t *c, int *w, int *h);
static bool texture_feedback(cz_gl_ctx_t *c);
static u8 *texture_alpha(cz_gl_ctx_t *c);
static u8 *texture_low(cz_gl_ctx_t *c);

static inline u8 tex_pack_low(const u8 *src)
{
    return (u8)((src[0] & 7) << 5 | (src[1] & 3) << 3 | (src[2] & 7));
}

static inline void tex_unpack_low(u8 *dst, u8 low)
{
    dst[0] = (dst[0] & 248) | (low >> 5);
    dst[1] = (dst[1] & 252) | ((low >> 3) & 3);
    dst[2] = (dst[2] & 248) | (low & 7);
}

static void texture_commit(cz_gl_ctx_t *c);
static bool shader_cube(unsigned index);
static gl_image_t *texture_cube_image(gl_texture_t *t, unsigned unit, int face, int level);
static void texture_sample_cube(cz_gl_ctx_t *c, unsigned unit, float x, float y, float z, float lod, float rgba[4]);
static void texture_sample_unit(cz_gl_ctx_t *c, unsigned unit, float s, float t, float rgba[4]);
static void texture_sample(cz_gl_ctx_t *c, float s, float t, float rgba[4]);
static void texture_color(cz_gl_ctx_t *c, float s, float t, float rgba[4]);
static inline int texture_depth_bits(cz_gl_ctx_t *c);
static int texture_depth_slot(cz_gl_ctx_t *c);
static int texture_stencil_slot(cz_gl_ctx_t *c);
static void texture_lod(cz_gl_ctx_t *c, unsigned unit, float dudx, float dvdx, float dudy, float dvdy);
#endif
