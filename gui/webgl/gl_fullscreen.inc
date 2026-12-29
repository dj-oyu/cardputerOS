/* Private to the benchmark's isolated GL context. Import already tiled
 * render targets owned by the sketch, without an RGB565 round trip. */
void cz__gl_screen_import(cz_gl_ctx_t *c, unsigned name, int id)
{
    if (c && name <= TEX_COUNT) {
        c->shader.fullscreen = true;
        c->shader.target_id[name] = id;
    }
}

static bool fullscreen_draw(unsigned first, unsigned count)
{
    cz_gl_ctx_t *c = g_ctx;
    sg_binary *b = sg_current();
    const sl_prog_t *p = b->fs.stage->screen;
    gl_texture_t *t = &c->texture;
    unsigned attached = t->fb[t->framebuffer].tex;
    int target = c->shader.target_id[attached];
    u32 w = c->w, h = c->h;
    if (target) cz_v3d_tex_size(target, 0, &w, &h);
    static const float quad[] = {-1,-1, 1,-1, 1,1, -1,-1, 1,1, -1,1};
    const u8 *v = arrays_element(&c->arrays.attrib[0], 0);
    if (!p || first || c->mode != GL_TRIANGLES || count != 6 || !v ||
        c->arrays.attrib[0].stride != 8 || memcmp(v, quad, sizeof(quad)) ||
        c->depth_test || c->blend || c->scissor || c->cull_back ||
        (t->framebuffer && !target) || c->viewport[0] || c->viewport[1] ||
        c->viewport[2] != (int)w || c->viewport[3] != (int)h ||
        b->fs.stage->layout.nsampler > SL_UNITS) goto invalid;
    sl_bind_t bind = {0};
    for (unsigned i = 0; i < b->fs.stage->layout.nsampler; ++i) {
        unsigned tex = t->bound[b->units[i]];
        bind.tex[i] = c->shader.target_id[tex];
        bind.linear[i] = t->obj[tex].mag == GL_LINEAR;
        if (!bind.tex[i] || bind.tex[i] == target) goto invalid;
    }
    u32 inputs[SL_MAX_INPUTS], words;
    p = sl_specialize(p, b->values[1]);
    sl_inputs(p, b->values[1], 0, 0, &bind, w, h, inputs);
    cz_v3d_pass_t pass = { .target=target, .w=w, .h=h, .out_rgb565=target ? NULL : c->out,
                           .uniforms=inputs, .num_uniforms=p->inputs };
    memcpy(pass.tex, bind.tex, sizeof(pass.tex));
    memcpy(pass.linear, bind.linear, sizeof(pass.linear));
    const u64 *code = sl_code(p, target != 0, &words);
    cz_v3d_lock();
    int rc = cz_v3d_user_shader_tex(code, words, p->inputs, p->lookup, p->lookups);
    if (!rc) rc = cz_v3d_user_pass(&pass, NULL);
    cz_v3d_unlock();
    if (rc < 0) {
        c->failure = rc;
        goto invalid;
    }
    c->submitted += 2;
    if (!target) c->solid = false;
    return true;
invalid:
    gl_error(GL_INVALID_OPERATION);
    return true;
}
