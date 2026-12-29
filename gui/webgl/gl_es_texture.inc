/* Storage publication is atomic, including all cube faces and mip levels. */
static void es_storage(gl_texture_t *t, int target, int levels, int format, int w, int h, int d)
{
    int max = target == GL_TEXTURE_3D ? 256 : TEX_SIZE;
    if (w < 1 || h < 1 || w > max || h > max || d < 1 || d > 256 || levels < 1 ||
        (target == GL_TEXTURE_CUBE_MAP && w != h)) return gl_error(GL_INVALID_VALUE);
    if (levels > TEX_LEVELS || (1 << (levels - 1)) > CZ_MAX(CZ_MAX(w,h), target == GL_TEXTURE_3D ? d : 1))
        return gl_error(GL_INVALID_OPERATION);
    int fp, base = tex_float_format(format, &fp);
    bool srgb = format == GL_SRGB8 || format == GL_SRGB8_ALPHA8;
    if (srgb) {
        if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) return gl_error(GL_INVALID_ENUM);
        base = format == GL_SRGB8 ? GL_RGB : GL_RGBA;
        fp = 2;
    }
    if (format == GL_R8) base = GL_RED;
    if (format == GL_RG8) base = GL_RG;
    if (!fp && format != GL_R8 && format != GL_RG8 && format != GL_RGBA8 && format != GL_RGB8 && format != GL_RGB565) return gl_error(GL_INVALID_ENUM);
    unsigned id = tex_binding(t, target)[t->active];
    gl_texobj_t *obj = &t->obj[id];
    if (!id || obj->immutable) return gl_error(GL_INVALID_OPERATION);
    if (!gl_sync()) return;
    gl_texobj_t next = {.target=target, .immutable=levels, .sampler=obj->sampler,
                         .base_level=obj->base_level, .max_level=obj->max_level};
    if (target == GL_TEXTURE_CUBE_MAP) {
        next.extra = cz_calloc(5, sizeof(*next.extra));
        if (!next.extra) return gl_error(GL_OUT_OF_MEMORY);
    }
    for (int i = 0; i < levels; ++i) {
        for (int f = 0; f < (next.extra ? 6 : 1); ++f) {
            gl_image_t *im = &tex_face_chain(&next, f)[i];
            *im = (gl_image_t){.w=w, .h=h, .depth=d, .fp=fp, .srgb=srgb,
                               .format=fp || base == GL_RED || base == GL_RG ? base : format == GL_RGBA8 ? GL_RGBA : GL_RGB,
                               .bytes=fp ? fp * tex_float_channels(base) : base == GL_RED ? 1 :
                                      base == GL_RG || format == GL_RGB565 ? 2 : 4, .serial=image_serial + 1};
            /* Reserve one cache identity per slice, including level zero. */
            image_serial += d;
            im->rgba = gl_image_payload((size_t)w*h*d,im->bytes,true);
            if (!im->rgba) {
                tex_reset(&next);
                return gl_error(GL_OUT_OF_MEMORY);
            }
            if (format == GL_RGB8)
                for (int j = 0; j < w*h*d; j++) im->rgba[j*4+3] = 255;
        }
        w = tex_half(w);
        h = tex_half(h);
        if (target == GL_TEXTURE_3D) d = tex_half(d);
    }
    for (int j = 0; j < GL_COLOR_SLOTS; ++j)
        if (t->fb[t->framebuffer].slot[j].tex == id) tex_invalidate(g_ctx);
    tex_reset(obj);
    *obj = next;
}

void glTexStorage2D(int target, int levels, int format, int w, int h)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) return gl_error(GL_INVALID_ENUM);
    es_storage(t, target, levels, format, w, h, 1);
}

void glTexStorage3D(int target, int levels, int format, int w, int h, int depth)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (target != GL_TEXTURE_3D && target != GL_TEXTURE_2D_ARRAY) return gl_error(GL_INVALID_ENUM);
    es_storage(t, target, levels, format, w, h, depth);
}

static void es_volume(int target, int level, int internal, int x, int y, int z, int w, int h, int d,
                      int border, int format, int type, const void *pixels, bool sub)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (target != GL_TEXTURE_3D && target != GL_TEXTURE_2D_ARRAY) return gl_error(GL_INVALID_ENUM);
    if (border || level < 0 || level >= TEX_LEVELS || x < 0 || y < 0 || z < 0 ||
        w < 0 || h < 0 || d < 0) return gl_error(GL_INVALID_VALUE);
    int max = (target == GL_TEXTURE_3D ? 256 : TEX_SIZE) >> level;
    if (!max || w > max || h > max || d > (target == GL_TEXTURE_3D ? max : 256))
        return gl_error(GL_INVALID_VALUE);
    unsigned id = tex_binding(t, target)[t->active];
    gl_texobj_t *obj = &t->obj[id];
    if (!id || (!sub && obj->immutable)) return gl_error(GL_INVALID_OPERATION);
    gl_image_t *im = &obj->image[level];
    if (sub) {
        if (!im->rgba) return gl_error(GL_INVALID_OPERATION);
        if (x > im->w-w || y > im->h-h || z > im->depth-d) return gl_error(GL_INVALID_VALUE);
        if (!w || !h || !d) return;
        if (!pixels) return gl_error(GL_INVALID_VALUE);
        internal = im->format;
    }
    int fp = tex_float_width(type), sized;
    internal = tex_float_format(internal, &sized);
    if ((sub && fp != im->fp) || (sized && sized != fp) ||
        (fp && (internal == GL_RGBA8 || internal == GL_RGB8))) return gl_error(GL_INVALID_OPERATION);
    if (fp && (internal == GL_R8 || internal == GL_RG8)) return gl_error(GL_INVALID_OPERATION);
    if (internal == GL_R8) internal = GL_RED;
    if (internal == GL_RG8) internal = GL_RG;
    if (internal == GL_RGBA8) internal = GL_RGBA;
    if (internal == GL_RGB8) internal = GL_RGB;
    if (internal != GL_RGBA && internal != GL_RGB && internal != GL_RED && internal != GL_RG) return gl_error(GL_INVALID_ENUM);
    int bpp = tex_input_bpp(internal, format, type);
    if (!bpp || !gl_sync()) return;
    size_t stride = tex_stride(t->row_length ? t->row_length : w, bpp, t->unpack);
    if (pixels && w && h && d && !tex_span(pixels, stride, (size_t)t->skip_rows + h*d - 1,
                                            ((size_t)t->skip_pixels + w)*bpp)) return;
    gl_image_t next = {.w=w, .h=h, .depth=d, .format=internal, .fp=fp, .bytes=fp || internal == GL_RED || internal == GL_RG ? bpp : 4};
    if (!sub && w && h && d) {
        next.rgba = gl_image_payload((size_t)w*h*d,next.bytes,true);
        if (!next.rgba) return gl_error(GL_OUT_OF_MEMORY);
    }
    gl_image_t slice = sub ? *im : next;
    for (int i = 0; w && h && i < d; ++i) {
        const u8 *src = pixels ? (const u8 *)pixels + i*h*stride : NULL;
        slice.rgba = (sub ? im->rgba : next.rgba) + (size_t)(i+z)*slice.w*slice.h*slice.bytes;
        if (!tex_upload(t, &slice, x, y, w, h, src, bpp)) {
            tex_free_image(&next);
            return;
        }
    }
    if (!sub) { tex_free_image(im); *im = next; }
    im->serial = image_serial + 1;
    image_serial += im->depth;
}

void glTexImage3D(int target, int level, int internal, int w, int h, int d,
                  int border, int format, int type, const void *pixels)
{
    es_volume(target, level, internal, 0, 0, 0, w, h, d, border, format, type, pixels, false);
}

void glTexSubImage3D(int target, int level, int x, int y, int z, int w, int h, int d,
                     int format, int type, const void *pixels)
{
    es_volume(target, level, 0, x, y, z, w, h, d, 0, format, type, pixels, true);
}

static void texture_sample_volume(cz_gl_ctx_t *c, unsigned unit, bool array,
                                  float x, float y, float z, float lod, float rgba[4])
{
    gl_texture_t *t = &c->texture;
    rgba[0] = rgba[1] = rgba[2] = 0;
    rgba[3] = 1;
    if (unit >= TEX_UNITS || !t->volume_ready[unit] || !isfinite(z)) return;
    unsigned id = (array ? t->array_bound : t->volume_bound)[unit];
    gl_texobj_t *obj = &t->obj[id];
    tex_sample_chain(obj, tex_sampler(t, unit, obj), obj->image, x, y, z, lod, rgba);
}

void glGenSamplers(int n, unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (t) tex_generate(n, names, t->samplers, TEX_COUNT);
}

bool glIsSampler(unsigned name)
{
    gl_texture_t *t = tex_state();
    return t && name && name <= TEX_COUNT && t->samplers[name];
}

void glDeleteSamplers(int n, const unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_names_valid(n, names) || !gl_sync()) return;
    for (int i = 0; i < n; ++i) {
        unsigned id = names[i];
        if (!id || id > TEX_COUNT) continue;
        for (int j = 0; j < TEX_UNITS; ++j)
            if (t->sampler_bound[j] == id) t->sampler_bound[j] = 0;
        t->samplers[id] = false;
        t->sampler[id] = tex_defaults;
    }
}

void glBindSampler(unsigned unit, unsigned name)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (unit >= TEX_UNITS) return gl_error(GL_INVALID_VALUE);
    if (name && !glIsSampler(name)) return gl_error(GL_INVALID_OPERATION);
    if (gl_sync()) t->sampler_bound[unit] = name;
}

void glSamplerParameteri(unsigned name, int pname, int value)
{
    if (!glIsSampler(name)) return gl_error(GL_INVALID_OPERATION);
    tex_parameter(&g_ctx->texture.sampler[name], pname, value);
}

void glSamplerParameterf(unsigned name, int pname, float value)
{
    if (tex_lod_parameter(pname)) {
        if (!glIsSampler(name)) return gl_error(GL_INVALID_OPERATION);
        return tex_set_lod(&g_ctx->texture.sampler[name], pname, value);
    }
    if (!(value >= 0 && value <= 65535)) return gl_error(GL_INVALID_ENUM);
    glSamplerParameteri(name, pname, (int)(value+.5f));
}

void glSamplerParameteriv(unsigned name, int pname, const int *values)
{
    if (!values) return gl_error(GL_INVALID_VALUE);
    glSamplerParameteri(name, pname, *values);
}

void glSamplerParameterfv(unsigned name, int pname, const float *values)
{
    if (!values) return gl_error(GL_INVALID_VALUE);
    glSamplerParameterf(name, pname, *values);
}

static bool es_sampler_query(unsigned name, int pname, int *value)
{
    if (!glIsSampler(name)) { gl_error(GL_INVALID_OPERATION); return false; }
    if (!value) { gl_error(GL_INVALID_VALUE); return false; }
    gl_sampler_t *s = &g_ctx->texture.sampler[name];
    switch (pname) {
    case GL_TEXTURE_MIN_LOD: *value = tex_round_lod(s->min_lod); break;
    case GL_TEXTURE_MAX_LOD: *value = tex_round_lod(s->max_lod); break;
    case GL_TEXTURE_COMPARE_MODE: *value = s->compare_mode; break;
    case GL_TEXTURE_COMPARE_FUNC: *value = s->compare_func; break;
    case GL_TEXTURE_MIN_FILTER: *value = s->min; break;
    case GL_TEXTURE_MAG_FILTER: *value = s->mag; break;
    case GL_TEXTURE_WRAP_S: *value = s->wrap_s; break;
    case GL_TEXTURE_WRAP_T: *value = s->wrap_t; break;
    case GL_TEXTURE_WRAP_R: *value = s->wrap_r; break;
    default: gl_error(GL_INVALID_ENUM); return false;
    }
    return true;
}

void glGetSamplerParameteriv(unsigned name, int pname, int *value)
{
    es_sampler_query(name, pname, value);
}

void glGetSamplerParameterfv(unsigned name, int pname, float *value)
{
    int i;
    if (!value) return gl_error(GL_INVALID_VALUE);
    if (es_sampler_query(name, pname, &i)) {
        gl_sampler_t *s = &g_ctx->texture.sampler[name];
        *value = pname == GL_TEXTURE_MIN_LOD ? s->min_lod : pname == GL_TEXTURE_MAX_LOD ? s->max_lod : (float)i;
    }
}

void glReadBuffer(int mode)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    unsigned id = t->read_framebuffer;
    if (mode != GL_NONE && (id ? mode < GL_COLOR_ATTACHMENT0 || mode > GL_COLOR_ATTACHMENT3 :
                                  mode != GL_BACK)) return gl_error(GL_INVALID_OPERATION);
    if (gl_sync()) t->fb[id].read = mode == GL_NONE ? -1 : id ? mode-GL_COLOR_ATTACHMENT0 : 0;
}

void glDrawBuffers(int count, const int *buffers)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (count < 0 || count > GL_COLOR_SLOTS || (count && !buffers)) return gl_error(GL_INVALID_VALUE);
    if (!t->framebuffer && count != 1) return gl_error(GL_INVALID_OPERATION);
    unsigned mask = 0;
    for (int i = 0; i < count; ++i) {
        if (buffers[i] == GL_NONE) continue;
        if (buffers[i] != (t->framebuffer ? GL_COLOR_ATTACHMENT0+i : GL_BACK))
            return gl_error(GL_INVALID_OPERATION);
        mask |= 1u << i;
    }
    if (gl_sync()) t->fb[t->framebuffer].draw_xor = mask ^ 1u;
}
