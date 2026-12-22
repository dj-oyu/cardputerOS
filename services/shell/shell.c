/* CardputerOS shell: tty helpers, readline glue, sessions, command execution
 * and the session builtins (help, cd, pwd, history, env, unset, exit, source,
 * stty, true, false).                                                       */
#include <cz/appmod.h>
#include "sh_priv.h"
#include <cz/services.h>
#include <cz/proc.h>

_Static_assert((int)SH_LE_NOECHO == (int)CZ_RL_NOECHO && (int)SH_LE_NOHIST == (int)CZ_RL_NOHISTORY &&
               (int)SH_LE_NOCOMPLETE == (int)CZ_RL_NOCOMPLETE, "flag mismatch");

#define LINE_MAX_LEN   1024
#define STORE_LEN      4096
#define ESC_WAIT_MS    100
#define POLL_EVERY_US  20000

typedef struct sh_var {
    struct sh_var *next;
    char *name, *value;
} sh_var_t;

/* Per-tty state: input queue, key decoder, history and the shell session. */
typedef struct tty_state {
    struct tty_state *next;
    cz_tty_t *tty;
    u8     in[256];
    size_t in_pos, in_len;
    sh_keydec_t dec;
    bool   closed;
#ifdef CZ_IME_SKK
    bool   noecho;
#endif
    bool   interrupted;
    u64    last_poll_us;
    int    cols, rows;            /* stty override, 0 = ask the tty */
    sh_hist_t hist;
    int    users;                 /* running cz_shell_run / cz_shell_exec */
    bool   release_pending;
    char   cwd[SH_PATH_MAX];
    char   oldpwd[SH_PATH_MAX];
    sh_var_t *vars;
    int    status;
    bool   exit_req;
    bool   raw_out;               /* cz_tty_set_onlcr(t, false): no LF -> CR LF */
    int    id;
} tty_state_t;

static tty_state_t *states;
static int next_id = 1;

/* ---- output redirection: a tty wrapper writing into a file ---------------- */
typedef struct {
    cz_tty_t   tty;
    cz_tty_t  *orig;
    cz_file_t *f;
    int        err;
    size_t     n;
    char       buf[1024];
} redir_tty_t;

static void redir_flush(redir_tty_t *r)
{
    if (r->n && !r->err) {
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
    return r->orig->read(r->orig, buf, n, timeout_ms);
}

static int redir_write(cz_tty_t *t, const void *buf, size_t n)
{
    redir_tty_t *r = (redir_tty_t *)t;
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

/* ---- per-tty state ---------------------------------------------------------- */
static void default_home(char *out, size_t n)
{
    strlcpy(out, cz_is_mounted("/sd") ? "/sd" : "/", n);
}

static tty_state_t *state_find(cz_tty_t *t)
{
    for (tty_state_t *s = states; s; s = s->next)
        if (s->tty == t)
            return s;
    return NULL;
}

/* A terminal gets LF -> CR LF, colours and full-screen output; a redirected
 * file or a tty switched to raw output (SSH exec without a pty) does not.  */
bool sh_is_terminal(cz_tty_t *t)
{
    if (!t || t->write == redir_write)
        return false;
    tty_state_t *s = state_find(t);
    return !s || !s->raw_out;
}

static tty_state_t *state_get(cz_tty_t *t)
{
    t = resolve(t);
    if (!t)
        return NULL;
    tty_state_t *s = state_find(t);
    if (s)
        return s;
    s = cz_calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->tty = t;
    s->id = next_id++;
    default_home(s->cwd, sizeof(s->cwd));
    strlcpy(s->oldpwd, s->cwd, sizeof(s->oldpwd));
    s->next = states;
    states = s;
    return s;
}

static void state_free(tty_state_t *s)
{
    for (tty_state_t **pp = &states; *pp; pp = &(*pp)->next) {
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    }
    sh_hist_clear(&s->hist);
    for (sh_var_t *v = s->vars, *n; v; v = n) {
        n = v->next;
        cz_free(v->name);
        cz_free(v->value);
        cz_free(v);
    }
    cz_free(s);
}

void cz_tty_release(cz_tty_t *t)
{
    tty_state_t *s = state_find(resolve(t));
    if (!s)
        return;
    if (s->users > 0)
        s->release_pending = true;    /* freed when the session ends */
    else
        state_free(s);
}

sh_hist_t *sh_history(cz_tty_t *t)
{
    tty_state_t *s = state_get(t);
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

static int var_set(tty_state_t *s, const char *name, const char *value)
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
    tty_state_t *s = state_find(resolve(tty));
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
    tty_state_t *s = state_get(tty);
    if (!s)
        return -CZ_ENOMEM;
    if (!value) {
        var_unset(s, name);
        return 0;
    }
    return var_set(s, name, value);
}

/* ---- output helpers -------------------------------------------------------------- */
int cz_tty_set_onlcr(cz_tty_t *t, bool on)
{
    t = resolve(t);
    if (!t)
        return -CZ_EINVAL;
    tty_state_t *s = state_find(t);
    if (!s && on)
        return 0;                 /* the default, no state needed */
    if (!s && !(s = state_get(t)))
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
    tty_state_t *s = base ? state_find(base) : NULL;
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
static int getc_st(tty_state_t *s, int timeout_ms)
{
    if (s->in_pos < s->in_len)
        return s->in[s->in_pos++];
    if (s->closed)
        return -CZ_ECLOSED;
    s->in_pos = s->in_len = 0;
    int r = s->tty->read(s->tty, s->in, sizeof(s->in), timeout_ms);
    if (r < 0) {
        s->closed = true;
        return -CZ_ECLOSED;
    }
    if (r == 0)
        return -CZ_ETIMEDOUT;
    s->in_len = (size_t)r;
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
            return -CZ_ETIMEDOUT;
        }
        if (c < 0)
            return c;
        int k = sh_keydec_feed(&s->dec, c);
        if (k != SH_KEY_NONE)
            return k;
    }
}

int cz_tty_getc(cz_tty_t *t, int timeout_ms)
{
    tty_state_t *s = state_get(t);
    return s ? getc_st(s, timeout_ms) : -CZ_ENOMEM;
}

int cz_tty_read_raw(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    tty_state_t *s = state_get(t);
    if (!s)
        return -CZ_ENOMEM;
    if (!n)
        return 0;
    if (s->in_pos < s->in_len) {                 /* type-ahead first */
        size_t k = s->in_len - s->in_pos;
        if (k > n)
            k = n;
        memcpy(buf, s->in + s->in_pos, k);
        s->in_pos += k;
        return (int)k;
    }
    if (s->closed)
        return -CZ_ECLOSED;
    int r = s->tty->read(s->tty, buf, n, timeout_ms);
    if (r < 0) {
        s->closed = true;
        return -CZ_ECLOSED;
    }
    return r;
}

int cz_tty_getkey(cz_tty_t *t, int timeout_ms)
{
    tty_state_t *s = state_get(t);
    return s ? getkey_st(s, timeout_ms) : -CZ_ENOMEM;
}

/* Read whatever input is available (waiting up to timeout_ms) into the
 * type-ahead queue; Ctrl+C sets the interrupt flag and drops type-ahead. */
static void poll_input(tty_state_t *s, int timeout_ms)
{
    /* a Ctrl+C already queued (same packet as the command line) counts too */
    u8 *q = memchr(s->in + s->in_pos, CZ_TTY_CTRL('c'), s->in_len - s->in_pos);
    if (q) {
        s->interrupted = true;
        s->in_pos = (size_t)(q - s->in) + 1;
        sh_keydec_reset(&s->dec);
        return;
    }
    if (s->closed) {
        s->interrupted = true;
        return;
    }
    u8 tmp[64];
    int r = s->tty->read(s->tty, tmp, sizeof(tmp), timeout_ms);
    if (r < 0) {
        s->closed = true;
        s->interrupted = true;
        return;
    }
    u8 *src = tmp;
    for (int i = 0; i < r; i++) {
        if (tmp[i] == CZ_TTY_CTRL('c')) {
            /* drop type-ahead typed before Ctrl+C, keep what follows it */
            s->interrupted = true;
            s->in_pos = s->in_len = 0;
            sh_keydec_reset(&s->dec);
            src = tmp + i + 1;
        }
    }
    r -= (int)(src - tmp);
    if (s->in_pos) {
        memmove(s->in, s->in + s->in_pos, s->in_len - s->in_pos);
        s->in_len -= s->in_pos;
        s->in_pos = 0;
    }
    size_t room = sizeof(s->in) - s->in_len;
    size_t k = (size_t)r < room ? (size_t)r : room;
    memcpy(s->in + s->in_len, src, k);
    s->in_len += k;
}

void cz_shell_watch_input(cz_tty_t *t, void (*ready)(void *), void *arg)
{
    t = resolve(t);
    cz_irqflags_t flags = cz_irq_save();
    t->input_arg = arg;
    t->input_ready = ready;
    cz_irq_restore(flags);
}

bool cz_shell_check_input(cz_tty_t *t)
{
    tty_state_t *s = state_get(t);
    if (!s) return false;
    if (!s->interrupted) poll_input(s, 0);
    return s->interrupted;
}

bool cz_shell_interrupted(cz_tty_t *t)
{
    tty_state_t *s = state_get(t);
    if (!s)
        return false;
    if (cz_proc_stopping())           /* a background job was killed */
        s->interrupted = true;
    if (s->interrupted)
        return true;
    u64 now = cz_time_us();
    if (s->last_poll_us && now - s->last_poll_us < POLL_EVERY_US)
        return false;
    s->last_poll_us = now;
    cz_yield();
    poll_input(s, 0);
    return s->interrupted;
}

bool cz_shell_sleep(cz_tty_t *t, int ms)
{
    tty_state_t *s = state_get(t);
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
            poll_input(s, 0);
            continue;
        }
        poll_input(s, left);
    }
    return s->interrupted;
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
    tty_state_t *s = state_find(t);
    return s && s->noecho;
}
#endif

int cz_tty_readline_ex(cz_tty_t *t, const char *prompt, char *buf, size_t len, int flags)
{
    if (!t || !buf || len < 2)
        return -1;
    t = resolve(t);
    tty_state_t *s = state_get(t);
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
    sh_ledit_start(e);
    int r;
    for (;;) {
        int k = getkey_st(s, -1);
        if (k < 0) {
            r = -1;
            break;
        }
        int st = sh_ledit_feed(e, k);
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
        snprintf(out, 16, "%llu", (unsigned long long)b);
    else if (scaled10 < 100)
        snprintf(out, 16, "%llu.%llu%c", (unsigned long long)(scaled10 / 10),
                 (unsigned long long)(scaled10 % 10), units[u]);
    else
        snprintf(out, 16, "%llu%c", (unsigned long long)((scaled10 + 5) / 10), units[u]);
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
    tty_state_t *s = state_find(resolve(tty));
    if (s)
        return s->cwd;
    return cz_is_mounted("/sd") ? "/sd" : "/";
}

int cz_shell_path(cz_tty_t *tty, const char *path, char *out, size_t outlen)
{
    return sh_path_join(out, outlen, cz_shell_cwd(tty), path) < 0 ? -CZ_EINVAL : 0;
}

static int run_cmd(tty_state_t *s, cz_tty_t *t, sh_cmd_t *c, bool job)
{
    for (int i = 0; i < c->nassign; i++) {
        char *eq = strchr(c->argv[i], '=');
        *eq = 0;
        var_set(s, c->argv[i], eq + 1);
    }
    if (c->argc == c->nassign)
        return 0;
    char **argv = c->argv + c->nassign;
    int argc = c->argc - c->nassign;
    const cz_shell_cmd_t *cmd = cz_shell_find(argv[0]);
    if (!cmd) {
        cz_tty_printf(t, "%s: command not found\n", argv[0]);
        return 127;
    }
    cz_tty_t *out = t;
    redir_tty_t *rt = NULL;
    if (c->redir) {
        char path[SH_PATH_MAX];
        if (!sh_vfs_check(t, "sh"))
            return 1;
        if (cz_shell_path(t, c->redir_path, path, sizeof(path)) < 0)
            return cz_shell_error(t, "sh", c->redir_path, -CZ_EINVAL);
        rt = cz_calloc(1, sizeof(*rt));
        if (!rt)
            return cz_shell_error(t, "sh", NULL, -CZ_ENOMEM);
        int fl = CZ_O_WRONLY | CZ_O_CREAT | (c->redir == SH_REDIR_APPEND ? CZ_O_APPEND : CZ_O_TRUNC);
        int r = cz_open(path, fl, &rt->f);
        if (r < 0) {
            cz_free(rt);
            return cz_shell_error(t, "sh", c->redir_path, r);
        }
        if (c->redir == SH_REDIR_APPEND && cz_seek)
            cz_seek(rt->f, 0, CZ_SEEK_END);
        rt->tty.read = redir_read;
        rt->tty.write = redir_write;
        rt->tty.get_size = redir_size;
        rt->orig = t;
        out = &rt->tty;
    }
    s->interrupted = false;
    s->last_poll_us = 0;
    const cz_shell_job_t *spec = job ? sh_job_spec(cmd) : NULL;
    cz_shell_fn invoke = spec ? spec->run : cmd->fn;
    int rc = invoke(out, argc, argv);
    if (rt) {
        redir_flush(rt);
        int cr = cz_close(rt->f);
        if (!rt->err && cr < 0)
            rt->err = cr;
        if (rt->err) {
            cz_shell_error(t, argv[0], c->redir_path, rt->err);
            if (!rc)
                rc = 1;
        }
        cz_free(rt);
    }
    if (s->interrupted && rc == 0)
        rc = 130;
    s->interrupted = false;
    return rc;
}

int sh_run_parsed(cz_tty_t *t, sh_cmd_t *c)
{
    tty_state_t *s = state_get(t);
    if (!s)
        return cz_shell_error(t, "sh", NULL, -CZ_ENOMEM);
    s->users++;
    int rc = run_cmd(s, t, c, true);
    s->status = rc;
    s->users--;
    return rc;
}

int sh_state_clone(cz_tty_t *from, cz_tty_t *to)
{
    tty_state_t *f = state_get(from);
    tty_state_t *s = state_get(to);
    if (!f || !s)
        return -CZ_ENOMEM;
    strlcpy(s->cwd, f->cwd, sizeof(s->cwd));
    strlcpy(s->oldpwd, f->oldpwd, sizeof(s->oldpwd));
    s->status = f->status;
    s->raw_out = true;
    s->cols = 80;
    s->rows = 24;
    for (sh_var_t *v = f->vars; v; v = v->next)
        if (var_set(s, v->name, v->value) == -CZ_ENOMEM)
            return -CZ_ENOMEM;
    return 0;
}

int cz_shell_exec(cz_tty_t *tty, const char *line)
{
    if (!tty || !line)
        return -CZ_EINVAL;
    bool existed = state_find(resolve(tty)) != NULL;
    tty_state_t *s = state_get(tty);
    char *store = cz_malloc(STORE_LEN);
    if (!s || !store) {
        cz_free(store);
        return -CZ_ENOMEM;
    }
    s->users++;
    const char *p = line;
    int status = s->status;
    int prev_sep = SH_SEP_SEQ;
    for (;;) {
        sh_cmd_t cmd;
        const char *err;
        int r = sh_parse_next(&p, &cmd, store, STORE_LEN, parse_lookup, s, &err);
        if (r == 0)
            break;
        if (r < 0) {
            cz_tty_printf(tty, "sh: %s\n", err);
            status = 2;
            break;
        }
        bool run = prev_sep == SH_SEP_SEQ || prev_sep == SH_SEP_END || prev_sep == SH_SEP_BG ||
                   (prev_sep == SH_SEP_AND && status == 0) || (prev_sep == SH_SEP_OR && status != 0);
        if (run && cmd.argc > 0)
            status = cmd.sep == SH_SEP_BG ? sh_job_start(tty, &cmd) : run_cmd(s, tty, &cmd, false);
        s->status = status;
        prev_sep = cmd.sep;
        if (s->exit_req || cmd.sep == SH_SEP_END || status == 130 || s->closed)
            break;
    }
    s->status = status;
    cz_free(store);
    s->users--;
    if (s->users == 0 && (s->release_pending || !existed))
        state_free(s);
    return status;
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
    tty_state_t *s = state_get(tty);
    char *line = cz_malloc(LINE_MAX_LEN);
    char *prompt = cz_malloc(SH_PATH_MAX + 128);
    if (!s || !line || !prompt) {
        cz_free(line);
        cz_free(prompt);
        return;
    }
    s->users++;
    s->exit_req = false;
    cz_tty_puts(tty, "\nCardputerOS shell - type 'help' for commands\n");
    while (!s->exit_req && !s->closed) {
        int cols, rows;
        cz_tty_size(tty, &cols, &rows);
        build_prompt(s, prompt, SH_PATH_MAX + 128, cols);
        int n = cz_tty_readline_ex(tty, prompt, line, LINE_MAX_LEN, 0);
        if (n == -1)
            break;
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
    }
    cz_free(line);
    cz_free(prompt);
    s->users--;
    if (s->users == 0)
        state_free(s);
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
    cz_tty_puts(t, "Syntax: cmd; cmd && cmd || cmd, > file, >> file, NAME=value, $NAME, $?,\n"
                   "  'quotes', \"quotes\", \\escapes, # comment. Keys: Tab completes, Up/Down\n"
                   "  history, Ctrl+A/E/K/U/W/L, Ctrl+C interrupts, Ctrl+D exits.\n");
    return 0;
}
CZ_SHELL_CMD(help, "help [command] - list commands or show help for one", cmd_help);

static int cmd_cd(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = state_get(t);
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
    tty_state_t *s = state_get(t);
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
    tty_state_t *s = state_get(t);
    if (!s)
        return 1;
    for (int i = 1; i < argc; i++)
        var_unset(s, argv[i]);
    return 0;
}
CZ_SHELL_CMD(unset, "unset NAME... - remove shell variables", cmd_unset);

static int cmd_export(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = state_get(t);
    if (!s)
        return 1;
    for (int i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq)
            continue;
        *eq = 0;
        if (var_set(s, argv[i], eq + 1) < 0) {
            cz_tty_printf(t, "export: bad variable name: %s\n", argv[i]);
            return 1;
        }
    }
    return 0;
}
CZ_SHELL_CMD(export, "export NAME=value... - set shell variables", cmd_export);

static int cmd_exit(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = state_get(t);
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
    tty_state_t *s = state_get(t);
    char path[SH_PATH_MAX];
    if (!s || cz_shell_path(t, argv[1], path, sizeof(path)) < 0)
        return 1;
    char *data;
    int r = sh_read_file(path, 256 * 1024, &data, NULL);
    if (r < 0)
        return cz_shell_error(t, argv[0], argv[1], r);
    for (int i = 0; i < 10; i++) {
        if (i < argc - 1)
            var_set(s, (char[]){ (char)('0' + i), 0 }, argv[i + 1]);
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
    tty_state_t *s = state_get(t);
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
    tty_state_t *s = state_get(t);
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
