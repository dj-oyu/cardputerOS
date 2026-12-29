static void stage_sample(void *ctx, unsigned index, float u, float v, float rgba[4])
{
    sg_binary *b = ctx;
    cz_gl_ctx_t *c = g_ctx;
    unsigned unit = b->units[index];
    texture_lod(c, unit, 0, 0, 0, 0);
    texture_sample_unit(c, unit, u, v, rgba);
}

static void stage_sample_lod(void *ctx, unsigned index, float x, float y, float z, float lod, float rgba[4])
{
    sg_binary *b = ctx;
    const sl_stage_t *s = &b->fs.stage->layout;
    if ((s->volume_mask | s->array_mask) & (1u << index)) {
        texture_sample_volume(g_ctx, b->units[index], !!(s->array_mask & (1u << index)), x, y, z, lod, rgba);
    } else if (s->cube_mask & (1u << index)) {
        texture_sample_cube(g_ctx, b->units[index], x, y, z, lod, rgba);
    } else {
        unsigned u = b->units[index];
        texture_lod(g_ctx, u, 0, 0, 0, 0);
        g_ctx->texture.lod = lod;
        texture_sample_unit(g_ctx, u, x, y, rgba);
    }
}

static void stage_cube(void *ctx, unsigned index, float x, float y, float z, float rgba[4])
{
    stage_sample_lod(ctx, index, x, y, z, 0, rgba);
}

static bool stage_inputs(sg_binary *b, float *attr, unsigned element)
{
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        int cols = sg_columns(s->type), rows = sg_width(s->type) / cols;
        for (int col = 0; col < cols; col++) {
            float v[4];
            if (!arrays_attrib(s->location + col, element, v)) return false;
            memcpy(attr + s->result - 1 + col * rows, v, rows * sizeof(float));
        }
    }
    return true;
}

static bool shader_input_vertex(sg_binary *b, const float *attr)
{
    float coords[4], output[32] = {0};
    sg_stage *vs = b->vs.stage;
    float size = 1;
    sl_eval_t a = {.input=attr, .point_size=&size, .uniforms=b->values[0], .scratch=b->scratch};
    if (!sl_eval_stage(vs->program, &vs->layout, &a, coords, output, NULL)) return false;
    tf_capture(b, coords, output, size);
    for (unsigned j = 0; j < b->fs.stage->layout.vary_slots; j++)
        g_ctx->vary[j] = output[b->from[j]];
    size = !(size >= 1) ? 1 : size > 64 ? 64 : size;
    gl_emit_clip(coords, (float[]){1,1,1,1}, (float[]){0,0}, size);
    return true;
}

static bool shader_array_vertex(unsigned element)
{
    sg_binary *b = sg_current();
    float attr[32] = {0};
    return b && b->vs.stage && stage_inputs(b, attr, element) && shader_input_vertex(b, attr);
}

/* Interpolate after clipping, at the covered sample. Return false on discard
 * before touching depth, stencil or colour. */
static bool shader_fragment(cz_gl_ctx_t *c, unsigned first, float k[3], float sum,
                            int x, int y, float z, int w, int h, float rgba[4],
                            const float *dx, const float *dy)
{
    sg_binary *b = sg_current();
    sg_stage *fs = b->fs.stage;
    float v[32];
    for (unsigned i = 0; i < fs->layout.vary_slots; ++i)
        v[i] = (c->vary_queue[first][i]*k[0] + c->vary_queue[first+1][i]*k[1] +
                c->vary_queue[first+2][i]*k[2]) / sum;
    sl_eval_t a = {.input=v, .uniforms=b->values[1], .scratch=b->scratch,
        .x=x+.5f, .y=h-y-.5f, .z=z, .w=sum, .width=w, .height=h, .sample=stage_sample, .cube=stage_cube, .sample_lod=stage_sample_lod, .ctx=b};
    if (fs->layout.point_coord) {
        const screen_vertex *q = c->queue + first;
        a.point_coord[0] = (q[0].u*k[0] + q[1].u*k[1] + q[2].u*k[2]) / sum;
        a.point_coord[1] = (q[0].t*k[0] + q[1].t*k[1] + q[2].t*k[2]) / sum;
    }
    for (unsigned i = 0; i < fs->layout.nsampler; ++i) {
        unsigned *bound = fs->layout.cube_mask & (1u << i) ? c->texture.cube_bound : c->texture.bound;
        if (fs->layout.volume_mask & (1u << i)) bound = c->texture.volume_bound;
        if (fs->layout.array_mask & (1u << i)) bound = c->texture.array_bound;
        gl_texobj_t *obj = &c->texture.obj[bound[b->units[i]]];
        if (obj->base_level > tex_last(obj)) continue;
        gl_image_t *im = &obj->image[obj->base_level];
        if (fs->layout.volume_mask & (1u << i)) a.depth[i] = im->depth;
        a.size[i][0] = im->w;
        a.size[i][1] = im->h;
    }
    sl_eval_t helper[2];
    float inputs[2][32];
    if (fs->layout.derivatives) {
        /* Share forward differences within each 2x2 GL quad. Continue
         * the same triangle beyond its edges for uncovered neighbours. */
        a.step_x = x & 1 ? -1 : 1;
        a.step_y = (h-1-y) & 1 ? -1 : 1;
        const screen_vertex *q = c->queue + first;
        for (int axis = 0; axis < 2; ++axis) {
            sl_eval_t *n = &helper[axis];
            *n = a;
            n->scratch += (axis+1)*fs->program->nv;
            n->input = inputs[axis];
            if (axis) n->y += a.step_y;
            else n->x += a.step_x;
            float weight[3];
            n->w = 0;
            for (int j = 0; j < 3; ++j) {
                float delta = axis ? -a.step_y * dy[j] : a.step_x * dx[j];
                weight[j] = k[j] + delta * q[j].v.rhw;
                n->w += weight[j];
                n->z += delta * q[j].v.zs;
            }
            if (!n->w) n->w = sum;
            for (unsigned i = 0; i < fs->layout.vary_slots; ++i)
                inputs[axis][i] = (c->vary_queue[first][i]*weight[0] +
                    c->vary_queue[first+1][i]*weight[1] + c->vary_queue[first+2][i]*weight[2]) / n->w;
            if (fs->layout.point_coord) {
                n->point_coord[0] = (q[0].u*weight[0] + q[1].u*weight[1] + q[2].u*weight[2]) / n->w;
                n->point_coord[1] = (q[0].t*weight[0] + q[1].t*weight[1] + q[2].t*weight[2]) / n->w;
            }
        }
        a.neighbors = helper;
    }
    bool discard = false;
    c->texture.fragment_mask = fs->layout.color_mask;
    float *extra = fs->layout.color_mask > 1 ? c->texture.fragment : NULL;
    if (!sl_eval_stage(fs->program, &fs->layout, &a, rgba, extra, &discard)) {
        gl_error(GL_INVALID_OPERATION);
        c->failure = -CZ_EPROTO;
        return false;
    }
    return !discard;
}
