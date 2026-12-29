/* OES_texture_float and OES_texture_half_float. Preserve the incoming
 * component layout, including compact luminance/alpha and binary16 data.
 * Internal storage is charged to the context like every other texture. */
static int tex_float_width(int type)
{
    return type == GL_FLOAT ? 4 : (type == GL_HALF_FLOAT || type == GL_HALF_FLOAT_OES) ? 2 : 0;
}

static int tex_float_channels(int format)
{
    switch (format) {
    case GL_RED: case GL_ALPHA: case GL_LUMINANCE: return 1;
    case GL_RG: case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: return 3;
    case GL_RGBA: return 4;
    default: return 0;
    }
}

static int tex_float_format(int internal, int *fp)
{
    switch (internal) {
    case GL_R16F:    *fp = 2; return GL_RED;
    case GL_R32F:    *fp = 4; return GL_RED;
    case GL_RG16F:   *fp = 2; return GL_RG;
    case GL_RG32F:   *fp = 4; return GL_RG;
    case GL_RGB16F:  *fp = 2; return GL_RGB;
    case GL_RGBA16F: *fp = 2; return GL_RGBA;
    case GL_RGB32F:  *fp = 4; return GL_RGB;
    case GL_RGBA32F: *fp = 4; return GL_RGBA;
    default: *fp = 0; return internal;
    }
}

static void tex_float_load(const gl_image_t *im, int i, float v[4])
{
    if (im->fp_packed) {
        for (int k = 0; k < 4; ++k) v[k] = im->rgba[4*i+k] / 255.0f;
        return;
    }
    const u8 *src = im->rgba + (size_t)i * im->bytes;
    if (im->fp == 4) memcpy(v, src, im->bytes);
    else {
        for (int j = 0; j < im->bytes / 2; ++j) {
            _Float16 h;
            memcpy(&h, src + 2*j, 2);
            v[j] = h;
        }
    }
    if (im->format == GL_ALPHA) {
        v[3] = v[0];
        v[0] = v[1] = v[2] = 0;
    } else if (im->format == GL_LUMINANCE || im->format == GL_LUMINANCE_ALPHA) {
        v[3] = im->format == GL_LUMINANCE_ALPHA ? v[1] : 1;
        v[1] = v[2] = v[0];
    } else if (im->format == GL_RED || im->format == GL_RG) {
        if (im->format == GL_RED) v[1] = 0;
        v[2] = 0;
        v[3] = 1;
    } else if (im->format == GL_RGB) v[3] = 1;
}

static void tex_float_store(gl_image_t *im, int i, float v[4])
{
    u8 *dst = im->rgba + (size_t)i * im->bytes;
    if (im->format == GL_ALPHA) v[0] = v[3];
    if (im->format == GL_LUMINANCE_ALPHA) v[1] = v[3];
    if (im->fp == 4) memcpy(dst, v, im->bytes);
    else {
        for (int j = 0; j < im->bytes / 2; ++j) {
            _Float16 h = (_Float16)v[j];
            memcpy(dst + 2*j, &h, 2);
        }
    }
}

#ifndef CZ_USER_LIB
/* The linked TMU path reads RGBA8. Keep the original allocation and logical
 * stride. Compact forwards and restore backwards so unread pixels survive
 * overlap. A failed conversion restores just the converted prefix. */
static void tex_float_restore(gl_image_t *im, int n)
{
    while (n) {
        float v[4];
        --n;
        if ((n & 8191) == 8191) cz_yield();
        tex_float_load(im, n, v);
        tex_float_store(im, n, v);
    }
    im->fp_packed = false;
}

static const u8 *tex_native_pixels(gl_image_t *im)
{
    if (!im->fp) return im->bytes == 4 ? im->rgba : NULL;
    if (im->fp_packed) return im->rgba;
    if (im->fp_rejected || !im->rgba || im->bytes < 4 || im->depth > 1 || im->dma)
        return NULL;
    for (int i = 0; i < im->w * im->h; ++i) {
        if (i && !(i & 8191)) cz_yield();
        float v[4];
        u8 pixel[4];
        tex_float_load(im, i, v);
        for (int k = 0; k < 4; ++k) {
            /* Reject negative zero, infinities and NaNs before casting. */
            u32 bits;
            memcpy(&bits, &v[k], sizeof(bits));
            if (bits <= 0x3f800000u) {
                pixel[k] = (u8)(v[k] * 255.0f + 0.5f);
                float roundtrip = pixel[k] / 255.0f;
                u32 decoded;
                memcpy(&decoded, &roundtrip, sizeof(decoded));
                if (decoded == bits) continue;
            }
            im->fp_packed = true;
            tex_float_restore(im, i);
            im->fp_rejected = true;
            return NULL;
        }
        memcpy(im->rgba + 4*i, pixel, 4);
    }
    im->fp_packed = true;
    return im->rgba;
}
#endif
