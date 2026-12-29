/* Kernel side of the ELF RGB triangle path. Inputs are already snapshotted
 * in kernel storage. Keep this code independent of the current GL context,
 * GL object names and both shared caches. All hardware words, slot counts
 * and uniform selectors are derived here, never imported from an app. */
typedef struct {
    const char *vs, *fs;
    sl_native_t *out;
    int result;
    bool grid;
} elf_link_job_t;

static bool elf_fields_match(const sl_field_t *a, const sl_field_t *b)
{
    return a->type == b->type && a->count == b->count && a->is_array == b->is_array;
}

/* Attribute binding locations are applied by the app while selecting the
 * VBO. The compiler consumes attributes in declaration order. Uniform offsets
 * are stage-local. Only the fragment varying order needs a permutation. */
static bool elf_link_fields(const sl_stage_t *vs, const sl_stage_t *fs, u8 from[8])
{
    if (!vs->attr_slots || vs->attr_slots > 8 || vs->vary_slots > 8 ||
        fs->vary_slots > vs->vary_slots || fs->point_coord) return false;
    for (unsigned i = 0; i < fs->nvary; ++i) {
        const sl_field_t *f = &fs->vary[i], *v = NULL;
        for (unsigned j = 0; j < vs->nvary; ++j)
            if (!strcmp(vs->vary[j].name, f->name)) v = &vs->vary[j];
        if (!v || !elf_fields_match(v, f)) return false;
        unsigned end = i + 1 < fs->nvary ? fs->vary[i + 1].offset : fs->vary_slots;
        if (end > 8 || f->offset >= end || v->offset >= vs->vary_slots ||
            end - f->offset > vs->vary_slots - v->offset) return false;
        for (unsigned k = f->offset; k < end; ++k) from[k] = v->offset + k - f->offset;
    }
    for (unsigned i = 0; i < fs->nuniform; ++i) {
        const sl_field_t *f = &fs->uniform[i];
        for (unsigned j = 0; j < vs->nuniform; ++j) {
            const sl_field_t *v = &vs->uniform[j];
            if (!strcmp(v->name, f->name) && !elf_fields_match(v, f)) return false;
        }
        for (unsigned j = 0; j < vs->nattr; ++j)
            if (!strcmp(vs->attr[j].name, f->name)) return false;
        for (unsigned j = 0; j < vs->nvary; ++j)
            if (!strcmp(vs->vary[j].name, f->name)) return false;
    }
    return true;
}

/* Only straight-line arithmetic and driver-provided uniforms. Reject both
 * sampler declarations and memory operations, even in unused expressions. */
static bool elf_stage_ok(const sl_prog_t *p, const sl_stage_t *s)
{
    if (!p || s->nsampler || s->cube_mask || p->uniforms > SL_MAX_UNIFORMS ||
        p->nraw > SL_ELF_STAGE_WORDS + 16) return false;
    for (unsigned i = 0; i < p->nraw; ++i) {
        const sl_ins_t *op = &p->raw[i];
        if (op->op == SL_TEX || op->op == SL_CUBE || op->op == SL_BYTE ||
            (op->op >= SL_LOOP && op->op <= SL_ENDSKIP) ||
            (op->op == SL_UNIF && (unsigned)op->a >= SL_MAX_UNIFORMS)) return false;
    }
    return true;
}

static void elf_compile_pair(void *arg)
{
    elf_link_job_t *job = arg;
    sl_stage_t vs = {.vertex = true}, fs = {0};
    tgl_error_t err;
    u8 from[8] = {0};
    sl_prog_t *v = sl_compile_private_stage(job->vs, strlen(job->vs), &err, &vs);
    sl_prog_t *f = NULL;
    vs.pixel_grid = job->grid;
    if (elf_stage_ok(v, &vs)) {
        f = sl_compile_private_stage(job->fs, strlen(job->fs), &err, &fs);
        if (elf_stage_ok(f, &fs) && elf_link_fields(&vs, &fs, from) &&
            sl_native_vertex(v, &vs, job->out) &&
            sl_native_fragment(f, &fs, from, job->out) &&
            job->out->cs.words <= SL_ELF_STAGE_WORDS &&
            job->out->vs.words <= SL_ELF_STAGE_WORDS &&
            job->out->fs.words <= SL_ELF_STAGE_WORDS) job->result = 0;
    }
    sl_free(f);
    sl_free(v);
}

int cz_webgl_elf_link(const char *vs, const char *fs, sl_native_t *out, bool grid)
{
    /* Limit parser work before starting the compiler thread. No macros
     * or conditional preprocessing in this profile. */
    if (!out || !vs || !fs || strnlen(vs, 4096) == 4096 || strnlen(fs, 4096) == 4096 ||
        strchr(vs, '#') || strchr(fs, '#')) return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    elf_link_job_t job = {vs, fs, out, -CZ_EINVAL, grid};
    cz_thread_t *worker = cz_thread_create("elf.gl.link", elf_compile_pair, &job, SL_STACK, CZ_PRIO_NORMAL);
    if (!worker) return -CZ_ENOMEM;
    cz_thread_join(worker);
    return job.result;
}
