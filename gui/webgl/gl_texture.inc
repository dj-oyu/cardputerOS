/* Texture storage and V3D color attachments. Included once by gl_frontend.c. */
static void tex_invalidate(cz_gl_ctx_t *c);
static gl_image_t *tex_attachment(gl_texture_t *t);
static bool tex_draw_attached(gl_texture_t *t, const gl_image_t *im)
{
    if (!t->framebuffer) return false;
    for (int j = 0; j < GL_COLOR_SLOTS; ++j)
        if (tex_slot(t, t->framebuffer, j) == im) return true;
    return false;
}

static gl_texture_t *tex_state(void)
{
    if (!g_ctx) return NULL;
    if (gl_inside()) {
        gl_error(GL_INVALID_OPERATION);
        return NULL;
    }
    return &g_ctx->texture;
}

static void tex_free_image(gl_image_t *im)
{
    if (im->rgba) cz_free(im->rgba);
    if (im->alpha) cz_free(im->alpha);
    if (im->dma) cz_dma_free(im->dma);
    *im = (gl_image_t){0};
}

static const gl_sampler_t tex_defaults = {
    GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT, GL_REPEAT, GL_REPEAT,
    -1000.f, 1000.f, GL_NONE, GL_LEQUAL
};

static int tex_last(const gl_texobj_t *obj)
{
    return CZ_MIN(obj->max_level, obj->immutable ? obj->immutable - 1 : TEX_LEVELS - 1);
}

static void tex_reset(gl_texobj_t *obj)
{
    for (int i = 0; i < TEX_LEVELS; i++) tex_free_image(&obj->image[i]);
    if (obj->extra) {
        for (int f = 0; f < 5; ++f)
            for (int i = 0; i < TEX_LEVELS; ++i) tex_free_image(&obj->extra[f][i]);
        cz_free(obj->extra);
        obj->extra = NULL;
    }
    obj->sampler = tex_defaults;
    obj->base_level = 0;
    obj->max_level = 1000;
    obj->target = obj->immutable = 0;
}

static void texture_init(cz_gl_ctx_t *c)
{
    gl_texture_t *t = &c->texture;
    t->uv[3] = 1.0f;
    t->pack = t->unpack = 4;
    t->env = GL_MODULATE;
    for (int i = 1; i <= TEX_COUNT; ++i)
        t->sampler[i] = tex_defaults;
    for (int i = 0; i <= TEX_COUNT; i++) tex_reset(&t->obj[i]);
}

static void texture_destroy(cz_gl_ctx_t *c)
{
    for (int i = 0; i <= TEX_COUNT; i++) tex_reset(&c->texture.obj[i]);
    for (int i = 1; i <= RBO_COUNT; i++) tex_free_image(&c->texture.rb[i]);
}

static bool texture_get(int pname, int *out)
{
    gl_texture_t *t = &g_ctx->texture;
    switch (pname) {
    case GL_TEXTURE_BINDING_3D: *out = t->volume_bound[t->active]; break;
    case GL_TEXTURE_BINDING_2D_ARRAY: *out = t->array_bound[t->active]; break;
    case GL_MAX_3D_TEXTURE_SIZE: *out = 256; break;
    case GL_MAX_ARRAY_TEXTURE_LAYERS: *out = 256; break;
    case GL_SAMPLER_BINDING: *out = t->sampler_bound[t->active]; break;
    case GL_MAX_COLOR_ATTACHMENTS:
    case GL_MAX_DRAW_BUFFERS: *out = GL_COLOR_SLOTS; break;
    case GL_DRAW_BUFFER0: case GL_DRAW_BUFFER1: case GL_DRAW_BUFFER2: case GL_DRAW_BUFFER3: {
        int i = pname - GL_DRAW_BUFFER0;
        *out = !((t->fb[t->framebuffer].draw_xor ^ 1u) & (1u << i)) ? GL_NONE :
               t->framebuffer ? GL_COLOR_ATTACHMENT0+i : GL_BACK;
        break;
    }
    case GL_READ_BUFFER: {
        int i = t->fb[t->read_framebuffer].read;
        *out = i < 0 ? GL_NONE : t->read_framebuffer ? GL_COLOR_ATTACHMENT0+i : GL_BACK;
        break;
    }
    case GL_ALPHA_BITS: {
        int format = t->framebuffer ? tex_attachment(t)->format : g_ctx->rgba_default ? GL_RGBA8 : GL_RGB565;
        *out = format == GL_RGBA || format == GL_RGBA8 ? 8 : 0;
        break;
    }
    case GL_TEXTURE_BINDING_CUBE_MAP: *out = (int)t->cube_bound[t->active]; break;
    case GL_MAX_CUBE_MAP_TEXTURE_SIZE:
    case GL_MAX_TEXTURE_SIZE: *out = TEX_SIZE; break;
    case GL_MAX_RENDERBUFFER_SIZE: *out = GL_TARGET_SIZE; break;
    case GL_MAX_TEXTURE_UNITS:
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:
    case GL_MAX_TEXTURE_IMAGE_UNITS: *out = TEX_UNITS; break;
    case GL_ACTIVE_TEXTURE: *out = GL_TEXTURE0 + t->active; break;
    case GL_TEXTURE_BINDING_2D: *out = (int)t->bound[t->active]; break;
    case GL_READ_FRAMEBUFFER_BINDING: *out = (int)t->read_framebuffer; break;
    case GL_FRAMEBUFFER_BINDING: *out = (int)t->framebuffer; break;
    case GL_RENDERBUFFER_BINDING: *out = (int)t->renderbuffer; break;
    case GL_PACK_ALIGNMENT: *out = t->pack; break;
    case GL_UNPACK_ROW_LENGTH: *out = t->row_length; break;
    case GL_UNPACK_SKIP_ROWS: *out = t->skip_rows; break;
    case GL_UNPACK_SKIP_PIXELS: *out = t->skip_pixels; break;
    case GL_UNPACK_ALIGNMENT: *out = t->unpack; break;
    default: return false;
    }
    return true;
}

void glPixelStorei(int pname, int value)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (pname == GL_UNPACK_ROW_LENGTH || pname == GL_UNPACK_SKIP_ROWS || pname == GL_UNPACK_SKIP_PIXELS) {
        if (value < 0) gl_error(GL_INVALID_VALUE);
        else if (pname == GL_UNPACK_ROW_LENGTH) t->row_length = value;
        else if (pname == GL_UNPACK_SKIP_ROWS) t->skip_rows = value;
        else t->skip_pixels = value;
    } else if (pname != GL_PACK_ALIGNMENT && pname != GL_UNPACK_ALIGNMENT)
        gl_error(GL_INVALID_ENUM);
    else if (value != 1 && value != 2 && value != 4 && value != 8)
        gl_error(GL_INVALID_VALUE);
    else if (pname == GL_PACK_ALIGNMENT) t->pack = value;
    else t->unpack = value;
}

static bool tex_names_valid(int n, const unsigned *names)
{
    if (n < 0 || (n && !names)) {
        gl_error(GL_INVALID_VALUE);
        return false;
    }
    return n > 0;
}

static void tex_generate(int n, unsigned *names, bool *used, int limit)
{
    if (!tex_names_valid(n, names)) return;
    int count = 0;
    for (int i = 1; i <= limit; i++) count += !used[i];
    if (n > count || !gl_objects_available(n)) {
        gl_error(GL_OUT_OF_MEMORY);
        return;
    }
    for (int i = 1; n && i <= limit; i++) {
        if (used[i]) continue;
        used[i] = true;
        *names++ = (unsigned)i;
        n--;
    }
}

void glGenTextures(int n, unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (t) tex_generate(n, names, t->textures, TEX_COUNT);
}

void glGenRenderbuffers(int n, unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (t) tex_generate(n, names, t->rbos, RBO_COUNT);
}

void glGenFramebuffers(int n, unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (t) tex_generate(n, names, t->fbos, FBO_COUNT);
}

void glActiveTexture(int unit)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (unit < GL_TEXTURE0 || unit >= GL_TEXTURE0 + TEX_UNITS) gl_error(GL_INVALID_ENUM);
    else if (t->active != unit - GL_TEXTURE0 && gl_sync()) t->active = unit - GL_TEXTURE0;
}

static unsigned *tex_binding(gl_texture_t *t, int target)
{
    switch (target) {
    case GL_TEXTURE_2D: return t->bound;
    case GL_TEXTURE_CUBE_MAP: return t->cube_bound;
    case GL_TEXTURE_3D: return t->volume_bound;
    case GL_TEXTURE_2D_ARRAY: return t->array_bound;
    default: return NULL;
    }
}

void glBindTexture(int target, unsigned name)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    bool cube = target == GL_TEXTURE_CUBE_MAP;
    unsigned *bound = tex_binding(t, target);
    if (!bound) gl_error(GL_INVALID_ENUM);
    else if (name > TEX_COUNT) gl_error(GL_INVALID_VALUE);
    else if (name && t->texture_live[name] && t->obj[name].target != target) gl_error(GL_INVALID_OPERATION);
    else if (name && !t->textures[name] && !gl_objects_available(1)) gl_error(GL_OUT_OF_MEMORY);
    else if (name != bound[t->active] && gl_sync()) {
        if (name) {
            gl_texobj_t *obj = &t->obj[name];
            if (cube && !obj->extra) {
                obj->extra = cz_calloc(5, sizeof(*obj->extra));
                if (!obj->extra) return gl_error(GL_OUT_OF_MEMORY);
            }
            obj->target = target;
            t->cube[name] = cube;
            t->texture_live[name] = t->textures[name] = true;
        }
        bound[t->active] = name;
    }
}

void glDeleteTextures(int n, const unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_names_valid(n, names) || !gl_sync()) return;
    for (int i = 0; i < n; i++) {
        unsigned id = names[i];
        if (!id || id > TEX_COUNT || !t->textures[id]) continue;
        for (int j = 0; j < TEX_UNITS; j++) {
            if (t->bound[j] == id) t->bound[j] = 0;
            if (t->volume_bound[j] == id) t->volume_bound[j] = 0;
            if (t->array_bound[j] == id) t->array_bound[j] = 0;
            if (t->cube_bound[j] == id) t->cube_bound[j] = 0;
        }
        t->cube[id] = false;
        for (unsigned j = 1; j <= FBO_COUNT; j++)
            for (int k = 0; k < GL_COLOR_SLOTS; ++k) if (t->fb[j].slot[k].tex == id) {
                if (t->framebuffer == j) tex_invalidate(g_ctx);
                t->fb[j].slot[k] = (gl_attachment_t){0};
            }
        tex_reset(&t->obj[id]);
        t->texture_live[id] = t->textures[id] = false;
    }
}

void glTexCoord4f(float s, float t, float r, float q)
{
    if (!g_ctx) return;
    float *uv = g_ctx->texture.uv;
    uv[0] = s;
    uv[1] = t;
    uv[2] = r;
    uv[3] = q;
}

void glTexCoord2f(float s, float t) { glTexCoord4f(s, t, 0, 1); }

void glTexCoord2fv(const float *v)
{
    if (v) glTexCoord2f(v[0], v[1]);
    else if (g_ctx) gl_error(GL_INVALID_VALUE);
}

void glTexEnvi(int target, int pname, int value)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (target != GL_TEXTURE_ENV || pname != GL_TEXTURE_ENV_MODE ||
        (value != GL_MODULATE && value != GL_REPLACE))
        gl_error(GL_INVALID_ENUM);
    else if (t->env != value && gl_sync()) t->env = value;
}

static bool tex_lod_parameter(int pname)
{
    return pname == GL_TEXTURE_MIN_LOD || pname == GL_TEXTURE_MAX_LOD;
}

static void tex_set_lod(gl_sampler_t *s, int pname, float value)
{
    if (!isfinite(value)) return gl_error(GL_INVALID_VALUE);
    if (!gl_sync()) return;
    if (pname == GL_TEXTURE_MIN_LOD) s->min_lod = value;
    else s->max_lod = value;
}

static int tex_round_lod(float v)
{
    return v >= 2147483648.f ? 2147483647 : v <= -2147483648.f ? -2147483647-1 :
           (int)(v + (v < 0 ? -.5f : .5f));
}

static void tex_parameter(gl_sampler_t *obj, int pname, int value)
{
    if (tex_lod_parameter(pname)) return tex_set_lod(obj, pname, value);
    int *param = NULL;
    switch (pname) {
    case GL_TEXTURE_COMPARE_MODE:
        if (value != GL_NONE && value != GL_COMPARE_REF_TO_TEXTURE) return gl_error(GL_INVALID_ENUM);
        param = &obj->compare_mode;
        break;
    case GL_TEXTURE_COMPARE_FUNC:
        if (value < GL_NEVER || value > GL_ALWAYS) return gl_error(GL_INVALID_ENUM);
        param = &obj->compare_func;
        break;
    case GL_TEXTURE_WRAP_S:
    case GL_TEXTURE_WRAP_R:
    case GL_TEXTURE_WRAP_T:
        if (value != GL_REPEAT && value != GL_MIRRORED_REPEAT && value != GL_CLAMP_TO_EDGE)
            gl_error(GL_INVALID_ENUM);
        else param = pname == GL_TEXTURE_WRAP_S ? &obj->wrap_s : pname == GL_TEXTURE_WRAP_R ? &obj->wrap_r : &obj->wrap_t;
        break;
    case GL_TEXTURE_MIN_FILTER:
        if (value != GL_NEAREST && value != GL_LINEAR &&
            (value < GL_NEAREST_MIPMAP_NEAREST || value > GL_LINEAR_MIPMAP_LINEAR))
            gl_error(GL_INVALID_ENUM);
        else param = &obj->min;
        break;
    case GL_TEXTURE_MAG_FILTER:
        if (value != GL_NEAREST && value != GL_LINEAR) gl_error(GL_INVALID_ENUM);
        else param = &obj->mag;
        break;
    default: gl_error(GL_INVALID_ENUM); break;
    }
    if (param && *param != value && gl_sync()) *param = value;
}

void glTexParameteri(int target, int pname, int value)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    unsigned *bound = tex_binding(t, target);
    if (!bound) return gl_error(GL_INVALID_ENUM);
    if (target != GL_TEXTURE_2D && !bound[t->active]) return gl_error(GL_INVALID_OPERATION);
    gl_texobj_t *obj = &t->obj[bound[t->active]];
    if (pname == GL_TEXTURE_BASE_LEVEL || pname == GL_TEXTURE_MAX_LEVEL) {
        if (value < 0) return gl_error(GL_INVALID_VALUE);
        if (!gl_sync()) return;
        if (pname == GL_TEXTURE_BASE_LEVEL) obj->base_level = value;
        else obj->max_level = value;
    } else tex_parameter(&obj->sampler, pname, value);
}

static int tex_bpp(int format, int type)
{
    if (type == GL_UNSIGNED_BYTE && (format == GL_RGB || format == GL_RGBA))
        return format == GL_RGB ? 3 : 4;
    if (type == GL_UNSIGNED_SHORT_5_6_5 && format == GL_RGB) return 2;
    gl_error(type == GL_UNSIGNED_SHORT_5_6_5 && format == GL_RGBA ?
             GL_INVALID_OPERATION : GL_INVALID_ENUM);
    return 0;
}

static size_t tex_stride(int w, int bpp, int alignment)
{
    size_t mask = (size_t)alignment - 1;
    return ((size_t)w * bpp + mask) & ~mask;
}

static void tex_unpack565(u8 *dst, u16 rgb)
{
    unsigned r = rgb >> 11, g = (rgb >> 5) & 63, b = rgb & 31;
    dst[0] = (u8)((r << 3) | (r >> 2));
    dst[1] = (u8)((g << 2) | (g >> 4));
    dst[2] = (u8)((b << 3) | (b >> 2));
    dst[3] = 255;
}

static u16 tex_pack565(const u8 *src)
{
    return (u16)(((src[0] & 248) << 8) | ((src[1] & 252) << 3) | (src[2] >> 3));
}

/* The native caller owns the pointer. Reject transfer spans larger than
 * physical memory and address wrap before constructing a row pointer. */
static bool tex_span(const void *pixels, size_t stride, size_t rows, size_t end)
{
    const size_t limit = 512u * 1024 * 1024;
    if (end > limit || (rows && stride > (limit - end) / rows) ||
        (uintptr_t)pixels > ~(uintptr_t)0 - (rows * stride + end)) {
        gl_error(GL_INVALID_VALUE);
        return false;
    }
    return true;
}

static void tex_load(const gl_image_t *im, int i, u8 pixel[4])
{
    const u8 *src = im->rgba + im->bytes * i;
    if (im->format == GL_RED || im->format == GL_RG) {
        pixel[0] = src[0];
        pixel[1] = im->format == GL_RG ? src[1] : 0;
        pixel[2] = 0;
        pixel[3] = 255;
    } else if (im->bytes == 4) memcpy(pixel, src, 4);
    else if (im->bytes == 2) {
        u16 packed;
        memcpy(&packed, src, 2);
        tex_unpack565(pixel, packed);
    } else {
        pixel[0] = pixel[1] = pixel[2] = 0;
        pixel[3] = *src;
    }
}

static void tex_store(gl_image_t *im, int i, const u8 pixel[4])
{
    u8 *dst = im->rgba + im->bytes * i;
    if (im->format == GL_RED || im->format == GL_RG) memcpy(dst, pixel, im->bytes);
    else if (im->bytes == 4) memcpy(dst, pixel, 4);
    else if (im->bytes == 2) {
        u16 packed = tex_pack565(pixel);
        memcpy(dst, &packed, 2);
    } else *dst = pixel[3];
}

/* Keep an existing render-target surface coherent on partial updates. */
static void tex_write(gl_image_t *im, int x, int y, const u8 pixel[4])
{
    tex_store(im, y * im->w + x, pixel);
    if (im->dma) {
        int index = (im->h - 1 - y) * im->w + x;
        im->dma[index] = tex_pack565(pixel);
        if (im->alpha) {
            im->alpha[index] = pixel[3];
            im->low[index] = tex_pack_low(pixel);
        }
    }
}

/* A second subimage before a draw must retain the first edit's base
 * revision. Replacement images and attachment writes break the chain. */
static void tex_changed(gl_texture_t *t, gl_image_t *im, int x, int y, int w, int h)
{
    gl_texobj_t *obj = &t->obj[t->bound[t->active]];
    if (im == &obj->image[0]) {
        cz_v3d_dirty_t *d = &obj->dirty;
        if (!d->base) {
            *d = (cz_v3d_dirty_t){im->serial, x, y, x+w, y+h};
        } else {
            d->x0 = CZ_MIN(d->x0, x);
            d->y0 = CZ_MIN(d->y0, y);
            d->x1 = CZ_MAX(d->x1, x+w);
            d->y1 = CZ_MAX(d->y1, y+h);
        }
    }
    im->serial = ++image_serial;
}

/* Decode once, before filtering, so native and scalar sampling and mip
 * generation share the same linear data. Alpha never uses the sRGB curve. */
static const _Float16 *tex_srgb_table(void)
{
    static _Float16 table[256];
    if (!table[255]) {
        for (int i = 0; i <= 255; ++i) {
            float x = i / 255.f;
            table[i] = (_Float16)(i <= 10 ? x / 12.92f : powf((x + .055f) / 1.055f, 2.4f));
        }
    }
    return table;
}

static bool tex_upload(gl_texture_t *t, gl_image_t *im, int x, int y, int w, int h,
                       const u8 *pixels, int bpp)
{
    size_t stride = tex_stride(t->row_length ? t->row_length : w, bpp, t->unpack);
    if (pixels) {
        if (!tex_span(pixels, stride, (size_t)t->skip_rows + h - 1,
                      ((size_t)t->skip_pixels + w) * bpp)) return false;
        pixels += stride * t->skip_rows + (size_t)t->skip_pixels * bpp;
    }
    for (int j = 0; j < h; j++) {
        if (j && j % 32 == 0 && w >= 128) cz_yield();
        int first = (y + j) * im->w + x;
        const u8 *src = pixels ? pixels + stride * j : NULL;
        if (im->srgb) {
            if (src) {
                const _Float16 *decode = tex_srgb_table();
                for (int i = 0; i < w; ++i, src += bpp) {
                    _Float16 color[4] = { decode[src[0]], decode[src[1]], decode[src[2]],
                                         bpp == 4 ? (_Float16)(src[3] / 255.f) : 1 };
                    memcpy(im->rgba + (first + i) * im->bytes, color, im->bytes);
                }
            }
            continue;
        }
        if (!im->dma && im->bytes == bpp && (bpp != 4 || im->format != GL_RGB)) {
            /* New images are zeroed by calloc. No staging, even for padded atlases. */
            if (src) memcpy(im->rgba + first * bpp, src, (size_t)w * bpp);
            continue;
        }
        for (int i = 0; i < w; i++) {
            u8 pixel[4] = {0};
            if (src && bpp == 2 && im->format != GL_RG) {
                u16 packed;
                memcpy(&packed, src + 2 * i, 2);
                tex_unpack565(pixel, packed);
            } else if (src) memcpy(pixel, src + bpp * i, bpp);
            if (im->format == GL_RGB || im->format == GL_RG || im->format == GL_RED ||
                (src && bpp == 3)) pixel[3] = 255;
            tex_write(im, x + i, y + j, pixel);
        }
    }
    tex_changed(t, im, x, y, w, h);
    return true;
}

#include "gl_float.inc"

static int tex_input_bpp(int storage, int format, int type)
{
    int fp = tex_float_width(type);
    if (fp) {
        if (storage != format || !tex_float_channels(format)) {
            gl_error(GL_INVALID_OPERATION);
            return 0;
        }
        return fp * tex_float_channels(format);
    }
    if (storage == GL_RED || storage == GL_RG || format == GL_RED || format == GL_RG) {
        if (storage == format && type == GL_UNSIGNED_BYTE) return format == GL_RG ? 2 : 1;
        gl_error(GL_INVALID_OPERATION);
        return 0;
    }
    if (storage == GL_ALPHA || format == GL_ALPHA) {
        if (storage == format && type == GL_UNSIGNED_BYTE) return 1;
        gl_error(GL_INVALID_OPERATION);
        return 0;
    }
    return tex_bpp(format, type);
}

static bool tex_cube_face(int target)
{
    return target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
}

static gl_image_t *tex_face_chain(gl_texobj_t *obj, int face)
{
    return face ? obj->extra[face-1] : obj->image;
}

static gl_image_t *texture_cube_image(gl_texture_t *t, unsigned unit, int face, int level)
{
    if (unit >= TEX_UNITS || !t->cube_bound[unit] || (unsigned)face >= 6 ||
        (unsigned)level >= TEX_LEVELS) return NULL;
    return &tex_face_chain(&t->obj[t->cube_bound[unit]], face)[level];
}

static gl_image_t *tex_image_target(gl_texture_t *t, int target, int level)
{
    if (target == GL_TEXTURE_2D) return &t->obj[t->bound[t->active]].image[level];
    return texture_cube_image(t, t->active, target - GL_TEXTURE_CUBE_MAP_POSITIVE_X, level);
}

static bool tex_dimensions(gl_texture_t *t, int target, int level, int w, int h)
{
    if (target != GL_TEXTURE_2D && !tex_cube_face(target)) gl_error(GL_INVALID_ENUM);
    else if (tex_cube_face(target) && !t->cube_bound[t->active]) gl_error(GL_INVALID_OPERATION);
    else if (level < 0 || level >= TEX_LEVELS || w < 0 || h < 0 ||
             w > (TEX_SIZE >> level) || h > (TEX_SIZE >> level)) gl_error(GL_INVALID_VALUE);
    else return true;
    return false;
}

void glTexImage2D(int target, int level, int internalformat, int w, int h,
                  int border, int format, int type, const void *pixels)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_dimensions(t, target, level, w, h)) return;
    if (t->obj[(tex_cube_face(target) ? t->cube_bound : t->bound)[t->active]].immutable)
        return gl_error(GL_INVALID_OPERATION);
    bool srgb = internalformat == GL_SRGB8 || internalformat == GL_SRGB8_ALPHA8;
    if (srgb) {
        internalformat = internalformat == GL_SRGB8 ? GL_RGB : GL_RGBA;
        if (format != internalformat || type != GL_UNSIGNED_BYTE) return gl_error(GL_INVALID_OPERATION);
    }
    if (internalformat == 3) internalformat = GL_RGB;
    if (internalformat == 4) internalformat = GL_RGBA;
    int fp = tex_float_width(type), sized;
    internalformat = tex_float_format(internalformat, &sized);
    if ((sized && sized != fp) || (fp && (internalformat == GL_RGB8 || internalformat == GL_RGBA8)))
        return gl_error(GL_INVALID_OPERATION);
    if (fp && (internalformat == GL_R8 || internalformat == GL_RG8)) return gl_error(GL_INVALID_OPERATION);
    if (internalformat == GL_R8) internalformat = GL_RED;
    if (internalformat == GL_RG8) internalformat = GL_RG;
    if (internalformat == GL_RGBA8) internalformat = GL_RGBA;
    if (internalformat == GL_RGB8) internalformat = GL_RGB;
    if (border || (tex_cube_face(target) && w != h) ||
        (internalformat != GL_RGB && internalformat != GL_RGBA && internalformat != GL_ALPHA &&
         internalformat != GL_RED && internalformat != GL_RG &&
         !(fp && (internalformat == GL_LUMINANCE || internalformat == GL_LUMINANCE_ALPHA)))) {
        gl_error(GL_INVALID_VALUE);
        return;
    }
    int bpp = tex_input_bpp(internalformat, format, type);
    if (!bpp || !gl_sync()) return;
    gl_image_t next = { .w = w, .h = h, .format = internalformat, .srgb = srgb,
                        .fp = srgb ? 2 : fp, .bytes = srgb ? 2*bpp : fp || internalformat == GL_RED || internalformat == GL_RG ?
                                 bpp : internalformat == GL_ALPHA ? 1 :
                                 internalformat == GL_RGB && bpp == 2 ? 2 : 4 };
    if (w && h) {
        next.rgba = gl_image_payload((size_t)w*h,next.bytes,true);
        if (!next.rgba) { gl_error(GL_OUT_OF_MEMORY); return; }
        if (!tex_upload(t, &next, 0, 0, w, h, pixels, bpp)) {
            tex_free_image(&next);
            return;
        }
    }
    gl_image_t *im = tex_image_target(t, target, level);
    if (tex_draw_attached(t, im)) tex_invalidate(g_ctx);
    if (target == GL_TEXTURE_2D && !level) t->obj[t->bound[t->active]].dirty.base = 0;
    tex_free_image(im);
    *im = next;
}

void glTexSubImage2D(int target, int level, int x, int y, int w, int h,
                     int format, int type, const void *pixels)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_dimensions(t, target, level, w, h)) return;
    gl_image_t *im = tex_image_target(t, target, level);
    if (im->srgb ? type != GL_UNSIGNED_BYTE || format != im->format : im->fp != tex_float_width(type))
        return gl_error(GL_INVALID_OPERATION);
    int bpp = tex_input_bpp(im->format, format, type);
    if (!bpp) return;
    if (!im->format) gl_error(GL_INVALID_OPERATION);
    else if (x < 0 || y < 0 || x > im->w - w || y > im->h - h || (!pixels && w && h))
        gl_error(GL_INVALID_VALUE);
    else if (w && h && gl_sync()) {
        if (tex_draw_attached(t, im)) tex_invalidate(g_ctx);
#ifndef CZ_USER_LIB
        if (im->fp_packed) tex_float_restore(im, im->w * im->h);
        im->fp_rejected = false;
#endif
        tex_upload(t, im, x, y, w, h, pixels, bpp);
    }
}

static int tex_half(int size) { return size > 1 ? size / 2 : 1; }

static bool tex_cube_complete(gl_texobj_t *obj, bool mipmaps)
{
    int base = obj->base_level;
    if (!obj->extra || base > tex_last(obj) || !obj->image[base].rgba) return false;
    int size = obj->image[base].w, format = obj->image[base].format;
    for (int i = base; i <= tex_last(obj); ++i) {
        for (int f = 0; f < 6; ++f) {
            gl_image_t *im = &tex_face_chain(obj, f)[i];
            if (!im->rgba || im->w != size || im->h != size || im->format != format ||
                im->srgb != obj->image[base].srgb || im->fp != obj->image[base].fp) return false;
        }
        if (!mipmaps || size == 1 || i == tex_last(obj)) return true;
        size = tex_half(size);
    }
    return false;
}

static bool tex_build_levels(gl_image_t *prev, gl_image_t *chain, int target, int limit)
{
    bool volume = target == GL_TEXTURE_3D;
    for (int i = 1; i < limit && (prev->w > 1 || prev->h > 1 || (volume && prev->depth > 1)); i++) {
        gl_image_t *im = &chain[i];
        im->format = prev->format;
        im->w = tex_half(prev->w);
        im->h = tex_half(prev->h);
        im->bytes = prev->bytes;
        im->fp = prev->fp;
        im->srgb = prev->srgb;
        im->serial = ++image_serial;
        int slices = CZ_MAX(prev->depth, 1);
        im->depth = volume ? tex_half(slices) : slices;
        im->rgba = gl_image_payload((size_t)im->w*im->h*im->depth,im->bytes,false);
        if (!im->rgba) return false;
        /* Partition the full previous level, including odd trailing texels.
         * Array layers never mix, while a volume halves in all three axes. */
        for (int z = 0; z < im->depth; z++) {
            int z0 = z * slices / im->depth, z1 = (z + 1) * slices / im->depth;
            if (z && !(z % 8)) cz_yield();
            for (int y = 0; y < im->h; y++) {
                if (y && y % 16 == 0 && im->w >= 64) cz_yield();
                int y0 = y * prev->h / im->h, y1 = (y + 1) * prev->h / im->h;
                for (int x = 0; x < im->w; x++) {
                    int x0 = x * prev->w / im->w, x1 = (x + 1) * prev->w / im->w;
                    int sum[4] = {0}, n = (x1 - x0) * (y1 - y0) * (z1 - z0);
                    if (im->fp) {
                        float avg[4] = {0};
                        for (int layer = z0; layer < z1; ++layer)
                            for (int v = y0; v < y1; ++v)
                                for (int u = x0; u < x1; ++u) {
                                    float sample[4];
                                    tex_float_load(prev, (layer * prev->h + v) * prev->w + u, sample);
                                    for (int k = 0; k < 4; ++k) avg[k] += sample[k] / n;
                                }
                        tex_float_store(im, (z * im->h + y) * im->w + x, avg);
                        continue;
                    }
                    for (int layer = z0; layer < z1; ++layer) {
                        for (int v = y0; v < y1; v++)
                            for (int u = x0; u < x1; u++) {
                                u8 src[4];
                                tex_load(prev, (layer * prev->h + v) * prev->w + u, src);
                                for (int k = 0; k < 4; k++) sum[k] += src[k];
                            }
                    }
                    u8 dst[4];
                    for (int k = 0; k < 4; k++) dst[k] = (u8)((sum[k] + n / 2) / n);
                    tex_store(im, (z * im->h + y) * im->w + x, dst);
                }
            }
        }
        prev = im;
    }
    return true;
}

void glGenerateMipmap(int target)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    bool cube = target == GL_TEXTURE_CUBE_MAP;
    unsigned *bound = tex_binding(t, target);
    if (!bound) return gl_error(GL_INVALID_ENUM);
    unsigned id = bound[t->active];
    if (!id && target != GL_TEXTURE_2D) return gl_error(GL_INVALID_OPERATION);
    gl_texobj_t *obj = &t->obj[id];
    int base = obj->base_level;
    if (base > tex_last(obj) || (cube ? !tex_cube_complete(obj, false) : !obj->image[base].rgba))
        return gl_error(GL_INVALID_OPERATION);
    if (!gl_sync()) return;
    /* Build every face before publishing any replacement levels. */
    int faces = cube ? 6 : 1;
    gl_image_t local[TEX_LEVELS] = {0};
    gl_image_t *chain = cube ? cz_calloc(6 * TEX_LEVELS, sizeof(*chain)) : local;
    if (!chain) return gl_error(GL_OUT_OF_MEMORY);
    for (int f = 0; f < faces; ++f) {
        if (!tex_build_levels(tex_face_chain(obj, f) + base, chain + f*TEX_LEVELS, target,
                              tex_last(obj) - base + 1)) {
            for (int j = 0; j < faces*TEX_LEVELS; ++j) tex_free_image(&chain[j]);
            if (cube) cz_free(chain);
            return gl_error(GL_OUT_OF_MEMORY);
        }
    }
    gl_fbo_t *fb = &t->fb[t->framebuffer];
    for (int j = 0; j < GL_COLOR_SLOTS; ++j)
        if (id && fb->slot[j].tex == id && fb->slot[j].level) tex_invalidate(g_ctx);
    for (int f = 0; f < faces; ++f) {
        gl_image_t *images = tex_face_chain(obj, f) + base;
        for (int i = 1; i < TEX_LEVELS && chain[f*TEX_LEVELS+i].rgba; ++i) {
            tex_free_image(&images[i]);
            images[i] = chain[f*TEX_LEVELS+i];
        }
    }
    if (cube) cz_free(chain);
}

/* One projected footprint per triangle approximates the perspective-dependent
 * derivatives. V3D supplies coverage, the resolve pass supplies interpolated UVs. */
static void texture_lod(cz_gl_ctx_t *c, unsigned unit, float dudx, float dvdx, float dudy, float dvdy)
{
    gl_texture_t *t = &c->texture;
    t->lod = 0;
    t->last_level = -1;
    if (unit >= TEX_UNITS) return;
    gl_texobj_t *obj = &t->obj[t->bound[unit]];
    if (obj->base_level > tex_last(obj)) return;
    gl_image_t *im = &obj->image[obj->base_level];
    if (!im->rgba) return;
    /* Completeness is constant for the whole batch. Check it before
     * resolve starts instead of walking all levels per covered pixel. */
    int last = obj->base_level;
    if (tex_sampler(t, unit, obj)->min >= GL_NEAREST_MIPMAP_NEAREST) {
        int w = im->w, h = im->h;
        while ((w > 1 || h > 1) && last < tex_last(obj)) {
            w = tex_half(w);
            h = tex_half(h);
            gl_image_t *level = &obj->image[++last];
            if (!level->rgba || level->w != w || level->h != h ||
                level->srgb != im->srgb || level->fp != im->fp || level->format != im->format)
                return;
        }
    }
    t->last_level = last;
    dudx *= im->w;
    dudy *= im->w;
    dvdx *= im->h;
    dvdy *= im->h;
    float xx = dudx * dudx + dvdx * dvdx, yy = dudy * dudy + dvdy * dvdy;
    float rho2 = xx > yy ? xx : yy;
    if (rho2 > 1.0f) t->lod = 0.5f * log2f(rho2);
}

static float tex_wrap(float coord, int mode)
{
    if (!isfinite(coord)) return 0.0f;
    if (mode == GL_CLAMP_TO_EDGE) return coord < 0 ? 0 : coord > 1 ? 1 : coord;
    if (mode == GL_REPEAT) return coord - floorf(coord);
    float a = coord - 2.0f * floorf(coord * 0.5f);
    return a > 1 ? 2 - a : a;
}

static int tex_index(int x, int n, int mode)
{
    if (x < 0) return mode == GL_REPEAT ? n - 1 : 0;
    if (x >= n) return mode == GL_REPEAT ? 0 : n - 1;
    return x;
}

static void tex_filter(const gl_sampler_t *obj, const gl_image_t *im, float s, float t,
                       bool linear, float *rgba)
{
    float x = tex_wrap(s, obj->wrap_s) * im->w - (linear ? 0.5f : 0);
    float y = tex_wrap(t, obj->wrap_t) * im->h - (linear ? 0.5f : 0);
    int i = (int)floorf(x), j = (int)floorf(y);
    int x0 = tex_index(i, im->w, obj->wrap_s), y0 = tex_index(j, im->h, obj->wrap_t);
    if (im->fp) {
        tex_float_load(im, im->w * y0 + x0, rgba);
        if (!linear) return;
        int x1 = tex_index(i+1, im->w, obj->wrap_s), y1 = tex_index(j+1, im->h, obj->wrap_t);
        float b[4], c[4], d[4], fx = x-i, fy = y-j;
        tex_float_load(im, im->w * y0 + x1, b);
        tex_float_load(im, im->w * y1 + x0, c);
        tex_float_load(im, im->w * y1 + x1, d);
        for (int k = 0; k < 4; ++k) {
            float lo = (1-fx)*rgba[k] + fx*b[k];
            float hi = (1-fx)*c[k] + fx*d[k];
            rgba[k] = (1-fy)*lo + fy*hi;
        }
        return;
    }
    u8 a[4], b[4], c[4], d[4];
    tex_load(im, im->w * y0 + x0, a);
    if (!linear) {
        for (int k = 0; k < 4; k++) rgba[k] = a[k] / 255.0f;
        return;
    }
    int x1 = tex_index(i + 1, im->w, obj->wrap_s), y1 = tex_index(j + 1, im->h, obj->wrap_t);
    tex_load(im, im->w * y0 + x1, b);
    tex_load(im, im->w * y1 + x0, c);
    tex_load(im, im->w * y1 + x1, d);
    float fx = x - i, fy = y - j;
    for (int k = 0; k < 4; k++) {
        float lo = a[k] + fx * (b[k] - a[k]);
        float hi = c[k] + fx * (d[k] - c[k]);
        rgba[k] = (lo + fy * (hi - lo)) / 255.0f;
    }
}

static void tex_sample_level(const gl_sampler_t *s, const gl_image_t *image,
                             int target, float x, float y, float z, bool linear, float rgba[4])
{
    bool array = target == GL_TEXTURE_2D_ARRAY;
    if (!array && target != GL_TEXTURE_3D) {
        tex_filter(s, image, x, y, linear, rgba);
        return;
    }
    gl_image_t im = *image;
    float layer = array ? CZ_MIN(CZ_MAX(z,0), im.depth-1) + .5f :
        tex_wrap(z, s->wrap_r)*im.depth - (linear ? .5f : 0);
    int first = (int)floorf(layer);
    size_t bytes = (size_t)im.w*im.h*im.bytes;
    im.rgba += tex_index(first, im.depth, s->wrap_r)*bytes;
    tex_filter(s, &im, x, y, linear, rgba);
    if (linear && !array) {
        float next[4];
        im.rgba = image->rgba + tex_index(first+1, im.depth, s->wrap_r)*bytes;
        tex_filter(s, &im, x, y, linear, next);
        for (int j = 0; j < 4; ++j) rgba[j] += (layer-first)*(next[j]-rgba[j]);
    }
}

/* LOD is relative to the base image. Filter slices within each 3D
 * level before interpolating between mips. Array layers never blend. */
static void tex_sample_chain(const gl_texobj_t *obj, const gl_sampler_t *s, const gl_image_t *chain,
                             float x, float y, float z, float lod, float rgba[4])
{
    if (!isfinite(lod)) lod = 0;
    lod = CZ_MIN(CZ_MAX(lod, s->min_lod), s->max_lod);
    int mode = lod > 0 ? s->min : s->mag;
    bool blend = mode == GL_LINEAR_MIPMAP_LINEAR || mode == GL_NEAREST_MIPMAP_LINEAR;
    bool linear = mode == GL_LINEAR || mode == GL_LINEAR_MIPMAP_NEAREST || mode == GL_LINEAR_MIPMAP_LINEAR;
    int base = obj->base_level, last = base;
    if (base > tex_last(obj) || !chain[base].rgba) return;
    if (mode >= GL_NEAREST_MIPMAP_NEAREST) {
        int edge = CZ_MAX(chain[base].w, chain[base].h);
        if (obj->target == GL_TEXTURE_3D) edge = CZ_MAX(edge, chain[base].depth);
        while (edge > 1 && last < tex_last(obj)) { ++last; edge >>= 1; }
    }
    lod = CZ_MIN(CZ_MAX(lod, 0), last - base);
    int relative = blend ? (int)lod : (int)(lod + .5f);
    tex_sample_level(s, chain + base + relative, obj->target, x, y, z, linear, rgba);
    if (blend && base + relative < last && lod > relative) {
        float next[4];
        tex_sample_level(s, chain + base + relative + 1, obj->target, x, y, z, linear, next);
        for (int k = 0; k < 4; k++) rgba[k] += (lod - relative) * (next[k] - rgba[k]);
    }
}

static void texture_sample_unit(cz_gl_ctx_t *c, unsigned unit, float s, float t, float rgba[4])
{
    gl_texture_t *state = &c->texture;
    rgba[0] = rgba[1] = rgba[2] = 0;
    rgba[3] = 1;
    if (unit >= TEX_UNITS || state->last_level < 0) return;
    gl_texobj_t *obj = &state->obj[state->bound[unit]];
    tex_sample_chain(obj, tex_sampler(state, unit, obj), obj->image, s, t, 0, state->lod, rgba);
}

static void texture_sample_cube(cz_gl_ctx_t *c, unsigned unit, float x, float y, float z, float lod, float rgba[4])
{
    gl_texture_t *t = &c->texture;
    rgba[0] = rgba[1] = rgba[2] = 0;
    rgba[3] = 1;
    if (unit >= TEX_UNITS || !t->cube_ready[unit] ||
        !isfinite(x) || !isfinite(y) || !isfinite(z)) return;
    gl_texobj_t *obj = &t->obj[t->cube_bound[unit]];
    float ax = fabsf(x), ay = fabsf(y), az = fabsf(z);
    float s, v, major;
    int face;
    if (ax >= ay && ax >= az) {
        face = x < 0 ? 1 : 0;
        s = x < 0 ? z : -z;
        v = -y;
        major = ax;
    } else if (ay >= az) {
        face = y < 0 ? 3 : 2;
        s = x;
        v = y < 0 ? -z : z;
        major = ay;
    } else {
        face = z < 0 ? 5 : 4;
        s = z < 0 ? -x : x;
        v = -y;
        major = az;
    }
    if (!major) return;
    const gl_sampler_t *sampler = tex_sampler(t, unit, obj);
    tex_sample_chain(obj, sampler, tex_face_chain(obj, face), .5f*(1+s/major), .5f*(1+v/major),
                     0, lod, rgba);
}

#include "gl_es_texture.inc"

static bool es_draw_none(cz_gl_ctx_t *c)
{
    return !tex_draw_mask(&c->texture);
}

static void texture_sample(cz_gl_ctx_t *c, float s, float t, float rgba[4])
{
    texture_sample_unit(c, c->texture.active, s, t, rgba);
}

static void texture_color(cz_gl_ctx_t *c, float s, float t, float rgba[4])
{
    float sample[4];
    texture_sample(c, s, t, sample);
    gl_texture_t *state = &c->texture;
    const gl_texobj_t *obj = &state->obj[state->bound[state->active]];
    int format = obj->base_level <= tex_last(obj) ? obj->image[obj->base_level].format : 0;
    if (format == GL_ALPHA) {
        rgba[3] = state->env == GL_REPLACE ? sample[3] : rgba[3] * sample[3];
    } else if (state->env == GL_REPLACE) {
        memcpy(rgba, sample, sizeof(float) * (format == GL_RGB ? 3 : 4));
    } else {
        for (int k = 0; k < 4; k++) rgba[k] *= sample[k];
    }
}


/* Offscreen objects and their storage. Name zero selects the context surface. */
static void tex_invalidate(cz_gl_ctx_t *c)
{
    c->solid = false;
    c->fresh_z = false;
}

static bool fb_target(int target)
{
    return target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER;
}

static unsigned fb_binding(const gl_texture_t *t, int target)
{
    return target == GL_READ_FRAMEBUFFER ? t->read_framebuffer : t->framebuffer;
}

void glBindFramebuffer(int target, unsigned name)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (!fb_target(target)) return gl_error(GL_INVALID_ENUM);
    if (name > FBO_COUNT || (name && !t->fbos[name])) return gl_error(GL_INVALID_OPERATION);
    if (target != GL_READ_FRAMEBUFFER && name != t->framebuffer) {
        if (!gl_sync()) return;
        t->framebuffer = name;
        tex_invalidate(g_ctx);
    }
    if (target != GL_DRAW_FRAMEBUFFER) t->read_framebuffer = name;
    if (name) t->fb_live[name] = true;
}

void glBindRenderbuffer(int target, unsigned name)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (target != GL_RENDERBUFFER) gl_error(GL_INVALID_ENUM);
    else if (name > RBO_COUNT || (name && !t->rbos[name])) gl_error(GL_INVALID_OPERATION);
    else {
        if (name) t->rb_live[name] = true;
        t->renderbuffer = name;
    }
}

void glDeleteFramebuffers(int n, const unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_names_valid(n, names) || !gl_sync()) return;
    for (int i = 0; i < n; i++) {
        unsigned id = names[i];
        if (!id || id > FBO_COUNT || !t->fbos[id]) continue;
        if (t->read_framebuffer == id) t->read_framebuffer = 0;
        if (t->framebuffer == id) {
            t->framebuffer = 0;
            tex_invalidate(g_ctx);
        }
        t->fb[id] = (gl_fbo_t){0};
        t->fb_live[id] = t->fbos[id] = false;
    }
}

void glDeleteRenderbuffers(int n, const unsigned *names)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_names_valid(n, names) || !gl_sync()) return;
    for (int i = 0; i < n; i++) {
        unsigned id = names[i];
        if (!id || id > RBO_COUNT || !t->rbos[id]) continue;
        if (t->renderbuffer == id) t->renderbuffer = 0;
        for (unsigned j = 1; j <= FBO_COUNT; j++) {
            gl_fbo_t *fb = &t->fb[j];
            bool attached = fb->depth == id || fb->stencil == id;
            for (int k = 0; k < GL_COLOR_SLOTS; ++k) if (fb->slot[k].color == id) {
                fb->slot[k].color = 0;
                attached = true;
            }
            if (attached && j == t->framebuffer) tex_invalidate(g_ctx);
            if (fb->depth == id) fb->depth = 0;
            if (fb->stencil == id) fb->stencil = 0;
        }
        gl_drop_slot(g_ctx, (int)id);
        tex_free_image(&t->rb[id]);
        t->rb_live[id] = t->rbos[id] = false;
    }
}

static bool tex_depth_stencil(int format)
{
    return format == GL_DEPTH_STENCIL || format == GL_DEPTH24_STENCIL8;
}

void glRenderbufferStorage(int target, int format, int w, int h)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    unsigned id = t->renderbuffer;
    if (target != GL_RENDERBUFFER ||
        (!tex_depth_stencil(format) && format != GL_DEPTH_COMPONENT16 &&
         format != GL_RGB565 && format != GL_RGBA8 && format != GL_STENCIL_INDEX8)) {
        gl_error(GL_INVALID_ENUM);
        return;
    }
    if (!id) { gl_error(GL_INVALID_OPERATION); return; }
    if (w < 0 || h < 0 || w > GL_TARGET_SIZE || h > GL_TARGET_SIZE) {
        gl_error(GL_INVALID_VALUE);
        return;
    }
    if (!gl_sync()) return;
    gl_image_t next = { .w = w, .h = h, .format = format };
    /* Depth/stencil storage is owned by the frontend's per-renderbuffer slots. */
    if (w && h && (format == GL_RGB565 || format == GL_RGBA8)) {
        next.dma = cz_dma_alloc(2u * w * h, 64);
        if (!next.dma) { gl_error(GL_OUT_OF_MEMORY); return; }
        memset(next.dma, 0, 2u * w * h);
        if (format == GL_RGBA8) {
            next.alpha = cz_calloc((size_t)w * h, 2);
            if (!next.alpha) {
                tex_free_image(&next);
                gl_error(GL_OUT_OF_MEMORY);
                return;
            }
            next.low = next.alpha + w * h;
        }
    }
    gl_fbo_t *fb = &t->fb[t->framebuffer];
    bool attached = fb->depth == id || fb->stencil == id;
    for (int j = 0; j < GL_COLOR_SLOTS; ++j) attached |= fb->slot[j].color == id;
    if (attached) tex_invalidate(g_ctx);
    gl_drop_slot(g_ctx, (int)id);
    tex_free_image(&t->rb[id]);
    t->rb[id] = next;
}

void glFramebufferTexture2D(int target, int attachment, int textarget, unsigned name, int level)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    unsigned id = fb_binding(t, target);
    if (!fb_target(target) || (!tex_cube_face(textarget) && textarget != GL_TEXTURE_2D) ||
        (attachment < GL_COLOR_ATTACHMENT0 || attachment > GL_COLOR_ATTACHMENT3))
        gl_error(GL_INVALID_ENUM);
    else if (!id || name > TEX_COUNT ||
             (name && (!t->texture_live[name] || t->obj[name].target != (tex_cube_face(textarget) ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D))))
        gl_error(GL_INVALID_OPERATION);
    else if (level < 0 || level >= TEX_LEVELS) gl_error(GL_INVALID_VALUE);
    else if (gl_sync()) {
        gl_fbo_t *fb = &t->fb[id];
        fb->slot[attachment - GL_COLOR_ATTACHMENT0] = (gl_attachment_t){
            .tex=name, .face=name && tex_cube_face(textarget) ? textarget : 0, .level=level};
        if (id == t->framebuffer) tex_invalidate(g_ctx);
    }
}

void glFramebufferRenderbuffer(int target, int attachment, int rbtarget, unsigned name)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    unsigned id = fb_binding(t, target);
    if (!fb_target(target) || rbtarget != GL_RENDERBUFFER ||
        ((attachment < GL_COLOR_ATTACHMENT0 || attachment > GL_COLOR_ATTACHMENT3) && attachment != GL_DEPTH_ATTACHMENT &&
         attachment != GL_STENCIL_ATTACHMENT && attachment != GL_DEPTH_STENCIL_ATTACHMENT))
        gl_error(GL_INVALID_ENUM);
    else if (!id || name > RBO_COUNT || (name && !t->rbos[name]))
        gl_error(GL_INVALID_OPERATION);
    else if (gl_sync()) {
        gl_fbo_t *fb = &t->fb[id];
        if (attachment == GL_DEPTH_STENCIL_ATTACHMENT) fb->depth = fb->stencil = name;
        else if (attachment == GL_DEPTH_ATTACHMENT) fb->depth = name;
        else if (attachment == GL_STENCIL_ATTACHMENT) fb->stencil = name;
        else {
            fb->slot[attachment - GL_COLOR_ATTACHMENT0] = (gl_attachment_t){.color=name};
        }
        if (id == t->framebuffer) tex_invalidate(g_ctx);
    }
}

static int texture_depth_slot(cz_gl_ctx_t *c)
{
    gl_texture_t *t = &c->texture;
    if (!t->framebuffer) return 0;
    unsigned id = t->fb[t->framebuffer].depth;
    return id ? (int)id : -1;
}

static inline int texture_depth_bits(cz_gl_ctx_t *c)
{
    int id = texture_depth_slot(c);
    if (id < 0) return 0;
    return !id || tex_depth_stencil(c->texture.rb[id].format) ? 24 : 16;
}

static int texture_stencil_slot(cz_gl_ctx_t *c)
{
    gl_texture_t *t = &c->texture;
    if (!t->framebuffer) return 0;
    unsigned id = t->fb[t->framebuffer].stencil;
    return id ? (int)id : -1;
}

static gl_image_t *tex_slot(gl_texture_t *t, unsigned binding, unsigned i)
{
    gl_attachment_t *fb = &t->fb[binding].slot[i];
    if (!fb->tex) return &t->rb[fb->color];
    int face = fb->face ? fb->face - GL_TEXTURE_CUBE_MAP_POSITIVE_X : 0;
    return &tex_face_chain(&t->obj[fb->tex], face)[fb->level];
}

static gl_image_t *tex_attachment_at(gl_texture_t *t, unsigned binding)
{
    int slot = t->fb[binding].read;
    return slot < 0 ? &t->rb[0] : tex_slot(t, binding, slot);
}

static unsigned tex_attached(const gl_fbo_t *fb)
{
    unsigned mask = 0;
    for (int i = 0; i < GL_COLOR_SLOTS; ++i)
        if (fb->slot[i].tex || fb->slot[i].color) mask |= 1u << i;
    return mask;
}

static unsigned tex_draw_mask(const gl_texture_t *t)
{
    const gl_fbo_t *fb = &t->fb[t->framebuffer];
    if (!t->framebuffer) return fb->draw_xor ^ 1u;
    if (!fb->draw_xor) return !!(fb->tex || fb->color);
    return (fb->draw_xor ^ 1u) & tex_attached(fb);
}

static unsigned tex_primary(const gl_texture_t *t)
{
    unsigned mask = tex_draw_mask(t);
    if (!mask) mask = tex_attached(&t->fb[t->framebuffer]);
    return mask ? (unsigned)__builtin_ctz(mask) : 0;
}

static gl_image_t *tex_attachment(gl_texture_t *t)
{
    return tex_slot(t, t->framebuffer, tex_primary(t));
}

/* The GL frontend defers submission. Reject feedback at draw time, before
 * any vertex reaches a batch. Merely binding an attachment is legal. */
static bool tex_alias(gl_texture_t *t, unsigned unit, unsigned id)
{
    if (!id || !t->framebuffer) return false;
    const gl_fbo_t *fb = &t->fb[t->framebuffer];
    gl_texobj_t *obj = &t->obj[id];
    for (int i = 0; i < GL_COLOR_SLOTS; ++i) {
        if (fb->slot[i].tex != id) continue;
        int level = fb->slot[i].level;
        int base = obj->base_level;
        if (level < base || level > tex_last(obj)) continue;
        if (level == base || (tex_sampler(t, unit, obj)->min >= GL_NEAREST_MIPMAP_NEAREST &&
            (obj->image[base].w >= (1 << (level-base)) || obj->image[base].h >= (1 << (level-base)))))
            return true;
    }
    return false;
}

static bool texture_feedback(cz_gl_ctx_t *c)
{
    gl_texture_t *t = &c->texture;
    bool shader = shader_bound();
    if (!shader) return t->enabled && tex_alias(t, t->active, t->bound[t->active]);
    for (unsigned i = 0; shader && i < TEX_UNITS; ++i) {
        int unit = shader_sampler(i);
        if (unit < 0) break;
        int volume = shader_volume(i);
        if (volume) {
            unsigned id = tex_binding(t, volume)[unit];
            gl_texobj_t *obj = &t->obj[id];
            if (obj->base_level > tex_last(obj)) { t->volume_ready[unit] = false; continue; }
            gl_image_t *im = &obj->image[obj->base_level];
            bool ready = id && im->rgba;
            if (ready && !obj->immutable && tex_sampler(t, unit, obj)->min >= GL_NEAREST_MIPMAP_NEAREST) {
                int w = im->w, h = im->h, d = im->depth;
                for (int l = obj->base_level + 1; l <= tex_last(obj) &&
                     (w > 1 || h > 1 || (volume == GL_TEXTURE_3D && d > 1)); ++l) {
                    w = tex_half(w);
                    h = tex_half(h);
                    if (volume == GL_TEXTURE_3D) d = tex_half(d);
                    gl_image_t *level = &obj->image[l];
                    if (!level->rgba || level->fp != im->fp || level->w != w || level->h != h || level->depth != d ||
                        level->format != im->format) { ready = false; break; }
                }
            }
            t->volume_ready[unit] = ready;
            continue;
        }
        bool cube = shader_cube(i);
        unsigned id = cube ? t->cube_bound[unit] : t->bound[unit];
        if (cube) {
            /* Check up to six full mip chains once per draw, not per fragment. */
            gl_texobj_t *tex = &t->obj[id];
            t->cube_ready[unit] = id && tex_cube_complete(tex, tex_sampler(t, unit, tex)->min >= GL_NEAREST_MIPMAP_NEAREST);
        }
        if (tex_alias(t, unit, id)) return true;
    }
    return false;
}

static int tex_status(gl_texture_t *t, unsigned binding)
{
    if (!binding) return GL_FRAMEBUFFER_COMPLETE;
    gl_fbo_t *fb = &t->fb[binding];
    unsigned mask = tex_attached(fb);
    if (!mask)
        return fb->depth || fb->stencil ? GL_FRAMEBUFFER_UNSUPPORTED :
                                          GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
    gl_image_t *im = tex_slot(t, binding, __builtin_ctz(mask));
    for (int i = 0; i < GL_COLOR_SLOTS; ++i) if (mask & (1u << i)) {
        gl_image_t *a = tex_slot(t, binding, i);
        if (!a->w || !a->h || a->fp || a->format == GL_ALPHA ||
            (fb->slot[i].color && a->format != GL_RGB565 && a->format != GL_RGBA8))
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (a->w != im->w || a->h != im->h) return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS;
        for (int j = 0; j < i; ++j)
            if ((mask & (1u << j)) && tex_slot(t, binding, j) == a) return GL_FRAMEBUFFER_UNSUPPORTED;
    }
    if (im->w > GL_TARGET_SIZE || im->h > GL_TARGET_SIZE) return GL_FRAMEBUFFER_UNSUPPORTED;
    for (int k = 0; k < 2; k++) {
        unsigned id = k ? fb->stencil : fb->depth;
        if (!id) continue;
        gl_image_t *rb = &t->rb[id];
        if (!rb->w || !rb->h || (!tex_depth_stencil(rb->format) &&
            rb->format != (k ? GL_STENCIL_INDEX8 : GL_DEPTH_COMPONENT16)))
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (rb->w != im->w || rb->h != im->h) return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS;
    }
    return GL_FRAMEBUFFER_COMPLETE;
}

int glCheckFramebufferStatus(int target)
{
    gl_texture_t *t = tex_state();
    if (!t) return 0;
    if (!fb_target(target)) { gl_error(GL_INVALID_ENUM); return 0; }
    return tex_status(t, fb_binding(t, target));
}

static u16 *tex_prepare(cz_gl_ctx_t *c, unsigned binding, int slot, int *w, int *h)
{
    gl_texture_t *t = &c->texture;
    if (!binding) {
        *w = c->w;
        *h = c->h;
        return c->out;
    }
    *w = *h = 0;
    if (tex_status(t, binding) != GL_FRAMEBUFFER_COMPLETE) {
        gl_error(GL_INVALID_FRAMEBUFFER_OPERATION);
        return NULL;
    }
    gl_image_t *im = tex_slot(t, binding, slot);
    if (!im->w) { gl_error(GL_INVALID_OPERATION); return NULL; }
    if (!im->dma) {
        im->dma = cz_dma_alloc(2u * im->w * im->h, 64);
        if (!im->dma) { gl_error(GL_OUT_OF_MEMORY); return NULL; }
        if (im->format == GL_RGBA) {
            im->alpha = cz_malloc(2u * im->w * im->h);
            if (!im->alpha) {
                cz_dma_free(im->dma);
                im->dma = NULL;
                gl_error(GL_OUT_OF_MEMORY);
                return NULL;
            }
            im->low = im->alpha + im->w * im->h;
        }
        for (int y = 0; y < im->h; y++) {
            for (int x = 0; x < im->w; x++) {
                int index = (im->h - 1 - y) * im->w + x;
                u8 pixel[4];
                tex_load(im, y * im->w + x, pixel);
                im->dma[index] = tex_pack565(pixel);
                if (im->alpha) {
                    im->alpha[index] = pixel[3];
                    im->low[index] = tex_pack_low(pixel);
                }
            }
        }
    }
    *w = im->w;
    *h = im->h;
    return im->dma;
}

static u16 *texture_target_at(cz_gl_ctx_t *c, unsigned binding, int *w, int *h)
{
    int read = c->texture.fb[binding].read;
    if (read < 0) { gl_error(GL_INVALID_OPERATION); return NULL; }
    return tex_prepare(c, binding, read, w, h);
}

static u16 *texture_target(cz_gl_ctx_t *c, int *w, int *h)
{
    gl_texture_t *t = &c->texture;
    unsigned primary = tex_primary(t), rest = tex_draw_mask(t) & ~(1u << primary);
    for (; rest; rest &= rest-1)
        if (!tex_prepare(c, t->framebuffer, __builtin_ctz(rest), w, h)) return NULL;
    return tex_prepare(c, t->framebuffer, primary, w, h);
}

/* Same top-down indexing as texture_target(), including renderbuffers. */
static u8 *texture_alpha(cz_gl_ctx_t *c)
{
    return c->texture.framebuffer && !es_draw_none(c) ? tex_attachment(&c->texture)->alpha : NULL;
}

static u8 *texture_low(cz_gl_ctx_t *c)
{
    return c->texture.framebuffer && !es_draw_none(c) ? tex_attachment(&c->texture)->low : NULL;
}

static void tex_commit_slot(gl_texture_t *t, int slot)
{
    unsigned id = t->fb[t->framebuffer].slot[slot].tex;
    if (!id) return;
    gl_image_t *im = tex_slot(t, t->framebuffer, slot);
    if (!im->dma || !im->rgba) return;
    for (int y = 0; y < im->h; y++) {
        for (int x = 0; x < im->w; x++) {
            int index = (im->h - 1 - y) * im->w + x;
            u8 pixel[4];
            tex_unpack565(pixel, im->dma[index]);
            if (im->alpha) {
                tex_unpack_low(pixel, im->low[index]);
                pixel[3] = im->alpha[index];
            }
            if (im->format == GL_RED || im->format == GL_RG) {
                pixel[2] = 0;
                if (im->format == GL_RED) pixel[1] = 0;
                im->dma[index] = tex_pack565(pixel);
            }
            tex_store(im, y * im->w + x, pixel);
        }
    }
    t->obj[id].dirty.base = 0;
    im->serial = ++image_serial;
}

static void texture_commit(cz_gl_ctx_t *c)
{
    gl_texture_t *t = &c->texture;
    if (!t->framebuffer) return;
    for (unsigned mask = tex_draw_mask(t); mask; mask &= mask-1)
        tex_commit_slot(t, __builtin_ctz(mask));
}

static void tex_read_color(const u16 *src, const u8 *alpha, const u8 *low, int index, u8 rgba[4])
{
    if (g_ctx->rgba_default && !g_ctx->texture.read_framebuffer) {
        memcpy(rgba, (const u8 *)src + 4*index, 4);
        return;
    }
    tex_unpack565(rgba, src[index]);
    if (alpha) {
        tex_unpack_low(rgba, low[index]);
        rgba[3] = alpha[index];
    }
}

/* Read directly into the destination texture. No client staging buffer or
 * pixel-store offsets. Outside the source surface WebGL requires zeros. */
static void tex_copy(gl_texture_t *t, gl_image_t *im, int dx, int dy,
                     int x, int y, int w, int h, int internalformat)
{
    if (!internalformat && im->fp) return gl_error(GL_INVALID_OPERATION);
    if (t->read_framebuffer && im == tex_attachment_at(t, t->read_framebuffer))
        return gl_error(GL_INVALID_OPERATION);
    if (!gl_sync()) return;
    int width, height;
    const u16 *src = texture_target_at(g_ctx, t->read_framebuffer, &width, &height);
    if (!src) return;
    const gl_image_t *read = tex_attachment_at(t, t->read_framebuffer);
    const u8 *alpha = read->alpha, *low = read->low;
    gl_image_t next = {.w=w, .h=h, .format=internalformat,
                       .bytes=internalformat == GL_ALPHA || internalformat == GL_RED ? 1 :
                              internalformat == GL_RG ? 2 : 4};
    gl_image_t *dst = internalformat ? &next : im;
    if (internalformat && w && h) {
        dst->rgba = gl_image_payload((size_t)w*h,dst->bytes,false);
        if (!dst->rgba) return gl_error(GL_OUT_OF_MEMORY);
    }
    for (int j = 0; j < h; j++) {
        if (j && j % 32 == 0 && w >= 128) cz_yield();
        i64 sy = (i64)y + j;
        for (int i = 0; i < w; i++) {
            i64 sx = (i64)x + i;
            u8 pixel[4] = {0};
            if (sx >= 0 && sx < width && sy >= 0 && sy < height)
                tex_read_color(src, alpha, low, (height - 1 - (int)sy) * width + (int)sx, pixel);
            if (dst->format == GL_RGB) pixel[3] = 255;
            tex_write(dst, dx + i, dy + j, pixel);
        }
    }
    tex_changed(t, dst, dx, dy, w, h);
    if (internalformat) {
        gl_texobj_t *obj = &t->obj[t->bound[t->active]];
        if (im == &obj->image[0]) obj->dirty.base = 0;
        tex_free_image(im);
        *im = next;
    }
}

void glCopyTexImage2D(int target, int level, int internalformat, int x, int y,
                      int w, int h, int border)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_dimensions(t, target, level, w, h)) return;
    if (t->obj[(tex_cube_face(target) ? t->cube_bound : t->bound)[t->active]].immutable)
        return gl_error(GL_INVALID_OPERATION);
    if (border || (tex_cube_face(target) && w != h)) return gl_error(GL_INVALID_VALUE);
    if (internalformat == GL_R8) internalformat = GL_RED;
    if (internalformat == GL_RG8) internalformat = GL_RG;
    if (internalformat == GL_RGBA8) internalformat = GL_RGBA;
    if (internalformat != GL_RGBA && internalformat != GL_RGB && internalformat != GL_ALPHA &&
        internalformat != GL_RED && internalformat != GL_RG)
        return gl_error(GL_INVALID_ENUM);
    gl_image_t *im = tex_image_target(t, target, level);
    tex_copy(t, im, 0, 0, x, y, w, h, internalformat);
}

void glCopyTexSubImage2D(int target, int level, int xoffset, int yoffset,
                         int x, int y, int w, int h)
{
    gl_texture_t *t = tex_state();
    if (!t || !tex_dimensions(t, target, level, w, h)) return;
    gl_image_t *im = tex_image_target(t, target, level);
    if (!im->format) return gl_error(GL_INVALID_OPERATION);
    if (xoffset < 0 || yoffset < 0 || xoffset > im->w - w || yoffset > im->h - h)
        return gl_error(GL_INVALID_VALUE);
    if (w && h) tex_copy(t, im, xoffset, yoffset, x, y, w, h, 0);
}

void glReadPixels(int x, int y, int w, int h, int format, int type, void *pixels)
{
    gl_texture_t *t = tex_state();
    if (!t) return;
    if (w < 0 || h < 0 || (w && h && !pixels)) { gl_error(GL_INVALID_VALUE); return; }
    int bpp = tex_bpp(format, type);
    if (!bpp || !w || !h || !gl_sync()) return;
    int width, height;
    const u16 *src = texture_target_at(g_ctx, t->read_framebuffer, &width, &height);
    if (!src) return;
    const gl_image_t *read = tex_attachment_at(t, t->read_framebuffer);
    const u8 *alpha = read->alpha, *low = read->low;
    size_t stride = tex_stride(w, bpp, t->pack);
    if (!tex_span(pixels, stride, h - 1, (size_t)w * bpp)) return;
    /* Ignore out-of-bounds samples. Clip before pointer arithmetic and leave
     * the caller's row padding untouched, even for negative x or y. */
    int left = x < 0 ? 0 : x, bottom = y < 0 ? 0 : y;
    int right = (i64)x + w < width ? x + w : width;
    int top = (i64)y + h < height ? y + h : height;
    if (left >= right || bottom >= top) return;
    for (int j = bottom; j < top; j++) {
        u8 *dst = (u8 *)pixels + stride * (j - y) + (size_t)(left - x) * bpp;
        for (int i = left; i < right; i++, dst += bpp) {
            int index = (height - 1 - j) * width + i;
            if (bpp == 2 && g_ctx->rgba_default && !t->read_framebuffer) {
                u16 packed = tex_pack565((const u8 *)src + 4*index);
                memcpy(dst, &packed, 2);
            } else if (bpp == 2) memcpy(dst, src + index, 2);
            else {
                u8 rgba[4];
                tex_read_color(src, alpha, low, index, rgba);
                memcpy(dst, rgba, bpp);
            }
        }
    }
}
