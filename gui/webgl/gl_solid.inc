/* Use only the linked IR. Shader objects may have been detached or recompiled
 * after link. A direct input must have exactly one definition, with no later
 * conditional or loop writes to the same operand. */
static int solid_input(const sl_prog_t *p, int id, int op)
{
    int input = -1;
    if (id < 0) return -1;
    for (u32 i = 0; i < p->nraw; ++i) {
        const sl_ins_t *ins = &p->raw[i];
        if (ins->d != id) continue;
        if (ins->op != op || input >= 0) return -1;
        input = ins->a;
    }
    return input;
}

static bool solid_literal(const sl_prog_t *p, int id, u32 bits)
{
    return id < 0 && (u32)~id < p->nk && p->k[~id] == bits;
}

/* Called with the same state checks and packed vertex stream as native_draw.
 * Accept a pair of triangles covering an integer-aligned rectangle, xy taken
 * directly from attributes, z=0, w=1 and a literal or uniform color. */
static bool native_solid_rect(cz_gl_ctx_t *c, sg_binary *b, const float *stream)
{
    const sg_stage *vs = b->vs.stage, *fs = b->fs.stage;
    if (c->mode != GL_TRIANGLES || c->depth_test || c->cull_back || c->rgba_default ||
        c->sample_color || fs->layout.nsampler ||
        !solid_literal(fs->program, fs->layout.discard, 0) ||
        !solid_literal(vs->program, vs->layout.position[2], 0) ||
        !solid_literal(vs->program, vs->layout.position[3], 0x3f800000u))
        return false;

    int ax = solid_input(vs->program, vs->layout.position[0], SL_VARY) - 4;
    int ay = solid_input(vs->program, vs->layout.position[1], SL_VARY) - 4;
    if ((unsigned)ax >= 8 || (unsigned)ay >= 8) return false;
    float rgb[3];
    for (int i = 0; i < 3; ++i) {
        int id = fs->layout.position[i];
        if (id < 0) {
            if ((u32)~id >= fs->program->nk) return false;
            memcpy(&rgb[i], &fs->program->k[~id], sizeof(float));
        } else {
            int u = solid_input(fs->program, id, SL_UNIF);
            if ((unsigned)u >= SL_MAX_UNIFORMS) return false;
            memcpy(&rgb[i], &b->values[1][u], sizeof(float));
        }
        if (!(rgb[i] >= 0 && rgb[i] <= 1)) return false;
    }

    int x[6], y[6], left = c->w, right = 0, top = c->h, bottom = 0;
    for (int i = 0; i < 6; ++i) {
        float px = (stream[8*i + ax] + 1) * (0.5f * c->w);
        float py = (1 - stream[8*i + ay]) * (0.5f * c->h);
        if (!(px >= 0 && px <= c->w && py >= 0 && py <= c->h) ||
            px != (int)px || py != (int)py) return false;
        x[i] = (int)px;
        y[i] = (int)py;
        if (x[i] < left) left = x[i];
        if (x[i] > right) right = x[i];
        if (y[i] < top) top = y[i];
        if (y[i] > bottom) bottom = y[i];
    }
    if (left == right || top == bottom) return false;

    /* Each triangle has three distinct corners and they share a diagonal.
     * Two triangles sharing an outer edge would overlap and leave a hole. */
    unsigned corners[2] = {0};
    for (int i = 0; i < 6; ++i) {
        if ((x[i] != left && x[i] != right) || (y[i] != top && y[i] != bottom))
            return false;
        unsigned bit = 1u << ((x[i] == right) + 2 * (y[i] == bottom));
        if (corners[i/3] & bit) return false;
        corners[i/3] |= bit;
    }
    unsigned shared = corners[0] & corners[1];
    if (shared != 9 && shared != 6) return false;

    resolve_clear(c);
    u16 col = to565(rgb);
    if (right - left == c->w)
        fill565_span(c->out + top * c->w, (bottom - top) * c->w, col);
    else
        for (int row = top; row < bottom; ++row)
            fill565_span(c->out + row * c->w + left, right - left, col);
    c->solid = false;
    return true;
}
