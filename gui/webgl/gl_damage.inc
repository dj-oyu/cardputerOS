/* Track non-key content, not just the most recent draw. A retained
 * frame inherits earlier bounds until the next full colour clear. */
static void damage_full(cz_gl_ctx_t *c) { c->bounded = false; }

static void damage_clear(cz_gl_ctx_t *c, u16 key)
{
    c->bounded = !c->external_output;
    c->key = key;
    c->left = c->w;
    c->top = c->h;
    c->right = c->bottom = -1;
}

static inline void damage_point(cz_gl_ctx_t *c, int x, int y)
{
    c->left = CZ_MIN(c->left, x);
    c->right = CZ_MAX(c->right, x);
    c->top = CZ_MIN(c->top, y);
    c->bottom = CZ_MAX(c->bottom, y);
}

/* Private bridge for the existing colour-key compositor. Only read
 * completed context state owned by the calling thread. */
bool cz__gl_key_rect(const u16 *src, int w, int h, u16 key,
                     int *l, int *t, int *r, int *b)
{
    for (cz_gl_ctx_t *c = contexts; c; c = c->next) {
        if (c->out != src || c->classic || c->worker || c->binding != cz_thread_self() ||
            c->lost || c->failure || !c->bounded || c->external_output ||
            c->pending_clear || c->nverts || c->batch_count || c->layer_count ||
            c->key != key || c->w != w || c->h != h) continue;
        /* Conservative raster guard and 16-byte horizontal alignment. */
        *l = CZ_MAX(0, c->left - 1) & ~7;
        *r = CZ_MIN(w, (c->right + 9) & ~7);
        *t = CZ_MAX(0, c->top - 1);
        *b = CZ_MIN(h, c->bottom + 2);
        return true;
    }
    return false;
}
