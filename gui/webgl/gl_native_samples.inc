/* Retained 4x coverage uses the same four raster locations as masked_pass.
 * One extra fragment variant per link, independent of the threshold. Feed
 * the comparison into discard so depth and stencil are masked as well. */
static sl_native_t *native_alpha_mask(sg_binary *b, const sl_native_t *program)
{
    if (b->sample_mask && b->sample_mask->sprites == program->sprites &&
        !memcmp(b->sample_mask->direct,program->direct,sizeof program->direct))
        return b->sample_mask;
    cz_free(b->sample_mask);
    b->sample_mask = NULL;
    sl_prog_t p = *b->fs.stage->program;
    if (p.nraw < 2 || p.nraw > SL_NATIVE_WORDS + 16 ||
        p.uniforms > SL_MAX_UNIFORMS || p.raw[p.nraw-2].op != SL_ALPHA) return NULL;
    sl_native_t *n = cz_malloc(sizeof(*n));
    sl_stage_t *s = cz_malloc(sizeof(*s));
    const sl_ins_t *src = p.raw;
    p.raw = cz_malloc((p.nraw+3)*sizeof(*p.raw));
    bool ok = false;
    if (n && s && p.raw) {
        *n = *program;
        *s = b->fs.stage->layout;
        unsigned k = p.nraw-2;
        memcpy(p.raw,src,k*sizeof(*p.raw));
        i32 t = p.nv;
        p.raw[k] = (sl_ins_t){.op=SL_UNIF,.a=SL_MAX_UNIFORMS-1,.d=t};
        p.raw[k+1] = (sl_ins_t){.op=SL_FSUB,.a=src[k].a,.b=t,.d=t+1};
        p.raw[k+2] = (sl_ins_t){.op=SL_SEL,.cc=SL_NS,.a=t+1,.b=t,.c=s->discard,.d=t+2};
        p.raw[k+3] = src[k];
        p.raw[k+4] = src[k+1];
        s->discard = t+2;
        p.nv += 3;
        p.nraw += 3;
        p.uniforms = SL_MAX_UNIFORMS;
        ok = program == b->hdr ? sl_native_direct(&p,s,b->from,n,program->direct) :
                                 sl_native_fragment(&p,s,b->from,n);
        /* Input descriptors retain IR order. Only the appended FIFO word
         * is private. The shader can still use all 64 public scalar slots. */
        if (ok && n->fs.count && n->fs.input[n->fs.count-1] == SL_MAX_UNIFORMS-1)
            n->fs.input[n->fs.count-1] = SL_NATIVE_SAMPLE;
        else ok = false;
    }
    cz_free(p.raw);
    cz_free(s);
    if (!ok) { cz_free(n); return NULL; }
    return b->sample_mask = n;
}

static bool native_samples(cz_gl_ctx_t *c, sg_binary *b, cz_v3d_linked_draw_t *d, int slot, int st)
{
    if (c->alpha_coverage) {
        d->program = native_alpha_mask(b,d->program);
        if (!d->program) return false;
    }
    int n = c->w*c->h;
    resolve_clear(c);
    if (!storage(c,slot,st,n) || !sample_storage(c,n,slot,st)) return true;
    float *zs = d->depth ? gl_depth_plane(n) : NULL;
    if (d->depth && !zs) return false;
    d->msaa4 = false;
    d->retain = true;
    d->depth_out = zs;
    d->reload_depth = d->depth;
    if (st >= 0) native_stencil_setup(d,c);
    int samples = (int)(c->sample_value*4+.5f), rc = 0;
    unsigned passes = 0;
    for (int j=0; j<4; ++j) {
        if (c->sample_coverage && ((j < samples) == c->sample_invert)) continue;
        float *depth = slot < 0 ? NULL : j ? c->sample_depth + (j-1)*n : c->z[0];
        u8 *stencil = st < 0 ? NULL : j ? c->sample_stencil + (j-1)*n : c->st[0];
        if (zs) for (int i=0; i<n; ++i) {
            u32 word = depth ? (u32)(sat(depth[i])*16777215.f)<<8 : 0;
            if (stencil) word |= stencil[i];
            memcpy(zs+i,&word,4);
        }
        d->sample_index = j+1;
        d->out = c->sample_color + j*n;
        submitting = c;
        rc = submit_pitched(d,b->fs.stage->layout.derivatives);
        submitting = NULL;
        cz_waitq_wake_all(&frame_events);
        if (rc) break;
        ++passes;
        if (zs) for (int i=0; i<n; ++i) {
            u32 word;
            memcpy(&word,zs+i,4);
            if (stencil) stencil[i] = word;
            if (depth && c->depth_write) depth[i] = (word>>8)*(1.f/16777215.f);
        }
    }
    if (zs) gl_depth_release(zs);
    c->native.error = rc;
    if (!passes && (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM)) return false;
    if (rc < 0) {
        c->failure = rc;
        if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) c->lost = true;
        gl_error(GL_INVALID_OPERATION);
        return true;
    }
    sample_resolve(c,n);
    damage_full(c);
    c->solid = false;
    if (slot == 0 && c->depth_write) c->fresh_z = false;
    c->submitted += d->line_width ? d->count : d->count/3;
    unsigned calls = c->draining ? c->batch_calls : 1;
    c->native.draws += calls;
    c->native.submits += passes;
    if (d->vertices != (const float *)c->queue) c->native.direct += calls;
    c->native.cs = d->program->cs.words;
    c->native.vs = d->program->vs.words;
    c->native.fs = d->program->fs.words;
    return true;
}
