#pragma once
enum { TEX_UNITS = 4, TEX_LEVELS = 11, TEX_SIZE = 1 << (TEX_LEVELS - 1),
       GL_TARGET_SIZE = 512, TEX_COUNT = 64, FBO_COUNT = 8, RBO_COUNT = 8 };

typedef struct {
    int w, h, format, bytes;
    u64 serial;     /* Identity of this image revision in the tiled cache. */
    u8 *rgba;       /* Bottom row first, A8, RGB565 or straight RGBA. */
    u8 *alpha;      /* Top-down alpha followed by low RGB bits in one allocation. */
    u8 *low;        /* Alias to alpha + w*h on RGBA attachments only. */
    u16 *dma;       /* Top row first, allocated for color attachments only. */
} gl_image_t;

typedef struct {
    gl_image_t image[TEX_LEVELS];
    int min, mag, wrap_s, wrap_t;
} gl_texobj_t;

typedef struct {
    unsigned tex, color, depth, stencil;
    int level;
} gl_fbo_t;

typedef struct {
    bool enabled;
    float uv[4], lod;
    int last_level;
    int pack, unpack, env, active;
    int row_length, skip_pixels, skip_rows;
    unsigned bound[TEX_UNITS], framebuffer, renderbuffer;
    bool textures[TEX_COUNT + 1], fbos[FBO_COUNT + 1], rbos[RBO_COUNT + 1];
    gl_texobj_t obj[TEX_COUNT + 1];
    gl_fbo_t fb[FBO_COUNT + 1];
    gl_image_t rb[RBO_COUNT + 1];
} gl_texture_t;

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
static void texture_sample_unit(cz_gl_ctx_t *c, unsigned unit, float s, float t, float rgba[4]);
static void texture_sample(cz_gl_ctx_t *c, float s, float t, float rgba[4]);
static void texture_color(cz_gl_ctx_t *c, float s, float t, float rgba[4]);
static int texture_depth_slot(cz_gl_ctx_t *c);
static int texture_stencil_slot(cz_gl_ctx_t *c);
static void texture_lod(cz_gl_ctx_t *c, unsigned unit, float dudx, float dvdx, float dudy, float dvdy);
