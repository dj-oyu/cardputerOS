/* The binner cannot return unclipped VS outputs. Run the same stage as
 * 16-lane compute jobs first. tf_preflight excludes input/output aliases,
 * so restoring cursors lets the scalar retry overwrite any partial jobs. */
static bool native_feedback(unsigned first, unsigned count, bool raster)
{
    cz_gl_ctx_t *c = g_ctx;
    sg_binary *b = sg_current();
    if (!b || !b->vs.stage || c->reference || cz_is_emulated() || submitting ||
        (frame_owner && frame_owner != c)) return false;
    const sg_stage *vs = b->vs.stage;
    unsigned in = CZ_MAX(1u, vs->layout.attr_slots), out = 5 + vs->layout.vary_slots;
    if (in > 32 || out > 37) return false;

    gl_feedback_t *tf = &c->arrays.feedback[c->arrays.tf_name];
    u8 saved[sizeof(tf->written)];
    memcpy(saved, tf->written, sizeof(saved));
    sl_native_code_t *code = gl_payload(1, sizeof(*code), true, false);
    float *src = gl_payload(16*(in+out), sizeof(float), true, false);
    bool ok = false;
    if (!src || !code || !sl_native_feedback(vs->program, &vs->layout, code)) goto finish;
    float *dst = src + in*16;
    u64 deadline = cz_time_us() + 5000;
    for (unsigned base = 0; base < count; base += 16) {
        unsigned n = CZ_MIN(16u, count - base);
        for (unsigned i = 0; i < n; ++i) {
            float a[32] = {0};
            if (!stage_inputs(b, a, first + base + i)) goto finish;
            for (unsigned j = 0; j < in; ++j) src[j*16+i] = a[j];
        }
        int rc = cz_v3d_feedback(code, b->values[0], vs->program->uniforms, src, in, dst, out);
        if (rc) { c->native.error = rc; goto finish; }
        ++c->native.feedback_jobs;
        for (unsigned i = 0; i < n; ++i) {
            float v[37];
            for (unsigned j = 0; j < out; ++j) v[j] = dst[j*16+i];
            tf_capture(b, v, v+5, v[4]);
        }
        if (base+n < count && cz_time_us() >= deadline) {
            cz_yield();
            deadline = cz_time_us() + 5000;
        }
    }
    ok = !raster || native_draw(first, count, NULL, 0);
    if (!raster) ++c->native.draws;
finish:
    if (!ok) memcpy(tf->written, saved, sizeof(saved));
    gl_release(src, false);
    gl_release(code, false);
    return ok;
}
