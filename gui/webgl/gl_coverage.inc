/* The hardware resolve exposes only averaged colour. Retain the individual
 * samples for masked draws until multisampling is disabled. Single-sample
 * FBOs never borrow the default surface's sample planes. */
static bool sample_active(const cz_gl_ctx_t *c)
{
    return c->msaa4 && !c->texture.framebuffer &&
           (c->sample_coverage || c->alpha_coverage || c->sample_color);
}

void glSampleCoverage(float value, bool invert)
{
    if (!outside()) return;
    cz_gl_ctx_t *c = g_ctx;
    value = sat(value);
    if ((value != c->sample_value || invert != c->sample_invert) && gl_sync()) {
        c->sample_value = value;
        c->sample_invert = invert;
    }
}

static void sample_release(cz_gl_ctx_t *c)
{
    if (c->sample_color) gl_depth_release((float *)c->sample_color);
    cz_free(c->sample_depth);
    cz_free(c->sample_stencil);
    c->sample_color = NULL;
    c->sample_depth = NULL;
    c->sample_stencil = NULL;
}

static bool sample_storage(cz_gl_ctx_t *c, int n, int d, int s)
{
    /* Sample zero uses the ordinary depth and stencil planes. Colour must
     * keep a separate resolved result for readback and presentation. */
    if (!c->sample_color) {
        c->sample_color = (u16 *)gl_depth_plane(2 * n);
        if (!c->sample_color) goto fail;
        for (int i = 0; i < 4; ++i)
            memcpy(c->sample_color + i*n, c->out, n * sizeof(u16));
    }
    if (d == 0 && !c->sample_depth) {
        c->sample_depth = cz_malloc(3 * n * sizeof(float));
        if (!c->sample_depth) goto fail;
        for (int i = 0; i < 3; ++i)
            memcpy(c->sample_depth + i*n, c->z[0], n * sizeof(float));
    }
    if (s == 0 && !c->sample_stencil) {
        c->sample_stencil = cz_malloc(3 * n);
        if (!c->sample_stencil) goto fail;
        for (int i = 0; i < 3; ++i)
            memcpy(c->sample_stencil + i*n, c->st[0], n);
    }
    return true;
fail:
    gl_error(GL_OUT_OF_MEMORY);
    c->failure = -CZ_ENOMEM;
    return false;
}

static void sample_clear(cz_gl_ctx_t *c, int i, int n, u16 mask, u16 col, int d, int s)
{
    for (int j = 0; j < 4; ++j) {
        u16 *p = &c->sample_color[i + j*n];
        *p = (*p & ~mask) | (col & mask);
        if (j == 3) break;
        if (d == 0 && c->sample_depth)
            c->sample_depth[i + j*n] = c->depth_clear;
        if (s == 0 && c->sample_stencil) {
            u8 *q = &c->sample_stencil[i + j*n];
            *q = (*q & ~c->swrite) | (c->sclear & c->swrite);
        }
    }
}

static void sample_resolve(cz_gl_ctx_t *c, int n)
{
    for (int i = 0; i < n; ++i) {
        unsigned rb = 0, g = 0;
        for (int j = 0; j < 4; ++j) {
            unsigned p = c->sample_color[i + j*n];
            rb += p & 0xf81f;
            g += p & 0x07e0;
        }
        c->out[i] = (((rb + 0x1002) >> 2) & 0xf81f) | (((g + 0x40) >> 2) & 0x07e0);
    }
}
