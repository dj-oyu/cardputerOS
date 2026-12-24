/* CardputerOS shell: tty helpers, readline glue, sessions, command execution
 * and the session builtins (help, cd, pwd, history, env, unset, exit, source,
 * stty, true, false).                                                       */
#include <cz/appmod.h>
#include "sh_state.h"
#include <cz/services.h>
#include <cz/proc.h>

_Static_assert((int)SH_LE_NOECHO == (int)CZ_RL_NOECHO && (int)SH_LE_NOHIST == (int)CZ_RL_NOHISTORY &&
               (int)SH_LE_NOCOMPLETE == (int)CZ_RL_NOCOMPLETE, "flag mismatch");

#define LINE_MAX_LEN   1024
#define STORE_LEN      4096
#define ESC_WAIT_MS    100
#define POLL_EVERY_US  20000

static tty_state_t *states;
static int next_id = 32768;             /* above the PIDs of processes (cz/proc.h) */

/* ---- pipes ----------------------------------------------------------------- */
#define PIPE_BUF_LEN 4096
typedef struct {
    u8   buf[PIPE_BUF_LEN];
    u32  head, len;
    bool wclosed;            /* the writer ended: the reader sees EOF once empty */
    bool rclosed;            /* the reader ended: writes fail (EPIPE)            */
    cz_waitq_t wq;           /* both directions */
} sh_pipe_t;

static int pipe_write(sh_pipe_t *p, const void *data, size_t n)
{
    const u8 *d = data;
    size_t left = n;
    while (left) {
        if (p->rclosed)
            return -CZ_ECLOSED;
        if (p->len == PIPE_BUF_LEN) {
            cz_waitq_wait(&p->wq, -1);
            continue;
        }
        u32 tail = (p->head + p->len) % PIPE_BUF_LEN;
        size_t k = CZ_MIN(left, (size_t)(PIPE_BUF_LEN - p->len));
        k = CZ_MIN(k, (size_t)(PIPE_BUF_LEN - tail));
        memcpy(p->buf + tail, d, k);
        p->len += (u32)k;
        d += k;
        left -= k;
        cz_waitq_wake_all(&p->wq);
    }
    return (int)n;
}

/* >0 bytes, 0 timeout, -CZ_ECLOSED at the end of the data */
static int pipe_read(sh_pipe_t *p, void *buf, size_t n, int timeout_ms)
{
    u64 deadline = timeout_ms >= 0 ? cz_time_ms() + (u64)timeout_ms : 0;
    while (p->len == 0) {
        if (p->wclosed)
            return -CZ_ECLOSED;
        int left = -1;
        if (timeout_ms >= 0) {
            u64 now = cz_time_ms();
            if (now >= deadline)
                return 0;
            left = (int)(deadline - now);
        }
        cz_waitq_wait(&p->wq, left);
    }
    size_t k = CZ_MIN(n, (size_t)p->len);
    k = CZ_MIN(k, (size_t)(PIPE_BUF_LEN - p->head));
    memcpy(buf, p->buf + p->head, k);
    p->head = (p->head + (u32)k) % PIPE_BUF_LEN;
    p->len -= (u32)k;
    cz_waitq_wake_all(&p->wq);
    return (int)k;
}

/* ---- redirections and pipes: a tty wrapper per command ------------------------
 * Output goes to a file (>, >>), the next command's pipe, or the session's tty;
 * input comes from a file (<), the previous command's pipe, or the tty.     */
typedef struct {
    cz_tty_t   tty;
    cz_tty_t  *orig;
    cz_file_t *f;            /* > file */
    sh_pipe_t *out;          /* | next command */
    int        err;
    size_t     n;
    char       buf[1024];
    cz_file_t *in_f;         /* < file */
    sh_pipe_t *in;           /* previous command | */
} redir_tty_t;

static void redir_flush(redir_tty_t *r)
{
    if (r->n && !r->err && r->f) {
        ssize_t w = cz_write(r->f, r->buf, r->n);
        if (w < 0)
            r->err = (int)w;
        else if ((size_t)w != r->n)
            r->err = -CZ_ENOSPC;
    }
    r->n = 0;
}

static int redir_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    redir_tty_t *r = (redir_tty_t *)t;
    if (r->in)
        return pipe_read(r->in, buf, n, timeout_ms);
    if (r->in_f) {
        ssize_t g = cz_read(r->in_f, buf, n);
        return g > 0 ? (int)g : g == 0 ? -CZ_ECLOSED : (int)g;
    }
    return r->orig->read(r->orig, buf, n, timeout_ms);
}

static int redir_write(cz_tty_t *t, const void *buf, size_t n)
{
    redir_tty_t *r = (redir_tty_t *)t;
    if (r->out)
        return pipe_write(r->out, buf, n);
    if (!r->f)
        return r->orig->write(r->orig, buf, n);
    const char *p = buf;
    size_t left = n;
    while (left) {
        size_t k = sizeof(r->buf) - r->n;
        if (k > left)
            k = left;
        memcpy(r->buf + r->n, p, k);
        r->n += k;
        p += k;
        left -= k;
        if (r->n == sizeof(r->buf))
            redir_flush(r);
    }
    return r->err ? r->err : (int)n;
}

static void redir_size(cz_tty_t *t, int *cols, int *rows)
{
    cz_tty_size(((redir_tty_t *)t)->orig, cols, rows);
}

static cz_tty_t *resolve(cz_tty_t *t)
{
    while (t && t->write == redir_write)
        t = ((redir_tty_t *)t)->orig;
    return t;
}

static bool out_redirected(cz_tty_t *t)
{
    for (; t && t->write == redir_write; t = ((redir_tty_t *)t)->orig) {
        redir_tty_t *r = (redir_tty_t *)t;
        if (r->f || r->out)
            return true;
    }
    return false;
}

bool cz_shell_stdin_redirected(cz_tty_t *t)
{
    for (; t && t->write == redir_write; t = ((redir_tty_t *)t)->orig) {
        redir_tty_t *r = (redir_tty_t *)t;
        if (r->in || r->in_f)
            return true;
    }
    return false;
}

/* The next command of the pipeline has ended: stop producing output. */
static bool pipe_broken(cz_tty_t *t)
{
    for (; t && t->write == redir_write; t = ((redir_tty_t *)t)->orig) {
        redir_tty_t *r = (redir_tty_t *)t;
        if (r->out)
            return r->out->rclosed;
    }
    return false;
}

/* ---- per-tty state ---------------------------------------------------------- */
static void default_home(char *out, size_t n)
{
    strlcpy(out, cz_is_mounted("/sd") ? "/sd" : "/", n);
}

tty_state_t *sh_state_find(cz_tty_t *t)
{
    for (tty_state_t *s = states; s; s = s->next)
        if (s->tty == t)
            return s;
    return NULL;
}

/* A terminal gets LF -> CR LF, colours and full-screen output; a redirected
 * file or a tty switched to raw output (SSH exec without a pty) does not.  */
bool cz_shell_is_terminal(cz_tty_t *t) { return sh_is_terminal(t); }

bool sh_is_terminal(cz_tty_t *t)
{
    if (!t || out_redirected(t))
        return false;
    t = resolve(t);
    tty_state_t *s = sh_state_find(t);
    return !s || !s->raw_out;
}

int sh_next_pid(void) { return next_id++; }

tty_state_t *sh_state_new(cz_tty_t *t)
{
    static u32 serial;
    tty_state_t *s = cz_calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->tty = t;
    s->serial = ++serial;
    cz_mutex_init(&s->out_mx);
    s->next = states;
    states = s;
    return s;
}

tty_state_t *sh_state_get(cz_tty_t *t)
{
    t = resolve(t);
    if (!t)
        return NULL;
    tty_state_t *s = sh_state_find(t);
    if (s)
        return s;
    s = sh_state_new(t);
    if (!s)
        return NULL;
    s->id = sh_next_pid();
    default_home(s->cwd, sizeof(s->cwd));
    strlcpy(s->oldpwd, s->cwd, sizeof(s->oldpwd));
    return s;
}

void sh_vars_free(tty_state_t *s)
{
    for (sh_var_t *v = s->vars, *n; v; v = n) {
        n = v->next;
        cz_free(v->name);
        cz_free(v->value);
        cz_free(v);
    }
    s->vars = NULL;
}

void sh_state_free(tty_state_t *s)
{
    if (!s->job)
        sh_jobs_end(s);                  /* nothing touches the tty after this */
    for (tty_state_t **pp = &states; *pp; pp = &(*pp)->next) {
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    }
    sh_hist_clear(&s->hist);
    sh_vars_free(s);
    cz_free(s);
}

void cz_tty_release(cz_tty_t *t)
{
    tty_state_t *s = sh_state_find(resolve(t));
    if (!s)
        return;
    if (s->users > 0 || s->job)
        s->release_pending = true;    /* freed when the session ends */
    else
        sh_state_free(s);
}

sh_hist_t *sh_history(cz_tty_t *t)
{
    tty_state_t *s = sh_state_get(t);
    if (s && s->job)
        s = s->job->sess;                /* `history | grep x`: the session's */
    return s ? &s->hist : NULL;
}

/* ---- variables ---------------------------------------------------------------- */
static sh_var_t *var_find(tty_state_t *s, const char *name)
{
    for (sh_var_t *v = s->vars; v; v = v->next)
        if (strcmp(v->name, name) == 0)
            return v;
    return NULL;
}

int sh_var_set(tty_state_t *s, const char *name, const char *value)
{
    if (!sh_valid_name(name, strlen(name)) && !(name[0] >= '0' && name[0] <= '9' && !name[1]))
        return -CZ_EINVAL;
    char *nv = strdup(value ? value : "");
    if (!nv)
        return -CZ_ENOMEM;
    sh_var_t *v = var_find(s, name);
    if (v) {
        cz_free(v->value);
        v->value = nv;
        return 0;
    }
    v = cz_calloc(1, sizeof(*v));
    if (!v || !(v->name = strdup(name))) {
        cz_free(v);
        cz_free(nv);
        return -CZ_ENOMEM;
    }
    v->value = nv;
    v->next = s->vars;
    s->vars = v;
    return 0;
}

static void var_unset(tty_state_t *s, const char *name)
{
    for (sh_var_t **pp = &s->vars; *pp; pp = &(*pp)->next) {
        sh_var_t *v = *pp;
        if (strcmp(v->name, name) == 0) {
            *pp = v->next;
            cz_free(v->name);
            cz_free(v->value);
            cz_free(v);
            return;
        }
    }
}

static const char *var_lookup(tty_state_t *s, const char *name, char *tmp, size_t tmplen)
{
    sh_var_t *v = var_find(s, name);
    if (v)
        return v->value;
    if (!strcmp(name, "?")) {
        snprintf(tmp, tmplen, "%d", s->status);
        return tmp;
    }
    if (!strcmp(name, "!")) {
        if (!s->last_bg)
            return NULL;
        snprintf(tmp, tmplen, "%d", s->last_bg);
        return tmp;
    }
    if (!strcmp(name, "$")) {
        snprintf(tmp, tmplen, "%d", s->id);
        return tmp;
    }
    if (!strcmp(name, "PWD"))
        return s->cwd;
    if (!strcmp(name, "OLDPWD"))
        return s->oldpwd;
    if (!strcmp(name, "HOME")) {
        default_home(tmp, tmplen);
        return tmp;
    }
    if (!strcmp(name, "USER"))
        return cz_setting_get("system.user", "user");
    if (!strcmp(name, "HOSTNAME"))
        return cz_setting_get("system.hostname", "cardputer");
    return NULL;
}

static const char *parse_lookup(void *ctx, const char *name, char *tmp, size_t tmplen)
{
    return var_lookup(ctx, name, tmp, tmplen);
}

const char *cz_shell_getvar(cz_tty_t *tty, const char *name)
{
    tty_state_t *s = sh_state_find(resolve(tty));
    if (!s)
        return NULL;
    sh_var_t *v = var_find(s, name);
    if (v)
        return v->value;
    if (!strcmp(name, "PWD"))
        return s->cwd;
    return NULL;
}

int cz_shell_setvar(cz_tty_t *tty, const char *name, const char *value)
{
    tty_state_t *s = sh_state_get(tty);
    if (!s)
        return -CZ_ENOMEM;
    if (!value) {
        var_unset(s, name);
        return 0;
    }
    return sh_var_set(s, name, value);
}

/* ---- output helpers -------------------------------------------------------------- */
int cz_tty_set_onlcr(cz_tty_t *t, bool on)
{
    t = resolve(t);
    if (!t)
        return -CZ_EINVAL;
    tty_state_t *s = sh_state_find(t);
    if (!s && on)
        return 0;                 /* the default, no state needed */
    if (!s && !(s = sh_state_get(t)))
        return -CZ_ENOMEM;
    s->raw_out = !on;
    return 0;
}

int cz_tty_write(cz_tty_t *t, const void *buf, size_t n)
{
    if (!t || !t->write)
        return -CZ_EINVAL;
    if (!sh_is_terminal(t))
        return t->write(t, buf, n);
    /* terminal: LF -> CR LF */
    const char *s = buf;
    char out[512];
    size_t o = 0;
    int r = 0;
    for (size_t i = 0; i < n; i++) {
        if (o >= sizeof(out) - 2) {
            r = t->write(t, out, o);
            if (r < 0)
                return r;
            o = 0;
        }
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r'))
            out[o++] = '\r';
        out[o++] = s[i];
    }
    if (o) {
        r = t->write(t, out, o);
        if (r < 0)
            return r;
    }
    return (int)n;
}

int cz_tty_vprintf(cz_tty_t *t, const char *fmt, va_list ap)
{
    char buf[256];
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n < 0) {
        va_end(ap2);
        return n;
    }
    if ((size_t)n < sizeof(buf)) {
        va_end(ap2);
        return cz_tty_write(t, buf, (size_t)n);
    }
    char *big = cz_malloc((size_t)n + 1);
    if (!big) {
        va_end(ap2);
        return cz_tty_write(t, buf, sizeof(buf) - 1);
    }
    vsnprintf(big, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    int r = cz_tty_write(t, big, (size_t)n);
    cz_free(big);
    return r;
}

int cz_tty_printf(cz_tty_t *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = cz_tty_vprintf(t, fmt, ap);
    va_end(ap);
    return r;
}

int cz_tty_puts(cz_tty_t *t, const char *s)
{
    return cz_tty_write(t, s, strlen(s));
}

void cz_tty_size(cz_tty_t *t, int *cols, int *rows)
{
    int c = 0, r = 0;
    cz_tty_t *base = resolve(t);
    tty_state_t *s = base ? sh_state_find(base) : NULL;
    if (base && base->get_size)
        base->get_size(base, &c, &r);
    if (s && s->cols)
        c = s->cols;
    if (s && s->rows)
        r = s->rows;
    *cols = (c >= 10 && c <= 1000) ? c : 80;
    *rows = (r >= 3 && r <= 500) ? r : 24;
}

/* ---- input --------------------------------------------------------------------- */
static int tty_rd(tty_state_t *s, void *buf, size_t n, int timeout_ms, bool poll)
{
    return s->job ? sh_job_read(s->job, buf, n, timeout_ms, poll) : s->tty->read(s->tty, buf, n, timeout_ms);
}

static void in_append(tty_state_t *s, const u8 *p, size_t n)
{
    if (s->in_pos) {
        memmove(s->in, s->in + s->in_pos, s->in_len - s->in_pos);
        s->in_len -= s->in_pos;
        s->in_pos = 0;
    }
    n = CZ_MIN(n, sizeof(s->in) - s->in_len);
    memcpy(s->in + s->in_len, p, n);
    s->in_len += n;
}

void sh_unread(tty_state_t *s, const void *buf, size_t n)
{
    size_t have = s->in_len - s->in_pos;
    n = CZ_MIN(n, sizeof(s->in));
    have = CZ_MIN(have, sizeof(s->in) - n);
    memmove(s->in + n, s->in + s->in_pos, have);
    memcpy(s->in, buf, n);
    s->in_pos = 0;
    s->in_len = n + have;
}

static int getc_st(tty_state_t *s, int timeout_ms)
{
    if (s->in_pos == s->in_len) {
        if (s->closed)
            return -CZ_ECLOSED;
        u8 tmp[256];                     /* another thread may queue input while this one waits */
        int r = tty_rd(s, tmp, sizeof(tmp), timeout_ms, false);
        if (r > 0) {
            in_append(s, tmp, (size_t)r);
        } else if (r < 0) {
            s->closed = true;
            if (s->in_pos == s->in_len)
                return -CZ_ECLOSED;
        } else if (s->in_pos == s->in_len) {
            return -CZ_ETIMEDOUT;
        }
    }
    return s->in[s->in_pos++];
}

static int getkey_st(tty_state_t *s, int timeout_ms)
{
    u64 deadline = timeout_ms < 0 ? 0 : cz_time_ms() + (u64)timeout_ms;
    for (;;) {
        bool pending = sh_keydec_pending(&s->dec);
        int wait;
        if (pending) {
            wait = ESC_WAIT_MS;
        } else if (timeout_ms < 0) {
            wait = -1;
        } else {
            u64 now = cz_time_ms();
            wait = now >= deadline ? 0 : (int)(deadline - now);
        }
        int c = getc_st(s, wait);
        if (c == -CZ_ETIMEDOUT) {
            if (pending) {
                int k = sh_keydec_flush(&s->dec);
                if (k != SH_KEY_NONE)
                    return k;
                continue;
            }
            if (timeout_ms < 0) {        /* tty returned early: don't spin */
                cz_sleep_ms(10);
                continue;
            }
            if (s->job && cz_time_ms() < deadline)
                continue;                /* the job was stopped or moved meanwhile */
            return -CZ_ETIMEDOUT;
        }
        if (c < 0)
            return c;
        int k = sh_keydec_feed(&s->dec, c);
        if (k != SH_KEY_NONE)
            return k;
    }
}

/* The command reads keys itself: Ctrl+Z is input, not a request to stop. */
static tty_state_t *raw_state(cz_tty_t *t)
{
    tty_state_t *s = sh_state_get(t);
    if (s && s->job)
        s->job->raw = true;
    return s;
}

int cz_tty_getc(cz_tty_t *t, int timeout_ms)
{
    tty_state_t *s = raw_state(t);
    return s ? getc_st(s, timeout_ms) : -CZ_ENOMEM;
}

static int read_raw_st(tty_state_t *s, void *buf, size_t n, int timeout_ms)
{
    if (!n)
        return 0;
    for (;;) {
        if (s->in_pos < s->in_len) {             /* type-ahead first */
            size_t k = CZ_MIN(s->in_len - s->in_pos, n);
            memcpy(buf, s->in + s->in_pos, k);
            s->in_pos += k;
            return (int)k;
        }
        if (s->closed)
            return -CZ_ECLOSED;
        int r = tty_rd(s, buf, n, timeout_ms, false);
        if (r < 0) {
            s->closed = true;
            return -CZ_ECLOSED;
        }
        if (r || s->in_pos == s->in_len)
            return r;
    }
}

int cz_tty_read_raw(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    tty_state_t *s = raw_state(t);
    return s ? read_raw_st(s, buf, n, timeout_ms) : -CZ_ENOMEM;
}

int cz_tty_getkey(cz_tty_t *t, int timeout_ms)
{
    tty_state_t *s = raw_state(t);
    return s ? getkey_st(s, timeout_ms) : -CZ_ENOMEM;
}

/* Handles the Ctrl+C and Ctrl+Z in p[0..n): input typed before them is
 * dropped.  Returns the offset of the first byte to keep. */
static size_t take_signals(tty_state_t *s, const u8 *p, size_t n)
{
    size_t keep = 0;
    bool can_stop = sh_job_can_stop(s->job);
    for (size_t i = 0; i < n; i++) {
        if (p[i] == CZ_TTY_CTRL('c')) {
            s->interrupted = true;
        } else if (p[i] == CZ_TTY_CTRL('z') && can_stop) {
            s->job->stop_req = true;
            s->job->why = NULL;
        } else {
            continue;
        }
        keep = i + 1;
        sh_keydec_reset(&s->dec);
    }
    return keep;
}

void sh_poll_input(tty_state_t *s, int timeout_ms)
{
    /* a Ctrl+C already queued (same packet as the command line) counts too */
    size_t k = take_signals(s, s->in + s->in_pos, s->in_len - s->in_pos);
    if (k) {
        s->in_pos += k;
    } else if (s->closed) {
        s->interrupted = true;
    } else {
        u8 tmp[64];
        int r = tty_rd(s, tmp, sizeof(tmp), timeout_ms, true);
        if (r < 0) {
            s->closed = true;
            s->interrupted = true;
        } else if (r > 0) {
            k = take_signals(s, tmp, (size_t)r);
            if (k)
                s->in_pos = s->in_len = 0;
            in_append(s, tmp + k, (size_t)r - k);
        }
    }
    if (s->job)
        sh_job_stop_point(s->job);
}

void cz_shell_watch_input(cz_tty_t *t, void (*ready)(void *), void *arg)
{
    t = resolve(t);
    cz_irqflags_t flags = cz_irq_save();
    t->input_arg = arg;
    t->input_ready = ready;
    cz_irq_restore(flags);
    tty_state_t *s = sh_state_find(t);
    if (ready && s && s->job)
        sh_job_watch(s->job);           /* what is typed arrives at the session's tty */
}

bool cz_shell_check_input(cz_tty_t *t)
{
    tty_state_t *s = sh_state_get(t);
    if (!s) return false;
    if (!s->interrupted) sh_poll_input(s, 0);
    return s->interrupted;
}

bool cz_shell_interrupted(cz_tty_t *t)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return false;
    if (cz_proc_stopping())           /* kill */
        s->interrupted = true;
    if (s->job) {
        if (s->job->stop_req)
            sh_job_stop_point(s->job);
        if (s->job->killed)
            s->interrupted = true;
    }
    if (s->interrupted || pipe_broken(t))
        return true;
    u64 now = cz_time_us();
    if (s->last_poll_us && now - s->last_poll_us < POLL_EVERY_US)
        return false;
    s->last_poll_us = now;
    cz_yield();
    sh_poll_input(s, 0);
    return s->interrupted;
}

bool cz_shell_sleep(cz_tty_t *t, int ms)
{
    tty_state_t *s = sh_state_get(t);
    if (!s) {
        cz_sleep_ms((u32)ms);
        return false;
    }
    u64 deadline = cz_time_ms() + (u64)(ms > 0 ? ms : 0);
    while (!s->interrupted) {
        u64 now = cz_time_ms();
        if (now >= deadline)
            break;
        int left = (int)(deadline - now);
        if (s->in_len - s->in_pos >= sizeof(s->in) - 64) {
            cz_sleep_ms((u32)CZ_MIN(left, 50));      /* type-ahead full */
            sh_poll_input(s, 0);
            continue;
        }
        sh_poll_input(s, left);
    }
    return s->interrupted;
}

bool cz_shell_background(cz_tty_t *t)
{
    tty_state_t *s = sh_state_find(resolve(t));
    return s && s->job && !s->job->fg;
}

bool cz_shell_suspend(cz_tty_t *t)
{
    tty_state_t *s = sh_state_find(resolve(t));
    if (!s || !sh_job_can_stop(s->job))
        return false;
    sh_job_stop(s->job, s->job->fg ? NULL : "tty output");
    return true;
}

/* ---- readline -------------------------------------------------------------------- */
static void le_write(void *ctx, const char *s, size_t n)
{
    cz_tty_t *t = ctx;
    t->write(t, s, n);
}

/* All commands: the built-in ones by name, then those of the user apps. */
static const cz_shell_cmd_t *sh_cmd_next(const cz_shell_cmd_t *c)
{
    if (!c)
        return __shell_cmd_start;               /* never empty: this file has some */
    if (c >= __shell_cmd_start && c < __shell_cmd_end)
        return c + 1 < __shell_cmd_end ? c + 1 : cz_appmod_cmd(0);
    for (int i = 0;; i++) {
        const cz_shell_cmd_t *a = cz_appmod_cmd(i);
        if (!a || a == c)
            return a ? cz_appmod_cmd(i + 1) : NULL;
    }
}

static void shell_complete(void *ctx, const char *word, bool cmdpos, sh_compl_t *out)
{
    cz_tty_t *t = ctx;
    size_t wl = strlen(word);
    if (cmdpos && !strchr(word, '/')) {
        for (const cz_shell_cmd_t *c = sh_cmd_next(NULL); c; c = sh_cmd_next(c))
            if (c->name && strncmp(c->name, word, wl) == 0)
                sh_compl_add(out, c->name);
        return;
    }
    if (!sh_have_vfs())
        return;
    const char *slash = strrchr(word, '/');
    char dirpart[SH_PATH_MAX];
    const char *prefix = word;
    dirpart[0] = 0;
    if (slash) {
        size_t dl = (size_t)(slash - word) + 1;
        if (dl >= sizeof(dirpart))
            return;
        memcpy(dirpart, word, dl);
        dirpart[dl] = 0;
        prefix = slash + 1;
    }
    char abs[SH_PATH_MAX];
    if (cz_shell_path(t, dirpart[0] ? dirpart : ".", abs, sizeof(abs)) < 0)
        return;
    cz_dir_t *d;
    if (cz_opendir(abs, &d) < 0)
        return;
    cz_dirent_t *ent = cz_malloc(sizeof(*ent));
    char *cand = cz_malloc(2 * SH_PATH_MAX);
    size_t pl = strlen(prefix);
    while (ent && cand && cz_readdir(d, ent) == 1) {
        if (strncmp(ent->name, prefix, pl) != 0)
            continue;
        if (ent->name[0] == '.' && prefix[0] != '.')
            continue;
        snprintf(cand, 2 * SH_PATH_MAX, "%s%s%s", dirpart, ent->name, ent->is_dir ? "/" : "");
        if (sh_compl_add(out, cand) < 0)
            break;
    }
    cz_free(cand);
    cz_free(ent);
    cz_closedir(d);
}

#ifdef CZ_IME_SKK
bool cz_tty_noecho(cz_tty_t *t)
{
    tty_state_t *s = sh_state_find(t);
    return s && (s->noecho || sh_jobs_noecho(s));
}
#endif

int cz_tty_readline_ex(cz_tty_t *t, const char *prompt, char *buf, size_t len, int flags)
{
    if (!t || !buf || len < 2)
        return -1;
    t = resolve(t);
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return -1;
    int cols, rows;
    cz_tty_size(t, &cols, &rows);
    sh_ledit_t *e = cz_malloc(sizeof(*e));
    if (!e)
        return -1;
    sh_ledit_init(e, buf, len, prompt, cols, flags, &s->hist, le_write, t);
    if (!(flags & CZ_RL_NOCOMPLETE)) {
        e->complete = shell_complete;
        e->cctx = t;
    }
#ifdef CZ_IME_SKK
    s->noecho = (flags & CZ_RL_NOECHO) != 0;
#endif
    if (s->job)
        s->job->raw = true;
    /* out_mx: output of background jobs goes above the line being edited */
    cz_mutex_lock(&s->out_mx);
    if (!s->job)
        s->rl = e;
    sh_ledit_start(e);
    cz_mutex_unlock(&s->out_mx);
    int r;
    for (;;) {
        int k = getkey_st(s, -1);
        if (k < 0) {
            r = -1;
            break;
        }
        cz_tty_size(t, &cols, &rows);        /* the terminal window may have been resized */
        cz_mutex_lock(&s->out_mx);
        sh_ledit_resize(e, cols);
        int st = sh_ledit_feed(e, k);
        if (st != SH_LE_MORE)
            s->rl = NULL;
        cz_mutex_unlock(&s->out_mx);
        if (st == SH_LE_DONE) {
            r = (int)e->len;
            break;
        }
        if (st == SH_LE_EOF) {
            r = -1;
            break;
        }
        if (st == SH_LE_INTR) {
            r = CZ_RL_INTERRUPTED;
            break;
        }
    }
    cz_mutex_lock(&s->out_mx);               /* a job may be redrawing it */
    s->rl = NULL;
    cz_mutex_unlock(&s->out_mx);
    sh_ledit_done(e);
#ifdef CZ_IME_SKK
    s->noecho = false;
#endif
    cz_free(e);
    return r;
}

int cz_tty_readline(cz_tty_t *t, const char *prompt, char *buf, size_t len)
{
    int r = cz_tty_readline_ex(t, prompt, buf, len, 0);
    return r == CZ_RL_INTERRUPTED ? 0 : r;
}

/* ---- misc helpers ------------------------------------------------------------------ */
bool sh_have_vfs(void)
{
    return cz_open && cz_read && cz_close && cz_opendir && cz_readdir && cz_closedir && cz_stat;
}

bool sh_vfs_check(cz_tty_t *t, const char *cmd)
{
    if (sh_have_vfs())
        return true;
    cz_tty_printf(t, "%s: no filesystem available\n", cmd);
    return false;
}

const char *sh_strerror(int err)
{
    switch (err < 0 ? -err : err) {
    case 0: return "Success";
    case CZ_EPERM: return "Operation not permitted";
    case CZ_ENOENT: return "No such file or directory";
    case CZ_EIO: return "I/O error";
    case CZ_EAGAIN: return "Try again";
    case CZ_ENOMEM: return "Out of memory";
    case CZ_EBUSY: return "Device or resource busy";
    case CZ_EEXIST: return "File exists";
    case CZ_ENODEV: return "No such device";
    case CZ_ENOTDIR: return "Not a directory";
    case CZ_EISDIR: return "Is a directory";
    case CZ_EINVAL: return "Invalid argument";
    case CZ_ENOSPC: return "No space left on device";
    case CZ_ENOSYS: return "Not implemented";
    case CZ_ETIMEDOUT: return "Timed out";
    case CZ_ECONNREFUSED: return "Connection refused";
    case CZ_ECONNRESET: return "Connection reset";
    case CZ_ENOTCONN: return "Not connected";
    case CZ_EHOSTUNREACH: return "Host unreachable";
    case CZ_ECLOSED: return "Closed";
    case CZ_EPROTO: return "Protocol error";
    case CZ_EAUTH: return "Authentication failed";
    case 39: return "Directory not empty";
    case 18: return "Cross-device link";
    case 30: return "Read-only file system";
    case 13: return "Permission denied";
    case 24: return "Too many open files";
    case 36: return "File name too long";
    default: return "Error";
    }
}

int cz_shell_error(cz_tty_t *tty, const char *cmd, const char *what, int err)
{
    if (what && *what)
        cz_tty_printf(tty, "%s: %s: %s\n", cmd, what, sh_strerror(err));
    else
        cz_tty_printf(tty, "%s: %s\n", cmd, sh_strerror(err));
    return 1;
}

void sh_human(u64 b, char out[16])
{
    static const char units[] = "BKMGT";
    int u = 0;
    u64 scaled10 = b * 10;
    while (scaled10 >= 10240 && u < 4) {
        scaled10 /= 1024;
        u++;
    }
    if (u == 0)
        snprintf(out, 16, "%llu B", (unsigned long long)b);
    else if (scaled10 < 100)
        snprintf(out, 16, "%llu.%llu %ciB", (unsigned long long)(scaled10 / 10),
                 (unsigned long long)(scaled10 % 10), units[u]);
    else
        snprintf(out, 16, "%llu %ciB", (unsigned long long)((scaled10 + 5) / 10), units[u]);
}

int sh_getopt(cz_tty_t *t, int argc, char **argv, const char *spec, sh_opt_t *o)
{
    memset(o, 0, sizeof(*o));
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || a[1] == 0)
            break;
        if (a[1] == '-' && a[2] == 0) {
            i++;
            break;
        }
        for (int j = 1; a[j]; j++) {
            unsigned char c = (unsigned char)a[j];
            const char *sp = c < 128 && c != ':' ? strchr(spec, c) : NULL;
            if (!sp) {
                cz_tty_printf(t, "%s: unknown option -%c\n", argv[0], c);
                return -1;
            }
            o->on[c] = true;
            if (sp[1] == ':') {
                if (a[j + 1]) {
                    o->arg[c] = a + j + 1;
                } else if (i + 1 < argc) {
                    o->arg[c] = argv[++i];
                } else {
                    cz_tty_printf(t, "%s: option -%c needs an argument\n", argv[0], c);
                    return -1;
                }
                break;
            }
        }
    }
    return i;
}

int sh_read_file(const char *path, size_t max, char **data, size_t *len)
{
    if (!sh_have_vfs())
        return -CZ_ENOSYS;
    cz_file_t *f;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r < 0)
        return r;
    size_t cap = 1024, n = 0;
    char *buf = cz_malloc(cap + 1);
    if (!buf) {
        cz_close(f);
        return -CZ_ENOMEM;
    }
    for (;;) {
        if (n == cap) {
            if (cap >= max) {
                cz_free(buf);
                cz_close(f);
                return -CZ_ENOMEM;
            }
            size_t nc = cap * 2 > max ? max : cap * 2;
            char *nb = cz_realloc(buf, nc + 1);
            if (!nb) {
                cz_free(buf);
                cz_close(f);
                return -CZ_ENOMEM;
            }
            buf = nb;
            cap = nc;
        }
        ssize_t got = cz_read(f, buf + n, cap - n);
        if (got < 0) {
            cz_free(buf);
            cz_close(f);
            return (int)got;
        }
        if (got == 0)
            break;
        n += (size_t)got;
    }
    cz_close(f);
    buf[n] = 0;
    *data = buf;
    if (len)
        *len = n;
    return 0;
}

/* ---- sessions / execution -------------------------------------------------------- */
const cz_shell_cmd_t *cz_shell_find(const char *name)
{
    if (!name)
        return NULL;
    for (const cz_shell_cmd_t *c = sh_cmd_next(NULL); c; c = sh_cmd_next(c))
        if (c->name && c->fn && strcmp(c->name, name) == 0)
            return c;
    return NULL;
}

const char *cz_shell_cwd(cz_tty_t *tty)
{
    tty_state_t *s = sh_state_find(resolve(tty));
    if (s)
        return s->cwd;
    return cz_is_mounted("/sd") ? "/sd" : "/";
}

int cz_shell_path(cz_tty_t *tty, const char *path, char *out, size_t outlen)
{
    return sh_path_join(out, outlen, cz_shell_cwd(tty), path) < 0 ? -CZ_EINVAL : 0;
}

/* ---- wildcards ------------------------------------------------------------------ */
#define GLOB_MAX 2048            /* words one command line may expand to */

typedef struct {
    char **v;
    int    n, cap;
    bool   overflow;
} glist_t;

static bool gl_add(glist_t *g, const char *a, const char *b)
{
    if (g->n >= GLOB_MAX) {
        g->overflow = true;
        return false;
    }
    if (g->n == g->cap) {
        int nc = g->cap ? g->cap * 2 : 32;
        char **nv = cz_realloc(g->v, (size_t)nc * sizeof(char *));
        if (!nv) {
            g->overflow = true;
            return false;
        }
        g->v = nv;
        g->cap = nc;
    }
    size_t la = strlen(a), lb = b ? strlen(b) : 0;
    char *w = cz_malloc(la + lb + 1);
    if (!w) {
        g->overflow = true;
        return false;
    }
    memcpy(w, a, la);
    memcpy(w + la, b, lb);
    w[la + lb] = 0;
    g->v[g->n++] = w;
    return true;
}

static void gl_free(glist_t *g)
{
    for (int i = 0; i < g->n; i++)
        cz_free(g->v[i]);
    cz_free(g->v);
    memset(g, 0, sizeof(*g));
}

static int cmp_word(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* disp: what the user typed so far (relative stays relative), real: the
 * directory it names, rest: the remaining marked pattern. */
static void glob_walk(const char *disp, const char *real, const char *rest, glist_t *out, int depth)
{
    if (depth > 16 || out->overflow)
        return;
    const char *slash = strchr(rest, '/');
    size_t cl = slash ? (size_t)(slash - rest) : strlen(rest);
    const char *after = slash ? slash + 1 : NULL;
    char comp[256];
    if (cl >= sizeof(comp))
        return;
    memcpy(comp, rest, cl);
    comp[cl] = 0;
    char *nd = cz_malloc(2 * SH_PATH_MAX), *nr = nd + SH_PATH_MAX;
    if (!nd)
        return;
    if (!sh_has_glob(comp)) {
        sh_glob_strip(comp);
        snprintf(nd, SH_PATH_MAX, "%s%s%s", disp, comp, after ? "/" : "");
        snprintf(nr, SH_PATH_MAX, "%s%s%s", real, real[strlen(real) - 1] == '/' ? "" : "/", comp);
        if (after && *after) {
            glob_walk(nd, nr, after, out, depth + 1);
        } else {
            cz_stat_t st;
            if (cz_stat(nr, &st) == 0 && (!after || st.is_dir))
                gl_add(out, nd, NULL);
        }
        cz_free(nd);
        return;
    }
    cz_dir_t *d;
    if (cz_opendir(real, &d) < 0) {
        cz_free(nd);
        return;
    }
    cz_dirent_t *e = cz_malloc(sizeof(*e));
    while (e && cz_readdir(d, e) == 1 && !out->overflow) {
        if (!sh_glob_match(comp, e->name))
            continue;
        if (after && !e->is_dir)
            continue;
        snprintf(nd, SH_PATH_MAX, "%s%s%s", disp, e->name, after ? "/" : "");
        if (after && *after) {
            snprintf(nr, SH_PATH_MAX, "%s%s%s", real, real[strlen(real) - 1] == '/' ? "" : "/", e->name);
            glob_walk(nd, nr, after, out, depth + 1);
        } else {
            gl_add(out, nd, NULL);
        }
    }
    cz_free(e);
    cz_closedir(d);
    cz_free(nd);
}

/* Adds the matches of the marked word w (sorted), or w itself without marks
 * when nothing matches (like sh). */
static void glob_word(tty_state_t *s, const char *w, glist_t *out)
{
    int n0 = out->n;
    if (sh_have_vfs()) {
        if (w[0] == '/')
            glob_walk("/", "/", w + 1, out, 0);
        else
            glob_walk("", s->cwd, w, out, 0);
    }
    if (out->n > n0) {
        qsort(out->v + n0, (size_t)(out->n - n0), sizeof(char *), cmp_word);
        return;
    }
    if (gl_add(out, w, NULL))
        sh_glob_strip(out->v[out->n - 1]);
}

/* A command alone in the background may have an entry of its own that runs on
 * the job's stack (CZ_SHELL_CMD_JOB). */
cz_shell_fn sh_cmd_fn(tty_state_t *s, const cz_shell_cmd_t *cmd)
{
    const cz_shell_job_t *spec = s && s->job ? s->job->spec : NULL;
    return spec && sh_job_spec(cmd) == spec ? spec->run : cmd->fn;
}

/* The entry for the job `text`, or NULL. */
const cz_shell_job_t *sh_text_spec(tty_state_t *s, const char *text)
{
    const cz_shell_job_t *spec = NULL;
    const char *err = NULL;
    sh_cmd_t *c = cz_malloc(sizeof(*c));
    char *store = cz_malloc(STORE_LEN);
    if (c && store && sh_parse_next_ex(&text, c, store, STORE_LEN, parse_lookup, s, &err, SH_PARSE_GLOB) == 1 &&
        c->sep == SH_SEP_END && c->argc > c->nassign) {
        int i = c->nassign;
        if (!strcmp(c->argv[i], "nohup") && i + 1 < c->argc)
            i++;
        const cz_shell_cmd_t *cmd = cz_shell_find(c->argv[i]);
        spec = cmd ? sh_job_spec(cmd) : NULL;
    }
    cz_free(store);
    cz_free(c);
    return spec;
}

/* ---- running commands ------------------------------------------------------------- */
static redir_tty_t *new_io(cz_tty_t *t)
{
    redir_tty_t *rt = cz_calloc(1, sizeof(*rt));
    if (rt) {
        rt->tty.read = redir_read;
        rt->tty.write = redir_write;
        rt->tty.get_size = redir_size;
        rt->orig = t;
    }
    return rt;
}

/* Runs one command.  in / out: pipes of a pipeline (NULL = the tty);
 * stage: part of a pipeline (the pipeline owns the interrupt flag). */
static int run_cmd(tty_state_t *s, cz_tty_t *t, sh_cmd_t *c, sh_pipe_t *in, sh_pipe_t *out, bool stage)
{
    for (int i = 0; i < c->nassign; i++) {
        sh_glob_strip(c->argv[i]);
        char *eq = strchr(c->argv[i], '=');
        *eq = 0;
        sh_var_set(s, c->argv[i], eq + 1);
    }
    if (c->redir_path)
        sh_glob_strip(c->redir_path);
    if (c->in_path)
        sh_glob_strip(c->in_path);
    if (c->argc == c->nassign)
        return 0;
    char **argv = c->argv + c->nassign;
    int argc = c->argc - c->nassign;
    glist_t g = { 0 };
    bool globbed = false;
    for (int i = 0; i < argc; i++)
        if (sh_has_glob(argv[i]))
            globbed = true;
    if (globbed) {
        for (int i = 0; i < argc && !g.overflow; i++) {
            if (sh_has_glob(argv[i]))
                glob_word(s, argv[i], &g);
            else
                gl_add(&g, argv[i], NULL);
        }
        if (g.overflow || !gl_add(&g, "", NULL)) {
            gl_free(&g);
            cz_tty_printf(t, "sh: too many file names (more than %d)\n", GLOB_MAX);
            return 1;
        }
        g.n--;                                  /* argv[argc] = NULL below */
        cz_free(g.v[g.n]);
        g.v[g.n] = NULL;
        argv = g.v;
        argc = g.n;
    }
    int rc;
    const cz_shell_cmd_t *cmd = cz_shell_find(argv[0]);
    if (!cmd) {
        cz_tty_printf(t, "%s: command not found\n", argv[0]);
        gl_free(&g);
        return 127;
    }
    cz_tty_t *io = t;
    redir_tty_t *rt = NULL;
    if (c->redir || c->in_path || in || out) {
        rt = new_io(t);
        if (!rt) {
            gl_free(&g);
            return cz_shell_error(t, "sh", NULL, -CZ_ENOMEM);
        }
        rt->in = in;
        rt->out = out;
        io = &rt->tty;
    }
    if (c->in_path) {
        char path[SH_PATH_MAX];
        int r = !sh_vfs_check(t, "sh") ? -CZ_ENODEV
              : cz_shell_path(t, c->in_path, path, sizeof(path)) < 0 ? -CZ_EINVAL
              : cz_open(path, CZ_O_RDONLY, &rt->in_f);
        if (r < 0) {
            rc = cz_shell_error(t, "sh", c->in_path, r);
            goto done;
        }
        rt->in = NULL;                          /* < wins over the pipe, as in sh */
    }
    if (c->redir) {
        char path[SH_PATH_MAX];
        int r = !sh_vfs_check(t, "sh") ? -CZ_ENODEV
              : cz_shell_path(t, c->redir_path, path, sizeof(path)) < 0 ? -CZ_EINVAL : 0;
        if (r == 0) {
            int fl = CZ_O_WRONLY | CZ_O_CREAT | (c->redir == SH_REDIR_APPEND ? CZ_O_APPEND : CZ_O_TRUNC);
            r = cz_open(path, fl, &rt->f);
        }
        if (r < 0) {
            rc = cz_shell_error(t, "sh", c->redir_path, r);
            goto done;
        }
        if (c->redir == SH_REDIR_APPEND && cz_seek)
            cz_seek(rt->f, 0, CZ_SEEK_END);
        rt->out = NULL;                         /* > wins over the pipe */
    }
    if (!stage) {
        s->interrupted = false;
        s->last_poll_us = 0;
    }
    rc = sh_cmd_fn(s, cmd)(io, argc, argv);
    if (rt && rt->f) {
        redir_flush(rt);
        int cr = cz_close(rt->f);
        rt->f = NULL;
        if (!rt->err && cr < 0)
            rt->err = cr;
        if (rt->err) {
            cz_shell_error(t, argv[0], c->redir_path, rt->err);
            if (!rc)
                rc = 1;
        }
    }
    if (!stage) {
        if (s->interrupted && rc == 0)
            rc = 130;
        s->interrupted = false;
    }
done:
    if (rt) {
        if (rt->f)
            cz_close(rt->f);
        if (rt->in_f)
            cz_close(rt->in_f);
        cz_free(rt);
    }
    gl_free(&g);
    return rc;
}

/* ---- pipelines: every command but the last runs in its own thread ------------------ */
#define PIPE_MAX_STAGES  8
#define PIPE_STAGE_STACK (64 * 1024)

typedef struct {
    tty_state_t *s;
    cz_tty_t    *t;
    sh_cmd_t     cmd;
    char        *store;
    sh_pipe_t   *in, *out;
    int          status;
    int         *running;
    cz_waitq_t  *done;
} stage_t;

static void stage_end(stage_t *st)
{
    if (st->out) {
        st->out->wclosed = true;
        cz_waitq_wake_all(&st->out->wq);
    }
    if (st->in) {
        st->in->rclosed = true;
        cz_waitq_wake_all(&st->in->wq);
    }
    (*st->running)--;
    cz_waitq_wake_all(st->done);
}

static void stage_main(void *arg)
{
    stage_t *st = arg;
    st->status = run_cmd(st->s, st->t, &st->cmd, st->in, st->out, true);
    stage_end(st);
}

static int run_pipeline(tty_state_t *s, cz_tty_t *t, stage_t *st, int n)
{
    sh_pipe_t *pipes = cz_calloc((size_t)(n - 1), sizeof(sh_pipe_t));
    if (!pipes)
        return cz_shell_error(t, "sh", NULL, -CZ_ENOMEM);
    cz_waitq_t done;
    cz_waitq_init(&done);
    int running = 0;
    for (int i = 0; i < n - 1; i++)
        cz_waitq_init(&pipes[i].wq);
    s->interrupted = false;
    s->last_poll_us = 0;
    for (int i = 0; i < n; i++) {
        st[i].s = s;
        st[i].t = t;
        st[i].in = i ? &pipes[i - 1] : NULL;
        st[i].out = i < n - 1 ? &pipes[i] : NULL;
        st[i].running = &running;
        st[i].done = &done;
        st[i].status = 0;
    }
    for (int i = 0; i < n - 1; i++) {
        running++;
        if (!cz_proc_thread_create("sh-pipe", stage_main, &st[i], PIPE_STAGE_STACK, CZ_PRIO_NORMAL)) {
            cz_tty_printf(t, "sh: %s: cannot start (out of memory)\n", st[i].cmd.argv[0]);
            st[i].status = 1;
            stage_end(&st[i]);
        }
    }
    running++;
    int rc = run_cmd(s, t, &st[n - 1].cmd, st[n - 1].in, NULL, true);
    stage_end(&st[n - 1]);
    while (running > 0)
        cz_waitq_wait(&done, -1);
    if (s->interrupted && rc == 0)
        rc = 130;
    s->interrupted = false;
    cz_free(pipes);
    return rc;
}

/* Commands that work on the session itself: they never run as a job of their
 * own in the foreground (alone; in a pipeline they work on the job's copy). */
static bool is_session_cmd(const sh_cmd_t *c)
{
    static const char *const names[] = {
        "bg", "cd", "disown", "echo", "env", "exit", "export", "false", "fg", "help", "history", "jobs",
        "kill", "logs", "pwd", "source", "stty", "true", "unset", "wait",
    };
    if (c->argc == c->nassign)
        return true;                            /* NAME=value, or nothing */
    for (size_t i = 0; i < CZ_ARRAY_SIZE(names); i++)
        if (!strcmp(c->argv[c->nassign], names[i]))
            return true;
    return false;
}

int cz_shell_exec(cz_tty_t *tty, const char *line)
{
    if (!tty || !line)
        return -CZ_EINVAL;
    bool existed = sh_state_find(resolve(tty)) != NULL;
    tty_state_t *s = sh_state_get(tty);
    stage_t *st = cz_calloc(PIPE_MAX_STAGES, sizeof(stage_t));
    if (!s || !st) {
        cz_free(st);
        return -CZ_ENOMEM;
    }
    s->users++;
    const char *p = line;
    int status = s->status;
    int prev_sep = SH_SEP_SEQ;
    /* the interactive shell itself: job control */
    bool jobs = s->shell && s->shell == cz_thread_self();
    for (;;) {
        if (prev_sep == SH_SEP_SEQ) {
            /* at the start of a list: does it go to the background? */
            const char *q = p, *err = NULL;
            size_t len = 0;
            bool bg = false;
            if (!st[0].store && !(st[0].store = cz_malloc(STORE_LEN))) {
                status = cz_shell_error(tty, "sh", NULL, -CZ_ENOMEM);
                break;
            }
            int r = sh_parse_list(&q, &len, &bg, st[0].store, STORE_LEN, &err);
            if (r < 0) {
                cz_tty_printf(tty, "sh: %s\n", err ? err : "syntax error");
                status = 2;
                break;
            }
            if (r == 1 && bg) {
                status = sh_job_run_bg(s, tty, p, len);
                s->status = status;
                p = q;
                continue;
            }
        }
        /* one pipeline: commands up to a separator other than '|' */
        int n = 0, r = 1;
        const char *err = NULL, *start = p;
        do {
            if (n == PIPE_MAX_STAGES) {
                err = "too many commands in a pipeline";
                r = -1;
                break;
            }
            if (!st[n].store && !(st[n].store = cz_malloc(STORE_LEN))) {
                err = "out of memory";
                r = -1;
                break;
            }
            r = sh_parse_next_ex(&p, &st[n].cmd, st[n].store, STORE_LEN, parse_lookup, s, &err, SH_PARSE_GLOB);
            if (r == 1)
                n++;
        } while (r == 1 && st[n - 1].cmd.sep == SH_SEP_PIPE);
        if (r == 0 && n == 0)
            break;
        if (r < 0) {
            cz_tty_printf(tty, "sh: %s\n", err ? err : "syntax error");
            status = 2;
            break;
        }
        sh_cmd_t *last = &st[n - 1].cmd;
        bool run = prev_sep == SH_SEP_SEQ || prev_sep == SH_SEP_END ||
                   (prev_sep == SH_SEP_AND && status == 0) || (prev_sep == SH_SEP_OR && status != 0);
        if (run && jobs && (n > 1 || !is_session_cmd(last)) &&
            sh_job_run_fg(s, start, (size_t)(p - start) - (size_t)sh_sep_len(last->sep), &status))
            ;                                   /* ran as a job */
        else if (run && n > 1)
            status = run_pipeline(s, tty, st, n);
        else if (run && last->argc > 0)
            status = run_cmd(s, tty, last, NULL, NULL, false);
        s->status = status;
        prev_sep = last->sep;
        if (s->exit_req || last->sep == SH_SEP_END || status == 130 || s->closed || (s->job && s->job->killed))
            break;
    }
    s->status = status;
    for (int i = 0; i < PIPE_MAX_STAGES; i++)
        cz_free(st[i].store);
    cz_free(st);
    if (!s->job && !s->shell && s->users == 1)
        sh_jobs_finish(s);                      /* `ssh device 'cmd &'`: nobody else waits */
    s->users--;
    if (s->users == 0 && !s->job && (s->release_pending || !existed))
        sh_state_free(s);
    return status;
}

/* Reads stdin of a command: the pipe or < file when redirected, else the
 * terminal (Ctrl+D ends it).  >0 bytes, 0 at the end, <0 error. */
int cz_shell_read_stdin(cz_tty_t *t, void *buf, size_t n)
{
    if (!n)
        return 0;
    if (cz_shell_stdin_redirected(t)) {
        for (;;) {
            int r = t->read(t, buf, n, -1);
            if (r > 0)
                return r;
            if (r < 0)
                return r == -CZ_ECLOSED ? 0 : r;
        }
    }
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return -CZ_ENOMEM;
    for (;;) {
        int r = read_raw_st(s, buf, n, -1);
        if (r < 0)
            return r == -CZ_ECLOSED ? 0 : r;
        u8 *b = buf;
        for (int i = 0; i < r; i++) {
            bool stop = b[i] == CZ_TTY_CTRL('z') && sh_job_can_stop(s->job);
            if (!stop && b[i] != CZ_TTY_CTRL('c') && b[i] != CZ_TTY_CTRL('d'))
                continue;
            u8 c = b[i];
            sh_unread(s, b + i + 1, (size_t)(r - i - 1));
            if (c == CZ_TTY_CTRL('d'))
                return i;
            if (c == CZ_TTY_CTRL('c')) {
                s->interrupted = true;
                return 0;
            }
            sh_job_stop(s->job, NULL);
            r = 0;                       /* continued: read on */
        }
        if (r > 0)
            return r;
    }
}

static void build_prompt(tty_state_t *s, char *out, size_t n, int cols)
{
    char tmp[32];
    const char *user = var_lookup(s, "USER", tmp, sizeof(tmp));
    const char *host = cz_setting_get("system.hostname", "cardputer");
    const char *dir = s->cwd;
    char shortdir[SH_PATH_MAX + 8];
    if ((int)(strlen(user) + strlen(host) + strlen(dir) + 4) > cols / 2 && strcmp(dir, "/") != 0) {
        snprintf(shortdir, sizeof(shortdir), ".../%s", sh_basename(dir));
        dir = shortdir;
    }
    if (cz_setting_get_int("shell.color", 1))
        snprintf(out, n, "\x1b[1;32m%s@%s\x1b[0m:\x1b[1;34m%s\x1b[0m$ ", user, host, dir);
    else
        snprintf(out, n, "%s@%s:%s$ ", user, host, dir);
}

/* !! / !N / !-N / !prefix at the start of a line */
static bool hist_expand(tty_state_t *s, cz_tty_t *t, char *line, size_t len)
{
    sh_hist_t *h = &s->hist;
    /* the raw "!..." line was recorded by the editor: drop it */
    if (h->count && strcmp(h->items[h->count - 1], line) == 0) {
        cz_free(h->items[--h->count]);
    }
    const char *found = NULL;
    const char *rest = line + 1;
    char *end;
    if (line[1] == '!') {
        found = h->count ? h->items[h->count - 1] : NULL;
        rest = line + 2;
    } else if (line[1] == '-' || (line[1] >= '0' && line[1] <= '9')) {
        long v = strtol(line + 1, &end, 10);
        long idx = v < 0 ? h->count + v : v - 1 - h->base;
        if (idx >= 0 && idx < h->count)
            found = h->items[idx];
        rest = end;
    } else {
        size_t pl = strcspn(line + 1, " \t");
        for (int i = h->count - 1; i >= 0 && !found; i--)
            if (strncmp(h->items[i], line + 1, pl) == 0)
                found = h->items[i];
        rest = line + 1 + pl;
    }
    if (!found) {
        cz_tty_printf(t, "sh: %s: event not found\n", line);
        return false;
    }
    char *tmp = cz_malloc(len);
    if (!tmp)
        return false;
    snprintf(tmp, len, "%s%s", found, rest);
    strlcpy(line, tmp, len);
    cz_free(tmp);
    cz_tty_printf(t, "%s\n", line);
    sh_hist_add(h, line);
    return true;
}

void cz_shell_run(cz_tty_t *tty)
{
    tty_state_t *s = sh_state_get(tty);
    char *line = cz_malloc(LINE_MAX_LEN);
    char *prompt = cz_malloc(SH_PATH_MAX + 128);
    if (!s || !line || !prompt) {
        cz_free(line);
        cz_free(prompt);
        return;
    }
    s->users++;
    s->exit_req = false;
    s->shell = cz_thread_self();
    bool warned = false;
    cz_tty_puts(tty, "\nCardputerOS shell - type 'help' for commands\n");
    while (!s->closed) {
        if (s->exit_req) {
            if (warned || !sh_jobs_active(s))
                break;
            s->exit_req = false;
            warned = true;
            cz_tty_puts(tty, "There are jobs: exit again to end them (`jobs` lists them, `disown` keeps one).\n");
        }
        sh_jobs_notify(s);
        int cols, rows;
        cz_tty_size(tty, &cols, &rows);
        build_prompt(s, prompt, SH_PATH_MAX + 128, cols);
        int n = cz_tty_readline_ex(tty, prompt, line, LINE_MAX_LEN, 0);
        if (n == -1) {                          /* Ctrl+D, or closed */
            s->exit_req = true;
            continue;
        }
        bool was_warned = warned;
        warned = false;
        if (n == CZ_RL_INTERRUPTED) {
            s->status = 130;
            continue;
        }
        if (line[0] == '!' && line[1] && line[1] != ' ' && line[1] != '=' &&
            !hist_expand(s, tty, line, LINE_MAX_LEN)) {
            s->status = 1;
            continue;
        }
        cz_shell_exec(tty, line);
        warned = was_warned && s->exit_req;     /* the second `exit` in a row */
    }
    cz_free(line);
    cz_free(prompt);
    sh_jobs_end(s);
    s->shell = NULL;
    s->users--;
    if (s->users == 0)
        sh_state_free(s);
}

/* ======================= session builtins ====================================== */
static void print_help_line(cz_tty_t *t, const cz_shell_cmd_t *c)
{
    size_t nl = strlen(c->name);
    if (c->help && strncmp(c->help, c->name, nl) == 0 && (c->help[nl] == ' ' || !c->help[nl]))
        cz_tty_printf(t, "  %s\n", c->help);
    else
        cz_tty_printf(t, "  %-10s %s\n", c->name, c->help ? c->help : "");
}

static int cmd_help(cz_tty_t *t, int argc, char **argv)
{
    if (argc > 1) {
        int rc = 0;
        for (int i = 1; i < argc; i++) {
            const cz_shell_cmd_t *c = cz_shell_find(argv[i]);
            if (!c) {
                cz_tty_printf(t, "help: no such command: %s\n", argv[i]);
                rc = 1;
                continue;
            }
            print_help_line(t, c);
        }
        return rc;
    }
    cz_tty_puts(t, "Commands:\n");
    const char *prev = NULL;
    for (const cz_shell_cmd_t *c = sh_cmd_next(NULL); c; c = sh_cmd_next(c)) {
        if (!c->name || !c->fn || (prev && strcmp(prev, c->name) == 0))
            continue;
        prev = c->name;
        print_help_line(t, c);
        if (cz_shell_interrupted(t))
            return 130;
    }
    cz_tty_puts(t, "Syntax: cmd; cmd && cmd || cmd, cmd | cmd, cmd & (background), > file, >> file,\n"
                   "  < file, NAME=value, $NAME, $?, $!,\n"
                   "  'quotes', \"quotes\", \\escapes, # comment. Keys: Tab completes, Up/Down\n"
                   "  history, Ctrl+A/E/K/U/W/L, Ctrl+C interrupts, Ctrl+Z stops (fg, bg, jobs),\n"
                   "  Ctrl+D exits.\n");
    return 0;
}
CZ_SHELL_CMD(help, "help [command] - list commands or show help for one", cmd_help);

static int cmd_cd(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    char tmp[SH_PATH_MAX];
    const char *target = argc > 1 ? argv[1] : var_lookup(s, "HOME", tmp, sizeof(tmp));
    bool print = false;
    if (!strcmp(target, "-")) {
        target = s->oldpwd;
        print = true;
    }
    char path[SH_PATH_MAX];
    if (cz_shell_path(t, target, path, sizeof(path)) < 0)
        return cz_shell_error(t, "cd", target, -CZ_EINVAL);
    if (strcmp(path, "/") != 0) {
        if (!sh_vfs_check(t, "cd"))
            return 1;
        cz_stat_t st;
        int r = cz_stat(path, &st);
        if (r < 0)
            return cz_shell_error(t, "cd", target, r);
        if (!st.is_dir)
            return cz_shell_error(t, "cd", target, -CZ_ENOTDIR);
    }
    strlcpy(s->oldpwd, s->cwd, sizeof(s->oldpwd));
    strlcpy(s->cwd, path, sizeof(s->cwd));
    if (print)
        cz_tty_printf(t, "%s\n", s->cwd);
    return 0;
}
CZ_SHELL_CMD(cd, "cd [dir|-] - change directory (default $HOME)", cmd_cd);

static int cmd_pwd(cz_tty_t *t, int argc, char **argv)
{
    cz_tty_printf(t, "%s\n", cz_shell_cwd(t));
    return 0;
}
CZ_SHELL_CMD(pwd, "pwd - print working directory", cmd_pwd);

static int cmd_history(cz_tty_t *t, int argc, char **argv)
{
    sh_hist_t *h = sh_history(t);
    if (!h)
        return 1;
    if (argc > 1 && !strcmp(argv[1], "-c")) {
        sh_hist_clear(h);
        return 0;
    }
    int from = 0;
    if (argc > 1) {
        int n = atoi(argv[1]);
        if (n > 0 && n < h->count)
            from = h->count - n;
    }
    for (int i = from; i < h->count; i++)
        cz_tty_printf(t, "%5d  %s\n", h->base + i + 1, h->items[i]);
    return 0;
}
CZ_SHELL_CMD(history, "history [-c] [N] - show (last N) or clear command history", cmd_history);

static int cmd_env(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    char tmp[32];
    static const char *const builtin[] = { "HOME", "PWD", "USER", "HOSTNAME" };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(builtin); i++)
        if (!var_find(s, builtin[i]))
            cz_tty_printf(t, "%s=%s\n", builtin[i], var_lookup(s, builtin[i], tmp, sizeof(tmp)));
    for (sh_var_t *v = s->vars; v; v = v->next)
        cz_tty_printf(t, "%s=%s\n", v->name, v->value);
    return 0;
}
CZ_SHELL_CMD(env, "env - list shell variables (assign with NAME=value)", cmd_env);

static int cmd_unset(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    for (int i = 1; i < argc; i++)
        var_unset(s, argv[i]);
    return 0;
}
CZ_SHELL_CMD(unset, "unset NAME... - remove shell variables", cmd_unset);

static int cmd_export(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    for (int i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq)
            continue;
        *eq = 0;
        if (sh_var_set(s, argv[i], eq + 1) < 0) {
            cz_tty_printf(t, "export: bad variable name: %s\n", argv[i]);
            return 1;
        }
    }
    return 0;
}
CZ_SHELL_CMD(export, "export NAME=value... - set shell variables", cmd_export);

static int cmd_exit(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    s->exit_req = true;
    return argc > 1 ? atoi(argv[1]) : s->status;
}
CZ_SHELL_CMD(exit, "exit [status] - end the shell session", cmd_exit);

static int cmd_true(cz_tty_t *t, int argc, char **argv) { return 0; }
CZ_SHELL_CMD(true, "true - return success", cmd_true);
static int cmd_false(cz_tty_t *t, int argc, char **argv) { return 1; }
CZ_SHELL_CMD(false, "false - return failure", cmd_false);

static int cmd_source(cz_tty_t *t, int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "-c"))
        return cz_shell_exec(t, argv[2]);
    if (argc < 2) {
        cz_tty_printf(t, "usage: %s FILE [args] | sh -c 'commands'\n", argv[0]);
        return 2;
    }
    tty_state_t *s = sh_state_get(t);
    char path[SH_PATH_MAX];
    if (!s || cz_shell_path(t, argv[1], path, sizeof(path)) < 0)
        return 1;
    char *data;
    int r = sh_read_file(path, 256 * 1024, &data, NULL);
    if (r < 0)
        return cz_shell_error(t, argv[0], argv[1], r);
    for (int i = 0; i < 10; i++) {
        if (i < argc - 1)
            sh_var_set(s, (char[]){ (char)('0' + i), 0 }, argv[i + 1]);
        else
            var_unset(s, (char[]){ (char)('0' + i), 0 });
    }
    int status = 0;
    char *p = data;
    while (*p && !s->exit_req && !s->closed) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = 0;
        status = cz_shell_exec(t, p);
        if (status == 130 || !nl)
            break;
        p = nl + 1;
    }
    cz_free(data);
    return status;
}
CZ_SHELL_CMD(source, "source FILE [args] - run a script in this shell", cmd_source);
/* Like source, but "exit" only ends the script (a poor man's subshell;
 * variables and cd still affect the session). */
static int cmd_sh(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    bool was = s->exit_req;
    int rc = cmd_source(t, argc, argv);
    if (!was)
        s->exit_req = false;
    return rc;
}
CZ_SHELL_CMD(sh, "sh FILE [args] | sh -c 'commands' - run a script", cmd_sh);

static int cmd_stty(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        int v = atoi(argv[i + 1]);
        if (!strcmp(argv[i], "cols") || !strcmp(argv[i], "columns"))
            s->cols = v;
        else if (!strcmp(argv[i], "rows"))
            s->rows = v;
        else {
            cz_tty_printf(t, "stty: unknown setting %s\n", argv[i]);
            return 1;
        }
    }
    int c, r;
    cz_tty_size(t, &c, &r);
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "size")))
        cz_tty_printf(t, "rows %d cols %d\n", r, c);
    return 0;
}
CZ_SHELL_CMD(stty, "stty [size] [rows N] [cols N] - show/override terminal size", cmd_stty);
