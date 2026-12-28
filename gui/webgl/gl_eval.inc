static void stage_sample(void *ctx, unsigned index, float u, float v, float rgba[4])
{
    sg_binary *b = ctx;
    cz_gl_ctx_t *c = g_ctx;
    unsigned unit = b->units[index];
    texture_lod(c, unit, 0, 0, 0, 0);
    texture_sample_unit(c, unit, u, v, rgba);
}

static bool stage_inputs(sg_binary *b, float *attr, unsigned element)
{
    for (int k = 0; k < 2; ++k) {
        sg_ir *ir = k ? &b->fs : &b->vs;
        for (int i = 0; i < ir->symbols_n; i++) {
            sg_symbol *s = &ir->symbols[i];
            int offset = s->result - 1;
            if (attr && s->kind == SG_ATTR) {
                float v[4];
                if (!arrays_attrib(s->location, element, v)) return false;
                memcpy(attr + offset, v, s->type * sizeof(float));
            } else if (s->kind == SG_UNIFORM) {
                const float *data = b->uniforms[s->location].data;
                if (s->type == SG_SAMPLER) {
                    if (!(data[0] >= 0 && data[0] < TEX_UNITS)) return false;
                    b->units[offset] = (unsigned)data[0];
                }
                else if (s->type == SG_INT) b->values[k][offset] = (u32)(i32)(i64)data[0];
                else memcpy(b->values[k] + offset, data, s->type * sizeof(float));
            }
        }
    }
    return true;
}

static bool shader_array_vertex(unsigned element)
{
    sg_binary *b = sg_current();
    float attr[32] = {0}, coords[4], output[32] = {0};
    if (!b || !b->vs.stage || !stage_inputs(b, attr, element)) return false;
    sg_stage *vs = b->vs.stage;
    sl_eval_t a = {.input=attr, .uniforms=b->values[0], .scratch=b->scratch};
    if (!sl_eval_stage(vs->program, &vs->layout, &a, coords, output, NULL)) return false;
    for (unsigned j = 0; j < b->fs.stage->layout.vary_slots; j++)
        g_ctx->vary[j] = output[b->from[j]];
    gl_emit_clip(coords, (float[]){1,1,1,1}, (float[]){0,0});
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
        .x=x+.5f, .y=h-y-.5f, .z=z, .w=sum, .width=w, .height=h, .sample=stage_sample, .ctx=b};
    for (unsigned i = 0; i < fs->layout.nsampler; ++i) {
        gl_image_t *im = &c->texture.obj[c->texture.bound[b->units[i]]].image[0];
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
