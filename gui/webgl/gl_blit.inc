/* Colour-only ES framebuffer blit. GL rectangles use bottom-left coordinates;
 * DMA surfaces and the auxiliary RGBA planes are top-down. */
static void blit_linear(const u16 *src, const gl_image_t *im, int w, int h,
                        double sx, double sy, u8 rgba[4])
{
    /* Clamp the interpolation footprint at image edges, not at the
     * rectangle edges. The caller has already clipped the sample centre. */
    double x = sx > 0.5 ? sx - 0.5 : 0;
    double y = sy > 0.5 ? sy - 0.5 : 0;
    int x0 = (int)x, y0 = (int)y;
    int x1 = CZ_MIN(x0 + 1, w - 1), y1 = CZ_MIN(y0 + 1, h - 1);
    float u = x - x0, v = y - y0;
    int a = (h - 1 - y0)*w, b = (h - 1 - y1)*w;
    u8 p[4][4];
    tex_read_color(src, im->alpha, im->low, a + x0, p[0]);
    tex_read_color(src, im->alpha, im->low, a + x1, p[1]);
    tex_read_color(src, im->alpha, im->low, b + x0, p[2]);
    tex_read_color(src, im->alpha, im->low, b + x1, p[3]);
    for (int k = 0; k < 4; ++k) {
        float lo = p[0][k] + (p[1][k] - p[0][k])*u;
        float hi = p[2][k] + (p[3][k] - p[2][k])*u;
        rgba[k] = (u8)(lo + (hi - lo)*v + 0.5f);
    }
}

void glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1,
                       GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                       GLbitfield mask, GLenum filter)
{
    if (!outside()) return;
    if (filter != GL_NEAREST && filter != GL_LINEAR) return gl_error(GL_INVALID_ENUM);
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT))
        return gl_error(GL_INVALID_VALUE);
    cz_gl_ctx_t *c = g_ctx;
    gl_texture_t *t = &c->texture;
    if (tex_status(t, t->read_framebuffer) != GL_FRAMEBUFFER_COMPLETE ||
        tex_status(t, t->framebuffer) != GL_FRAMEBUFFER_COMPLETE)
        return gl_error(GL_INVALID_FRAMEBUFFER_OPERATION);
    if (!mask) return;
    const gl_image_t *read = tex_attachment_at(t, t->read_framebuffer);
    const gl_image_t *draw = tex_attachment(t);
    unsigned enabled = tex_draw_mask(t);
    if (!enabled) return;
    for (unsigned slots = enabled; slots; slots &= slots-1)
        if (tex_slot(t, t->framebuffer, __builtin_ctz(slots)) == read) return gl_error(GL_INVALID_OPERATION);
    if (mask != GL_COLOR_BUFFER_BIT || read == draw ||
        ((!t->read_framebuffer || !t->framebuffer) && c->msaa4))
        return gl_error(GL_INVALID_OPERATION);
    if (sx0 == sx1 || sy0 == sy1 || dx0 == dx1 || dy0 == dy1 || !gl_sync()) return;

    int sw, sh, dw, dh;
    const u16 *src = texture_target_at(c, t->read_framebuffer, &sw, &sh);
    if (!src) return;
    u16 *dst = texture_target(c, &dw, &dh);
    if (!dst) return;

    int left = CZ_MAX(0, CZ_MIN(dx0, dx1)), right = CZ_MIN(dw, CZ_MAX(dx0, dx1));
    int bottom = CZ_MAX(0, CZ_MIN(dy0, dy1)), top = CZ_MIN(dh, CZ_MAX(dy0, dy1));
    if (c->scissor) {
        left = CZ_MAX(left, c->box[0]);
        bottom = CZ_MAX(bottom, c->box[1]);
        right = CZ_MIN(right, (i64)c->box[0] + c->box[2]);
        top = CZ_MIN(top, (i64)c->box[1] + c->box[3]);
    }
    if (left >= right || bottom >= top) return;

    /* Preserve the original pixel-centre mapping through clipping and
     * mirroring. Widen before subtracting endpoints supplied by the app. */
    double scale_x = ((double)sx1 - sx0) / ((double)dx1 - dx0);
    double scale_y = ((double)sy1 - sy0) / ((double)dy1 - dy0);
    bool src32 = !t->read_framebuffer && c->rgba_default;
    bool dst32 = !t->framebuffer && c->rgba_default;
    bool copy = !(enabled & (enabled-1)) && scale_x == 1 && (filter == GL_NEAREST || scale_y == 1 || scale_y == -1)
                && !src32 && !dst32 && !draw->alpha;
    i64 shift = (i64)sx0 - dx0;
    if (copy) {
        if (shift >= sw || shift <= -dw) return;
        left = CZ_MAX(left, -shift);
        right = CZ_MIN(right, sw - shift);
        if (left >= right) return;
    }
    if (!t->framebuffer) {
        c->solid = false;
        damage_full(c);
    }
    for (int y = bottom; y < top; ++y) {
        if (y != bottom && !(y & 31) && right - left >= 128) cz_yield();
        double sy = sy0 + (y + 0.5 - dy0)*scale_y;
        if (sy < 0 || sy >= sh) continue;
        int from = (sh - 1 - (int)sy)*sw, to = (dh - 1 - y)*dw;
        if (copy) {
            memcpy(dst + to + left, src + from + (left + shift), (right - left)*sizeof(u16));
            continue;
        }
        for (int x = left; x < right; ++x) {
            double sx = sx0 + (x + 0.5 - dx0)*scale_x;
            if (sx < 0 || sx >= sw) continue;
            u8 pixel[4];
            if (filter == GL_LINEAR) blit_linear(src, read, sw, sh, sx, sy, pixel);
            else tex_read_color(src, read->alpha, read->low, from + (int)sx, pixel);
            int i = to + x;
            if (dst32) memcpy((u8 *)dst + 4*i, pixel, 4);
            else if (!t->framebuffer) dst[i] = tex_pack565(pixel);
            else for (unsigned slots = enabled; slots; slots &= slots-1) {
                gl_image_t *im = tex_slot(t, t->framebuffer, __builtin_ctz(slots));
                im->dma[i] = tex_pack565(pixel);
                if (im->alpha) {
                    im->alpha[i] = pixel[3];
                    im->low[i] = tex_pack_low(pixel);
                }
            }
        }
    }
    texture_commit(c);
}
