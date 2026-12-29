/* One queued frame owns the shared V3D vertex stream. A new submission
 * supersedes the preceding fence for that context. No idle worker or timer. */
int cz_gl_context_lost(cz_gl_ctx_t *c)
{
    return !c || c->lost;
}

void cz_gl_buffers_only(cz_gl_ctx_t *c)
{
    if (c && !c->worker) {
        c->layer_client = NULL;
        c->batch_int_xy = NULL;
        c->batch_xyz = false;
        c->buffers_only = true;
    }
}

int cz_gl_begin_frame_wait(cz_gl_ctx_t *c, int timeout_ms)
{
    if (!c || c->classic || timeout_ms < -1) return -CZ_EINVAL;
    if (c->lost) return -CZ_EIO;
    if (c->binding && c->binding != cz_thread_self()) return -CZ_EBUSY;
    if (frame_owner && frame_owner->binding == cz_thread_self() &&
        (!frame_owner->worker || frame_owner->sync_keep_frame))
        return -CZ_EBUSY;
    if (cz_wait_event(&frame_events, !frame_owner && !submitting && !c->worker, timeout_ms))
        return -CZ_EBUSY;
    if (c->lost) return -CZ_EIO;
#ifndef CZ_USER_LIB
    if (!c->emulated && cz_v3d_busy()) return -CZ_EBUSY;
#endif
    if (c->binding && c->binding != cz_thread_self()) return -CZ_EBUSY;
    frame_owner = c;
    cz_gl_begin_frame(c);
    return 0;
}

/* Only frame_owner may run a worker. Keep its caller separate from
 * the owner of the most recent legacy frame fence. */
static cz_thread_t *render_owner;

static void gl_render_worker(void *arg)
{
    cz_gl_ctx_t *c = arg;
    bool ok = submit_batch(!c->sync_worker);
    if (!c->sync_worker) {
        c->tris_last = c->submitted;
        c->fence_result = c->failure;
    }
    /* There is at most one worker per context. Markers attached to the
     * same batch all complete together, even if another was deleted. */
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(c->markers); ++i) {
        gl_marker_t *m = &c->markers[i];
        if (m->pending) {
            m->failed = !ok || c->failure;
            m->pending = false;
        }
    }
    c->worker = NULL;
    render_owner = NULL;
    if (!c->sync_keep_frame) frame_owner = NULL;
    c->sync_worker = c->sync_keep_frame = false;
    cz_waitq_wake_all(&frame_events);
}

static bool start_render(cz_gl_ctx_t *c, bool marker)
{
    if (!c || c->classic || c->worker || c->lost || c->binding != cz_thread_self() ||
        c->in_begin || c->failure || submitting || (frame_owner && frame_owner != c))
        return 0;
    /* cz_thread_create only makes the worker ready. It cannot run until
     * this cooperative thread yields or blocks. */
    c->worker = cz_thread_create("gl.frame", gl_render_worker, c, 32 * 1024, CZ_PRIO_NORMAL);
    if (!c->worker) { gl_error(GL_OUT_OF_MEMORY); return 0; }
    c->sync_worker = marker;
    c->sync_keep_frame = marker && frame_owner == c;
    frame_owner = c;
    render_owner = cz_thread_self();
    return true;
}

cz_gl_fence_t cz_gl_submit(cz_gl_ctx_t *c)
{
    if (!start_render(c, false)) return 0;
    if (!++next_fence) ++next_fence;
    c->fence_owner = render_owner;
    c->fence = next_fence;
    return c->fence;
}

int cz_gl_fence_wait(cz_gl_fence_t fence, int timeout_ms)
{
    if (!fence || timeout_ms < -1) return -CZ_EINVAL;
    for (cz_gl_ctx_t *c = contexts; c; c = c->next) {
        if (c->fence != fence) continue;
        if (c->fence_owner != cz_thread_self()) return -CZ_EBUSY;
        if (cz_wait_event(&frame_events, !c->worker || c->sync_worker, timeout_ms)) return -CZ_ETIMEDOUT;
        return c->fence_result;
    }
    return -CZ_EINVAL;
}
