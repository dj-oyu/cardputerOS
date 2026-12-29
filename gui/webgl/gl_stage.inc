/* Compile on the SL_STACK worker. No access to the caller's GL binding. */
static int stage_type(u32 type)
{
    switch (type) {
    case GL_UNSIGNED_INT: return SG_UINT;
    case GL_UNSIGNED_INT_VEC2: return SG_UVEC2;
    case GL_UNSIGNED_INT_VEC3: return SG_UVEC3;
    case GL_UNSIGNED_INT_VEC4: return SG_UVEC4;
    case GL_SAMPLER_3D: return SG_VOLUME;
    case GL_SAMPLER_2D_ARRAY: return SG_ARRAY;
    case GL_FLOAT: return 1;
    case GL_FLOAT_VEC2: return 2;
    case GL_FLOAT_VEC3: return 3;
    case GL_FLOAT_VEC4: return 4;
    case GL_FLOAT_MAT3: return SG_MAT3;
    case GL_FLOAT_MAT4: return SG_MATRIX;
    case GL_BOOL: return SG_BOOL;
    case GL_BOOL_VEC2: return SG_BVEC2;
    case GL_BOOL_VEC3: return SG_BVEC3;
    case GL_BOOL_VEC4: return SG_BVEC4;
    case GL_INT: return SG_INT;
    case GL_INT_VEC2: return SG_IVEC2;
    case GL_INT_VEC3: return SG_IVEC3;
    case GL_INT_VEC4: return SG_IVEC4;
    case GL_FLOAT_MAT2: return SG_MAT2;
    case GL_SAMPLER_CUBE: return SG_CUBE;
    case GL_SAMPLER_2D: return SG_SAMPLER;
    default: return 0;
    }
}

/* A cache hit and a fresh compile use identical context accounting and
 * reflection. Fullscreen specializations still run on the worker. */
static const char *stage_finish(sg_shader *s, sl_prog_t *p)
{
    sg_ir *ir = &s->ir;
    sg_stage *stage = ir->stage;
    sl_stage_t *m = &stage->layout;
    size_t bytes = sizeof(*p) + (p->n + p->nraw) * sizeof(sl_ins_t) + p->nk * sizeof(u32);
    cz_gl_ctx_t *owner = stage->owner;
    if (owner->used_bytes > owner->max_bytes || bytes > owner->max_bytes - owner->used_bytes) {
        sl_free(p);
        return "shader exceeds context budget";
    }
    stage->program = p;
#if (defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)) && !defined(CZ_USER_LIB)
    /* Compile a second, screen-space specialization from the same GLSL.
     * No varying inputs or discard are used by the benchmark. */
    if (owner->shader.fullscreen && !m->vertex) {
        tgl_error_t err;
        const char *src = s->source ? s->source : "";
        sl_prog_t *q = sl_compile_qpu(src, strlen(src), &err, false);
        stage->screen = q;
        if (!q) {
            strlcpy(s->diagnostic, err.msg, sizeof(s->diagnostic));
            return s->diagnostic;
        }
        /* Optional variants must not turn a valid shader into a budget error. */
        if (sl_program_bytes(q) > owner->max_bytes - owner->used_bytes - bytes) {
            for (unsigned i = 0; i < SL_VARIANTS; i++) {
                sl_free(q->variant[i]);
                q->variant[i] = NULL;
            }
            q->nguards = 0;
        }
        bytes += sl_program_bytes(q);
        if (bytes > owner->max_bytes - owner->used_bytes) return "fullscreen budget";
    }
#endif
    stage->charge = bytes;
    owner->used_bytes += bytes;
    _Static_assert((int)TEX_UNITS == (int)SL_STAGE_UNITS, "fragment sampler limit");
    if (m->vertex && m->nsampler) return "vertex samplers unsupported";
    for (unsigned group = 0; group < 3; group++) {
        unsigned count = group == 0 ? m->nattr : group == 1 ? m->nvary : m->nuniform;
        sl_field_t *fields = group == 0 ? m->attr : group == 1 ? m->vary : m->uniform;
        for (unsigned i = 0; i < count; i++) {
            sl_field_t *f = &fields[i];
            int kind = group == 0 ? SG_ATTR : group == 1 ? SG_VARY : SG_UNIFORM;
            int type = stage_type(f->type);
            if (!type || !f->count || (group < 2 && type > 4 && (group || sg_columns(type) == 1)) ||
                (kind == SG_ATTR && f->is_array))
                return "unsupported WebGL interface type";
            if (ir->symbols_n >= SG_SYMBOLS) return "too many stage inputs";
            sg_symbol *sym = &ir->symbols[ir->symbols_n++];
            *sym = (sg_symbol){.kind=kind, .type=type, .location=(int)f->location_plus_one-1, .used=true, .result=(int)f->offset+1,
                               .count=(int)f->count, .is_array=f->is_array};
            strlcpy(sym->name, f->name, sizeof(sym->name));
            if (kind == SG_UNIFORM) for (unsigned j = 0; j < m->nblock; ++j) {
                const sl_block_t *block = &m->block[j];
                if (i < block->first || i >= block->first + block->count) continue;
                sym->block = (int)j + 1;
                if (strlen(block->name) + strlen(f->name) + 2 > sizeof(sym->name))
                    return "qualified uniform name too long";
                strcpy(sym->name, block->name);
                strcat(sym->name, ".");
                strcat(sym->name, f->name);
                break;
            }
        }
    }
    return NULL;
}

static const char *stage_compile(sg_shader *s)
{
    tgl_error_t err;
    const char *src = s->source ? s->source : "";
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, &s->ir.stage->layout);
    if (p) return stage_finish(s, p);
    strlcpy(s->diagnostic, err.msg, sizeof(s->diagnostic));
    return s->diagnostic;
}
