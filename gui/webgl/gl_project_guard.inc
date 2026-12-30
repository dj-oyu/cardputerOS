/* Called after stream and position checks for projected or pixel layers.
 * The layer program has two-sided coverage and
 * no observable shader outputs other than opaque, unmodified RGB. */
static bool layer_rgb_ok(cz_gl_ctx_t *c, sg_binary *b, bool pixels)
{
    const sg_binary *layer = c->layer_private;
    if (!layer || !layer->native || c->cull_back || c->scissor || c->arrays.discard ||
        c->arrays.feedback[c->arrays.tf_name].active || es_draw_none(c) ||
        c->sample_coverage || c->alpha_coverage || b->nblock) return false;

    /* The XYZ matcher proves IDs 10..12. For XY check the inputs below.
     * Follow those values through both stages and the linker's slot map.
     * Matching the names or even the two vec3 types would allow swizzles. */
    const sl_stage_t *v = &b->vs.stage->layout, *f = &b->fs.stage->layout;
    const sl_prog_t *p = b->fs.stage->program;
    if (v->vary_slots != 3 || f->vary_slots != 3 || v->nvary != 1 || f->nvary != 1 ||
        f->color_mask != 1 || f->point_coord || f->derivatives || f->nsampler ||
        !p || !p->raw || p->uniforms || p->nraw != 9 || p->nk < 2 ||
        f->discard != -1 || p->k[0] != 0 || f->position[3] != -2 ||
        p->k[1] != 0x3f800000u) return false;
    for (int i = 0; i < 3; ++i) {
        if (b->from[i] != i || f->position[i] != 4 + i) return false;
        if (pixels) {
            const sl_ins_t *src = damage_def(b->vs.stage->program, v->outputs[i]);
            if (!src || src->op != SL_VARY || src->a != 6 + i) return false;
        } else if (v->outputs[i] != 10 + i) return false;
    }

    /* Four gl_FragCoord inputs, three varying inputs, alpha and colour.
     * No other definitions, conditional updates or discard predicate. */
    const sl_ins_t *r = p->raw;
    for (int i = 0; i < 7; ++i)
        if (r[i].op != SL_VARY || r[i].d != i || r[i].a != i) return false;
    return r[7].op == SL_ALPHA && r[7].a == -2 && r[8].op == SL_COLOR &&
           r[8].a == 4 && r[8].b == 5 && r[8].c == 6;
}
