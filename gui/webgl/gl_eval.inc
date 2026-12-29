static void stage_sample(void *ctx, unsigned index, float u, float v, float rgba[4])
{
    sg_binary *b = ctx;
    cz_gl_ctx_t *c = g_ctx;
    unsigned unit = b->units[index];
    texture_lod(c, unit, 0, 0, 0, 0);
    texture_sample_unit(c, unit, u, v, rgba);
}

static void stage_cube(void *ctx, unsigned index, float x, float y, float z, float rgba[4])
{
    sg_binary *b = ctx;
    texture_sample_cube(g_ctx, b->units[index], x, y, z, rgba);
}

static bool stage_inputs(sg_binary *b, float *attr, unsigned element)
{
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        float v[4];
        if (!arrays_attrib(s->location, element, v)) return false;
        memcpy(attr + s->result - 1, v, s->type * sizeof(float));
    }
    return true;
}

static bool shader_array_vertex(unsigned element)
{
    sg_binary *b = sg_current();
    float attr[32] = {0}, coords[4], output[32] = {0};
    if (!b || !b->vs.stage || !stage_inputs(b, attr, element)) return false;
    sg_stage *vs = b->vs.stage;
    float size = 1;
    sl_eval_t a = {.input=attr, .point_size=&size, .uniforms=b->values[0], .scratch=b->scratch};
    if (!sl_eval_stage(vs->program, &vs->layout, &a, coords, output, NULL)) return false;
    for (unsigned j = 0; j < b->fs.stage->layout.vary_slots; j++)
        g_ctx->vary[j] = output[b->from[j]];
    size = !(size >= 1) ? 1 : size > 64 ? 64 : size;
    gl_emit_clip(coords, (float[]){1,1,1,1}, (float[]){0,0}, size);
    return true;
}

/* Interpolate after clipping, at the covered sample. Return false on discard
 * before touching depth, stencil or colour. */
static bool shader_fragment(cz_gl_ctx_t *c, unsigned first, float k[3], float sum,
                            int x, int y, float z, int w, int h, float rgba[4])
{
    sg_binary *b = sg_current();
    sg_stage *fs = b->fs.stage;
    float v[32];
    for (unsigned i = 0; i < fs->layout.vary_slots; ++i)
        v[i] = (c->vary_queue[first][i]*k[0] + c->vary_queue[first+1][i]*k[1] +
                c->vary_queue[first+2][i]*k[2]) / sum;
    sl_eval_t a = {.input=v, .uniforms=b->values[1], .scratch=b->scratch,
        .x=x+.5f, .y=h-y-.5f, .z=z, .w=sum, .width=w, .height=h, .sample=stage_sample, .cube=stage_cube, .ctx=b};
    if (fs->layout.point_coord) {
        const screen_vertex *q = c->queue + first;
        a.point_coord[0] = (q[0].u*k[0] + q[1].u*k[1] + q[2].u*k[2]) / sum;
        a.point_coord[1] = (q[0].t*k[0] + q[1].t*k[1] + q[2].t*k[2]) / sum;
    }
    for (unsigned i = 0; i < fs->layout.nsampler; ++i) {
        unsigned *bound = fs->layout.cube_mask & (1u << i) ? c->texture.cube_bound : c->texture.bound;
        gl_image_t *im = &c->texture.obj[bound[b->units[i]]].image[0];
        a.size[i][0] = im->w;
        a.size[i][1] = im->h;
    }
    bool discard = false;
    if (!sl_eval_stage(fs->program, &fs->layout, &a, rgba, NULL, &discard)) {
        gl_error(GL_INVALID_OPERATION);
        c->failure = -CZ_EPROTO;
        return false;
    }
    return !discard;
}
