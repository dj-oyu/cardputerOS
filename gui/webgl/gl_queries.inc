/* The queries share the draw path's object tables. A generated name only
 * becomes a buffer, texture, framebuffer or renderbuffer on first bind. */
bool glIsBuffer(unsigned name)
{
    if (!outside() || !name) return false;
    gl_buffer_t *b = arrays_find(name);
    return b && b->bound;
}

bool glIsTexture(unsigned name)
{
    return outside() && name && name <= TEX_COUNT && g_ctx->texture.texture_live[name];
}

bool glIsFramebuffer(unsigned name)
{
    return outside() && name && name <= FBO_COUNT && g_ctx->texture.fb_live[name];
}

bool glIsRenderbuffer(unsigned name)
{
    return outside() && name && name <= RBO_COUNT && g_ctx->texture.rb_live[name];
}

bool glIsProgram(unsigned name)
{
    return outside() && sg_lookup(name);
}

bool glIsShader(unsigned name)
{
    return outside() && name && name <= SG_SHADERS && g_ctx->shader.objects[name-1];
}

void glGetBooleanv(int pname, bool *out)
{
    if (!outside() || pname == GL_COMPRESSED_TEXTURE_FORMATS) return;
    if (!out) return gl_error(GL_INVALID_VALUE);
    int values[16];
    int n = query(pname, values);
    if (n) {
        for (int i = 0; i < n; ++i) out[i] = values[i] != 0;
        return;
    }
    float f[16];
    n = query_float(pname, f);
    if (!n) return gl_error(GL_INVALID_ENUM);
    for (int i = 0; i < n; ++i) out[i] = f[i] != 0;
}

void glGetBufferParameteriv(int target, int pname, int *out)
{
    if (!outside()) return;
    if (!out) return gl_error(GL_INVALID_VALUE);
    gl_buffer_t **binding = arrays_binding(target);
    if (!binding) return;
    if (!*binding) return gl_error(GL_INVALID_OPERATION);
    switch (pname) {
    case GL_BUFFER_SIZE: *out = (int)(*binding)->length; break;
    case GL_BUFFER_USAGE: *out = (*binding)->usage; break;
    case GL_BUFFER_MAPPED: *out = (*binding)->mapped; break;
    case GL_BUFFER_ACCESS_FLAGS: *out = (*binding)->mapped ? (*binding)->map_access : 0; break;
    case GL_BUFFER_MAP_LENGTH: *out = (*binding)->mapped ? (int)(*binding)->map_length : 0; break;
    case GL_BUFFER_MAP_OFFSET: *out = (*binding)->mapped ? (int)(*binding)->map_offset : 0; break;
    default: gl_error(GL_INVALID_ENUM);
    }
}

void glGetFramebufferAttachmentParameteriv(int target, int attachment, int pname, int *out)
{
    if (!outside()) return;
    if (!out) return gl_error(GL_INVALID_VALUE);
    if (!fb_target(target)) return gl_error(GL_INVALID_ENUM);
    gl_texture_t *t = &g_ctx->texture;
    unsigned id = fb_binding(t, target);
    if (!id) return gl_error(GL_INVALID_OPERATION);
    const gl_fbo_t *fb = &t->fb[id];
    unsigned name;
    bool texture = false;
    switch (attachment) {
    case GL_COLOR_ATTACHMENT0: case GL_COLOR_ATTACHMENT1:
    case GL_COLOR_ATTACHMENT2: case GL_COLOR_ATTACHMENT3: {
        const gl_attachment_t *slot = &fb->slot[attachment - GL_COLOR_ATTACHMENT0];
        texture = slot->tex != 0;
        name = texture ? slot->tex : slot->color;
        break;
    }
    case GL_DEPTH_ATTACHMENT: name = fb->depth; break;
    case GL_STENCIL_ATTACHMENT: name = fb->stencil; break;
    case GL_DEPTH_STENCIL_ATTACHMENT:
        if (fb->depth != fb->stencil) return gl_error(GL_INVALID_OPERATION);
        name = fb->depth;
        break;
    default: return gl_error(GL_INVALID_ENUM);
    }
    switch (pname) {
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE:
        *out = !name ? GL_NONE : texture ? GL_TEXTURE : GL_RENDERBUFFER;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME:
        if (!name) return gl_error(GL_INVALID_ENUM);
        *out = (int)name;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL:
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE:
        if (!texture) return gl_error(GL_INVALID_ENUM);
        const gl_attachment_t *slot = &fb->slot[attachment - GL_COLOR_ATTACHMENT0];
        *out = pname == GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL ? slot->level : slot->face;
        break;
    default: gl_error(GL_INVALID_ENUM);
    }
}

void glGetRenderbufferParameteriv(int target, int pname, int *out)
{
    if (!outside()) return;
    if (!out) return gl_error(GL_INVALID_VALUE);
    if (target != GL_RENDERBUFFER) return gl_error(GL_INVALID_ENUM);
    gl_texture_t *t = &g_ctx->texture;
    if (!t->renderbuffer) return gl_error(GL_INVALID_OPERATION);
    const gl_image_t *rb = &t->rb[t->renderbuffer];
    int f = rb->format;
    bool packed = tex_depth_stencil(f);
    switch (pname) {
    case GL_RENDERBUFFER_WIDTH: *out = rb->w; break;
    case GL_RENDERBUFFER_HEIGHT: *out = rb->h; break;
    case GL_RENDERBUFFER_INTERNAL_FORMAT: *out = f ? f : GL_RGBA4; break;
    case GL_RENDERBUFFER_RED_SIZE:
    case GL_RENDERBUFFER_BLUE_SIZE:
    case GL_RENDERBUFFER_GREEN_SIZE:
        *out = f == GL_RGBA8 ? 8 : f == GL_RGB565 ? (pname == GL_RENDERBUFFER_GREEN_SIZE ? 6 : 5) : 0;
        break;
    case GL_RENDERBUFFER_ALPHA_SIZE: *out = f == GL_RGBA8 ? 8 : 0; break;
    case GL_RENDERBUFFER_DEPTH_SIZE: *out = packed ? 24 : f == GL_DEPTH_COMPONENT16 ? 16 : 0; break;
    case GL_RENDERBUFFER_STENCIL_SIZE: *out = packed || f == GL_STENCIL_INDEX8 ? 8 : 0; break;
    default: gl_error(GL_INVALID_ENUM);
    }
}

static void tex_parameter_query(int target, int pname, int *iv, float *fv)
{
    if (!outside()) return;
    if (!iv && !fv) return gl_error(GL_INVALID_VALUE);
    gl_texture_t *t = &g_ctx->texture;
    unsigned *bound = tex_binding(t, target);
    if (!bound) return gl_error(GL_INVALID_ENUM);
    unsigned name = bound[t->active];
    if (target != GL_TEXTURE_2D && !name) return gl_error(GL_INVALID_OPERATION);
    const gl_texobj_t *obj = &t->obj[name];
    int value;
    switch (pname) {
    case GL_TEXTURE_MIN_LOD:
    case GL_TEXTURE_MAX_LOD: {
        float lod = pname == GL_TEXTURE_MIN_LOD ? obj->sampler.min_lod : obj->sampler.max_lod;
        if (iv) *iv = tex_round_lod(lod);
        else *fv = lod;
        return;
    }
    case GL_TEXTURE_COMPARE_MODE: value = obj->sampler.compare_mode; break;
    case GL_TEXTURE_COMPARE_FUNC: value = obj->sampler.compare_func; break;
    case GL_TEXTURE_BASE_LEVEL: value = obj->base_level; break;
    case GL_TEXTURE_MAX_LEVEL: value = obj->max_level; break;
    case GL_TEXTURE_MIN_FILTER: value = obj->min; break;
    case GL_TEXTURE_MAG_FILTER: value = obj->mag; break;
    case GL_TEXTURE_WRAP_S: value = obj->wrap_s; break;
    case GL_TEXTURE_IMMUTABLE_FORMAT: value = obj->immutable != 0; break;
    case GL_TEXTURE_IMMUTABLE_LEVELS: value = obj->immutable; break;
    case GL_TEXTURE_WRAP_R: value = obj->wrap_r; break;
    case GL_TEXTURE_WRAP_T: value = obj->wrap_t; break;
    default: return gl_error(GL_INVALID_ENUM);
    }
    if (iv) *iv = value;
    else *fv = (float)value;
}

void glGetTexParameteriv(int target, int pname, int *out)
{
    tex_parameter_query(target, pname, out, NULL);
}

void glGetTexParameterfv(int target, int pname, float *out)
{
    tex_parameter_query(target, pname, NULL, out);
}

static void attrib_query(unsigned index, int pname, int *iv, float *fv)
{
    if (!outside()) return;
    if (index >= ARR_ATTRIBUTES || (!iv && !fv)) return gl_error(GL_INVALID_VALUE);
    gl_arrays_t *a = &g_ctx->arrays;
    const gl_array_source_t *s = &a->attrib[index];
    int value;
    switch (pname) {
    case GL_CURRENT_VERTEX_ATTRIB:
        if (index == 1) resolve_rgb(g_ctx);
        if (fv) memcpy(fv, a->current[index], 4 * sizeof(float));
        else for (int i = 0; i < 4; ++i) {
            float x = a->current[index][i];
            iv[i] = isnan(x) ? 0 : x >= 2147483648.0f ? 2147483647 :
                    x <= -2147483648.0f ? (-2147483647 - 1) : (int)roundf(x);
        }
        return;
    case GL_VERTEX_ATTRIB_ARRAY_ENABLED: value = s->enabled; break;
    case GL_VERTEX_ATTRIB_ARRAY_SIZE: value = s->components ? s->components : 4; break;
    case GL_VERTEX_ATTRIB_ARRAY_TYPE: value = s->type ? s->type : GL_FLOAT; break;
    case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: value = s->normalized; break;
    case GL_VERTEX_ATTRIB_ARRAY_STRIDE: value = s->requested_stride; break;
    case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: value = s->buffer ? (int)s->buffer->name : 0; break;
    case GL_VERTEX_ATTRIB_ARRAY_DIVISOR: value = (int)s->divisor; break;
    default: return gl_error(GL_INVALID_ENUM);
    }
    if (iv) *iv = value;
    else *fv = (float)value;
}

void glGetVertexAttribiv(unsigned index, int pname, int *out)
{
    attrib_query(index, pname, out, NULL);
}

void glGetVertexAttribfv(unsigned index, int pname, float *out)
{
    attrib_query(index, pname, NULL, out);
}

void glGetVertexAttribPointerv(unsigned index, int pname, void **out)
{
    if (!outside()) return;
    if (index >= ARR_ATTRIBUTES || !out) return gl_error(GL_INVALID_VALUE);
    if (pname != GL_VERTEX_ATTRIB_ARRAY_POINTER) return gl_error(GL_INVALID_ENUM);
    *out = (void *)g_ctx->arrays.attrib[index].pointer;
}

void glGetAttachedShaders(unsigned program, int max_count, int *count, unsigned *shaders)
{
    sg_program *p = sg_prog(program);
    if (!p) return;
    if (max_count < 0 || (max_count && !shaders)) return gl_error(GL_INVALID_VALUE);
    int n = 0;
    for (int k = 0; k < 3 && n < max_count; ++k) {
        if (!p->attached[k]) continue;
        for (unsigned i = 0; i < SG_SHADERS; ++i)
            if (g_ctx->shader.objects[i] == p->attached[k]) {
                shaders[n++] = i + 1;
                break;
            }
    }
    if (count) *count = n;
}

void glGetShaderSource(unsigned shader, int size, int *length, char *source)
{
    sg_shader *s = sg_object(shader);
    if (s) sg_log(s->source, size, length, source);
}

/* Keep the lookup tables and generic error path out of the projected
 * color setter. Only one packed word crosses the owner lookup. */
static __attribute__((noinline)) void attrib_opaque(cz_gl_ctx_t *c, u32 packed)
{
    u8 x = packed, y = packed >> 8, z = packed >> 16;
    if (c && !c->lost && !c->failure &&
        (c->batch_xyz || c->batch_int_xy || attrib_snapshot(c))) {
        replace_rgb(c, 1);
        float *v = c->arrays.current[1];
        v[0] = color_byte[x];
        v[1] = color_byte[y];
        v[2] = color_byte[z];
        v[3] = 1.f;
        return;
    }
    attrib_general(1, color_byte[x], color_byte[y], color_byte[z], 1.f);
}

/* Keep the four float table lookups and attrib_set's owner check on
 * this branch. Inlining them into the common path makes it save extra
 * registers across cz_thread_self even when no floats are needed. */
static __attribute__((noinline)) void attrib_bytes(unsigned i, u8 x, u8 y, u8 z, u8 w)
{
    attrib_set(i, color_byte[x], color_byte[y], color_byte[z], color_byte[w]);
}

void glVertexAttrib4Nub(unsigned i, u8 x, u8 y, u8 z, u8 w)
{
    if (i != 1 || w != 255)
        return attrib_bytes(i, x, y, z, w);
    u32 packed = x | ((u32)y << 8) | ((u32)z << 16) | 0xff000000u;
    cz_gl_ctx_t *c = gl_hot_context();
#ifndef CZ_USER_LIB
    if (c && projected_ready(c)) {
        c->pending_rgb = packed;
        return;
    }
#endif
    return attrib_opaque(c, packed);
}

void glVertexAttrib1f(unsigned i, float x) { glVertexAttrib4f(i, x, 0, 0, 1); }
void glVertexAttrib2f(unsigned i, float x, float y) { glVertexAttrib4f(i, x, y, 0, 1); }
void glVertexAttrib3f(unsigned i, float x, float y, float z) { attrib_set(i, x, y, z, 1); }

static void attrib_vector(unsigned index, const float *v, int n)
{
    if (!outside()) return;
    if (index >= ARR_ATTRIBUTES || !v) return gl_error(GL_INVALID_VALUE);
    glVertexAttrib4f(index, v[0], n >= 2 ? v[1] : 0, n >= 3 ? v[2] : 0, n >= 4 ? v[3] : 1);
}

void glVertexAttrib1fv(unsigned i, const float *v) { attrib_vector(i, v, 1); }
void glVertexAttrib2fv(unsigned i, const float *v) { attrib_vector(i, v, 2); }
void glVertexAttrib3fv(unsigned i, const float *v) { attrib_vector(i, v, 3); }
void glVertexAttrib4fv(unsigned i, const float *v) { attrib_vector(i, v, 4); }

void glTexParameterf(int target, int pname, float value)
{
    if (!outside()) return;
    if (tex_lod_parameter(pname)) {
        gl_texture_t *t = &g_ctx->texture;
        unsigned *bound = tex_binding(t, target);
        if (!bound) return gl_error(GL_INVALID_ENUM);
        if (target != GL_TEXTURE_2D && !bound[t->active]) return gl_error(GL_INVALID_OPERATION);
        return tex_set_lod(&t->obj[bound[t->active]].sampler, pname, value);
    }
    if (pname == GL_TEXTURE_BASE_LEVEL || pname == GL_TEXTURE_MAX_LEVEL) {
        if (!isfinite(value) || value < 0) return gl_error(GL_INVALID_VALUE);
        return glTexParameteri(target, pname, tex_round_lod(value));
    }
    if (!(value >= 0 && value <= 65535) || (float)(int)value != value)
        return gl_error(GL_INVALID_ENUM);
    glTexParameteri(target, pname, (int)value);
}

void glTexParameteriv(int target, int pname, const int *values)
{
    if (!values) return gl_error(GL_INVALID_VALUE);
    glTexParameteri(target, pname, *values);
}

void glTexParameterfv(int target, int pname, const float *values)
{
    if (!values) return gl_error(GL_INVALID_VALUE);
    glTexParameterf(target, pname, *values);
}

void glHint(int target, int mode)
{
    if (!outside()) return;
    if (target != GL_GENERATE_MIPMAP_HINT ||
        (mode != GL_DONT_CARE && mode != GL_FASTEST && mode != GL_NICEST))
        return gl_error(GL_INVALID_ENUM);
    g_ctx->mipmap_hint = mode;
}

/* No compressed formats advertised. Reject without touching client data. */
void glCompressedTexImage2D(int target, int level, int internalformat, int w, int h,
                            int border, int image_size, const void *data)
{
    if (outside()) gl_error(GL_INVALID_ENUM);
}

void glCompressedTexSubImage2D(int target, int level, int x, int y, int w, int h,
                               int format, int image_size, const void *data)
{
    if (outside()) gl_error(GL_INVALID_ENUM);
}
