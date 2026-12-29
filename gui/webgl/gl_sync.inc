/* Non-draining access to the binding is essential for a zero timeout.
 * The caller never dereferences a GLsync. Tokens are unique across live
 * contexts and are not pointers into a kernel allocation. */
static uintptr_t next_marker;

static cz_gl_ctx_t *sync_binding(void)
{
    cz_thread_t *self = cz_thread_self();
    for (cz_gl_ctx_t *c = contexts; c; c = c->next)
        if (c->binding == self && !c->classic) return c;
    return NULL;
}

static void sync_error(cz_gl_ctx_t *c, int error)
{
    if (c && !c->error) c->error = error;
}

static gl_marker_t *sync_find(cz_gl_ctx_t *c, GLsync name)
{
    if (c && name)
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(c->markers); ++i)
            if (c->markers[i].name == name) return &c->markers[i];
    return NULL;
}

GLsync glFenceSync(GLenum condition, GLbitfield flags)
{
    cz_gl_ctx_t *c = sync_binding();
    if (!c) return NULL;
    if (flags || condition != GL_SYNC_GPU_COMMANDS_COMPLETE) {
        sync_error(c, flags ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return NULL;
    }
    if (c->lost || c->failure || (!c->worker && c->in_begin)) {
        sync_error(c, GL_INVALID_OPERATION);
        return NULL;
    }
    gl_marker_t *m = NULL;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(c->markers); ++i)
        if (!c->markers[i].name) { m = &c->markers[i]; break; }
    if (!m || !gl_objects_available_for(c, 1)) {
        sync_error(c, GL_OUT_OF_MEMORY);
        return NULL;
    }
    /* The direct path may have already finished everything. Only spawn
     * a worker for queued work. Keep frame acquisition until end_frame. */
    if (!c->worker && (c->batch_count || c->layer_count || c->nverts || c->pending_clear) &&
        !start_render(c, true)) {
        sync_error(c, GL_INVALID_OPERATION);
        return NULL;
    }
    if (!++next_marker) ++next_marker;
    *m = (gl_marker_t){.name = (GLsync)next_marker, .pending = c->worker != NULL};
    return m->name;
}

GLboolean glIsSync(GLsync name)
{
    return sync_find(sync_binding(), name) != NULL;
}

void glDeleteSync(GLsync name)
{
    if (!name) return;
    cz_gl_ctx_t *c = sync_binding();
    gl_marker_t *m = sync_find(c, name);
    if (!m) return sync_error(c, GL_INVALID_VALUE);
    *m = (gl_marker_t){0};
}

GLenum glClientWaitSync(GLsync name, GLbitfield flags, GLuint64 timeout)
{
    cz_gl_ctx_t *c = sync_binding();
    gl_marker_t *m = sync_find(c, name);
    if (!m || (flags & ~GL_SYNC_FLUSH_COMMANDS_BIT)) {
        sync_error(c, GL_INVALID_VALUE);
        return GL_WAIT_FAILED;
    }
    if (m->failed || c->lost) return GL_WAIT_FAILED;
    if (!m->pending) return GL_ALREADY_SIGNALED;
    if (!timeout) return GL_TIMEOUT_EXPIRED;

    /* Fence insertion already dispatched the work, including the flush
     * requested by GL_SYNC_FLUSH_COMMANDS_BIT. Use an absolute deadline
     * so unrelated wakeups cannot extend the wait. */
    u64 deadline = ~0ull;
    if (timeout != GL_TIMEOUT_IGNORED)
        deadline = cz_time_us() + timeout / 1000 + !!(timeout % 1000);
    while (m->pending) {
        int rc = cz_waitq_wait_until(&frame_events, deadline);
        if (rc < 0 && m->pending)
            return rc == -CZ_ETIMEDOUT ? GL_TIMEOUT_EXPIRED : GL_WAIT_FAILED;
    }
    return m->failed || c->lost ? GL_WAIT_FAILED : GL_CONDITION_SATISFIED;
}

void glWaitSync(GLsync name, GLbitfield flags, GLuint64 timeout)
{
    /* Contexts do not share objects. Subsequent commands on this stream
     * already depend on its worker, so a server wait never sleeps here. */
    cz_gl_ctx_t *c = sync_binding();
    if (flags || timeout != GL_TIMEOUT_IGNORED || !sync_find(c, name))
        sync_error(c, GL_INVALID_VALUE);
}

void glGetSynciv(GLsync name, GLenum pname, GLsizei count, GLsizei *length, GLint *values)
{
    cz_gl_ctx_t *c = sync_binding();
    gl_marker_t *m = sync_find(c, name);
    if (!m || count < 0 || (count && !values)) return sync_error(c, GL_INVALID_VALUE);
    GLint value;
    switch (pname) {
    case GL_OBJECT_TYPE: value = GL_SYNC_FENCE; break;
    case GL_SYNC_STATUS: value = m->pending || m->failed ? GL_UNSIGNALED : GL_SIGNALED; break;
    case GL_SYNC_CONDITION: value = GL_SYNC_GPU_COMMANDS_COMPLETE; break;
    case GL_SYNC_FLAGS: value = 0; break;
    default: return sync_error(c, GL_INVALID_ENUM);
    }
    if (count) *values = value;
    if (length) *length = count ? 1 : 0;
}
