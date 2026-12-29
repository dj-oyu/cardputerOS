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
