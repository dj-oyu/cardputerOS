/* AG100-R Tables 27-28. GL comparisons are contiguous in hardware order.
 * The FX rasterizer's front face is GL_CCW (the viewport flips Y). */
static unsigned native_stencil_op(int op)
{
    switch (op) {
    case GL_ZERO: return 0;
    case GL_REPLACE: return 2;
    case GL_INCR: return 3;
    case GL_DECR: return 4;
    case GL_INVERT: return 5;
    case GL_INCR_WRAP: return 6;
    case GL_DECR_WRAP: return 7;
    default: return 1; /* KEEP */
    }
}

static u32 native_stencil_face(int func, u8 ref, u8 mask, const int op[3])
{
    return (3u << 28) | (native_stencil_op(op[1]) << 25) |
           (native_stencil_op(op[2]) << 22) | (native_stencil_op(op[0]) << 19) |
           ((unsigned)(func - GL_NEVER) << 16) | ((unsigned)ref << 8) | mask;
}

static void native_stencil_setup(cz_v3d_linked_draw_t *d, const cz_gl_ctx_t *c)
{
    u32 front = native_stencil_face(c->sfunc, c->sref, c->smask, c->sops);
    u32 back = native_stencil_face(c->back_func, c->back_ref, c->back_mask, c->back_ops);
    bool swap = c->front != GL_CCW;
    if (front == back)
        d->stencil_setup[d->stencil_words++] = (3u << 30) | front;
    else {
        d->stencil_setup[d->stencil_words++] = (1u << 30) | (swap ? back : front);
        d->stencil_setup[d->stencil_words++] = (2u << 30) | (swap ? front : back);
    }
    if (c->swrite != 255 || c->back_write != 255)
        d->stencil_setup[d->stencil_words++] = swap ? (c->swrite << 8) | c->back_write :
                                                       (c->back_write << 8) | c->swrite;
}

/* The CPU planes remain independently addressable. Only the low byte of
 * a packed Z24S8 word carries stencil. Preserve every depth bit. */
static void native_stencil_pack(float *depth, const u8 *st, unsigned count)
{
    u8 *p = (u8 *)depth;
    for (unsigned i = 0; i < count; ++i) p[4*i] = st[i];
}

static void native_stencil_read(u8 *st, const float *depth, unsigned count)
{
    const u8 *p = (const u8 *)depth;
    for (unsigned i = 0; i < count; ++i) st[i] = p[4*i];
}
