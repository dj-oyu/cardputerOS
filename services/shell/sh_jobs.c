/* Job control: `cmd &`, Ctrl+Z, jobs, fg, bg, kill, wait, disown, nohup.
 *
 * A command is a C function that runs until it returns.  `cmd &` runs in a
 * process of its own (cz/proc.h: `ps -p`, its PID, tracked memory), everything
 * else in plain threads.  An interactive session runs every pipeline in a
 * thread of its own (the job); the session's thread waits for it, or goes on
 * with the prompt.  The commands of a job get a tty that belongs to the job
 * (sh_job.tty), never the session's, so a job may outlive its session:
 *   - stopping is cooperative: Ctrl+Z only sets stop_req.  A thread of the job
 *     sleeps when it gets to a stop point: a read from the terminal,
 *     cz_shell_interrupted(), cz_shell_sleep(), or output while the job is in
 *     the foreground.  A command that does none of these runs on.
 *   - killing is the interrupt flag (what Ctrl+C sets) plus end-of-input.  A
 *     command that never looks at either ends when it is done.
 *   - a background job that waits for terminal input stops ("tty input") until
 *     fg; polls with a timeout just find nothing typed.
 *   - at the end of the session every job is killed (or, after disown / nohup,
 *     detached), and sh_jobs_end() waits until no thread is inside the
 *     session's tty any more.
 * Threads are cooperative: between two blocking calls nothing else runs, so
 * the lists need no lock.  Pointers to jobs are only kept across a blocking
 * call with a reference (refs), else the job is looked up again by its pid. */
#include "sh_state.h"
#include <cz/mmio.h>
#include <cz/proc.h>

#define JOB_STACK     (64 * 1024)
#define MAX_JOBS      16          /* per session */
#define SIG_POLL_US   20000
#define LOG_CAP       (16 * 1024)
#define MAX_LOGS      8           /* of ended jobs */

static sh_job_t *jobs;                  /* newest first */
static u32 next_order;
static cz_waitq_t changed = CZ_WAITQ_INIT(changed);   /* some job stopped, ended or was detached */

/* The output of ended background jobs, newest first. */
static struct { char *ring; size_t rpos, rlen; int num, pid; u32 home; } old_logs[MAX_LOGS];

const cz_shell_job_t *sh_job_spec(const cz_shell_cmd_t *cmd)
{
    extern const cz_shell_job_entry_t __shell_job_start[], __shell_job_end[];
    for (const cz_shell_job_entry_t *e = __shell_job_start; e < __shell_job_end; e++)
        if (e->cmd == cmd)
            return e->job;
    return NULL;
}

/* ---- lifetime --------------------------------------------------------------- */
static void job_put(sh_job_t *j)
{
    if (--j->refs)
        return;
    if (j->ring) {
        cz_free(old_logs[MAX_LOGS - 1].ring);
        memmove(&old_logs[1], &old_logs[0], sizeof(old_logs) - sizeof(old_logs[0]));
        old_logs[0].ring = j->ring;
        old_logs[0].rpos = j->rpos;
        old_logs[0].rlen = j->rlen;
        old_logs[0].num = j->num;
        old_logs[0].pid = j->pid;
        old_logs[0].home = j->home;
    }
    sh_state_free(j->st);
    cz_free(j->text);
    cz_free(j);
}

/* An ended job leaves the list (once: the session's thread, or its own when
 * the session is gone). */
static void job_reap(sh_job_t *j)
{
    for (sh_job_t **pp = &jobs; *pp; pp = &(*pp)->next) {
        if (*pp == j) {
            *pp = j->next;
            job_put(j);
            return;
        }
    }
}

static tty_state_t *session_of(tty_state_t *s) { return s->job ? s->job->sess : s; }

static sh_job_t *by_pid(int pid)
{
    for (sh_job_t *j = jobs; j; j = j->next)
        if (j->pid == pid && !j->done)
            return j;
    return NULL;
}

/* ---- output ----------------------------------------------------------------- */
/* a, then b, then a line end if nl, to the session's terminal: in one piece,
 * above the line being edited if there is one. */
static int job_emit(sh_job_t *j, const char *a, size_t an, const char *b, size_t bn, bool nl)
{
    tty_state_t *s = j->sess;
    if (!s)
        return j->nohup && !j->killed ? 0 : -CZ_ECLOSED;
    int r = 0;
    j->inflight++;                      /* s and its tty stay until this is 0 */
    cz_mutex_lock(&s->out_mx);
    if (!j->sess) {
        r = -CZ_ECLOSED;
    } else {
        sh_ledit_t *e = s->rl;
        if (e)
            sh_ledit_hide(e);
        if (an)
            r = s->tty->write(s->tty, a, an);
        if (bn && r >= 0)
            r = s->tty->write(s->tty, b, bn);
        if (nl && r >= 0)
            r = s->tty->write(s->tty, s->raw_out ? "\n" : "\r\n", s->raw_out ? 1 : 2);
        if (e)
            sh_ledit_show(e);
        if (r == -CZ_ECLOSED) {
            s->closed = true;
            cz_waitq_wake_all(&changed);
        }
    }
    cz_mutex_unlock(&s->out_mx);
    if (--j->inflight == 0)
        cz_waitq_wake_all(&j->wq);
    if (r == -CZ_ECLOSED && j->nohup && !j->killed)
        return 0;                       /* the session went away meanwhile */
    return r;
}

static int flush_held(sh_job_t *j, const char *b, size_t bn, bool nl)
{
    char tmp[sizeof(j->held)];
    size_t n = j->nheld;
    memcpy(tmp, j->held, n);
    j->nheld = 0;
    return job_emit(j, tmp, n, b, bn, nl);
}

static void log_add(sh_job_t *j, const char *p, size_t n)
{
    if (n > LOG_CAP) {                  /* only the end fits */
        p += n - LOG_CAP;
        n = LOG_CAP;
    }
    for (size_t k = 0; k < n; k++) {
        j->ring[(j->rpos + j->rlen) % LOG_CAP] = p[k];
        if (j->rlen < LOG_CAP)
            j->rlen++;
        else
            j->rpos = (j->rpos + 1) % LOG_CAP;
    }
}

static int job_write(cz_tty_t *t, const void *buf, size_t n)
{
    sh_job_t *j = t->priv;
    if (j->ring)
        log_add(j, buf, n);
    const char *p = buf;
    size_t left = n;
    if (j->fg && !j->raw && !j->killed) {
        /* commands that print but never look at the input: see Ctrl+C / Ctrl+Z here */
        u64 now = cz_time_us();
        if (now - j->st->last_poll_us >= SIG_POLL_US) {
            j->st->last_poll_us = now;
            sh_poll_input(j->st, 0);
        }
    }
    if (j->killed && !j->fg)
        return -CZ_ECLOSED;             /* one that has not noticed yet says nothing more */
    if (j->fg && j->stop_req)
        sh_job_stop_point(j);
    if (j->fg || !j->sess || !j->sess->rl) {
        int r = j->nheld ? flush_held(j, p, left, false) : job_emit(j, p, left, NULL, 0, false);
        return r < 0 ? r : (int)n;
    }
    /* the user is editing a command: whole lines only */
    while (left) {
        size_t k = left;
        while (k && p[k - 1] != '\n')
            k--;
        if (!k && j->nheld + left > sizeof(j->held)) {
            int r = flush_held(j, p, left, true);
            return r < 0 ? r : (int)n;
        }
        if (!k) {
            memcpy(j->held + j->nheld, p, left);
            j->nheld += left;
            break;
        }
        int r = flush_held(j, p, k, false);
        if (r < 0)
            return r;
        p += k;
        left -= k;
    }
    return (int)n;
}

static void job_size(cz_tty_t *t, int *cols, int *rows)
{
    sh_job_t *j = t->priv;
    *cols = *rows = 0;
    if (j->sess)
        cz_tty_size(j->sess->tty, cols, rows);
}

/* ---- status lines ------------------------------------------------------------ */
/* '+' the job fg / bg take, '-' the one before it */
static char job_mark(const sh_job_t *j)
{
    int newer = 0;
    for (sh_job_t *k = jobs; k; k = k->next)
        if (k != j && k->sess == j->sess && k->num && !k->done &&
            (k->stopped != j->stopped ? k->stopped : k->order > j->order))
            newer++;
    return newer == 0 ? '+' : newer == 1 ? '-' : ' ';
}

static void job_line(const sh_job_t *j, char *out, size_t n, bool pid)
{
    char st[40], id[16] = "";
    if (j->done && j->killed)
        strlcpy(st, "Terminated", sizeof(st));
    else if (j->done && j->status == 130)
        strlcpy(st, "Interrupted", sizeof(st));
    else if (j->done && j->status)
        snprintf(st, sizeof(st), "Exit %d", j->status);
    else if (j->done)
        strlcpy(st, "Done", sizeof(st));
    else if (j->killed)
        strlcpy(st, "Ending", sizeof(st));
    else if (j->stopped && j->why)
        snprintf(st, sizeof(st), "Stopped (%s)", j->why);
    else
        strlcpy(st, j->stopped ? "Stopped" : j->stop_req ? "Stopping" : "Running", sizeof(st));
    if (pid)
        snprintf(id, sizeof(id), "%d ", j->pid);
    char num[16];
    if (j->sess)
        snprintf(num, sizeof(num), "[%d]%c", j->num, job_mark(j));
    else
        strlcpy(num, "[-] ", sizeof(num));
    snprintf(out, n, "%s %s%-10s %s%s%s", num, id, st, j->text,
             !j->done && !j->stopped && !j->fg ? " &" : "", j->nohup && !j->done ? " (disowned)" : "");
}

/* From a thread of the job: "[1]+ Done ..." above the prompt. */
static void job_notice(sh_job_t *j)
{
    char line[160];
    job_line(j, line, sizeof(line), false);
    flush_held(j, line, strlen(line), true);
}

/* ---- stopping ------------------------------------------------------------------ */
bool sh_job_can_stop(sh_job_t *j) { return j && j->sess && j->sess->shell && !j->killed; }

void sh_job_stop_point(sh_job_t *j)
{
    while (j->stop_req && !j->killed) {
        if (!j->stopped) {
            j->stopped = true;
            j->order = ++next_order;
            cz_waitq_wake_all(&changed);
            if (!j->fg)
                job_notice(j);
            continue;
        }
        cz_waitq_wait(&j->wq, -1);
    }
}

void sh_job_stop(sh_job_t *j, const char *why)
{
    if (j->killed)
        return;
    j->why = why;
    j->stop_req = true;
    sh_job_stop_point(j);
}

static void job_cont(sh_job_t *j)
{
    j->stop_req = j->stopped = false;
    j->why = NULL;
    cz_waitq_wake_all(&j->wq);
    cz_tty_signal_input(&j->tty);       /* one that sleeps in its own event loop */
}

static void job_kill(sh_job_t *j)
{
    j->killed = true;
    j->st->interrupted = true;
    job_cont(j);
    cz_waitq_wake_all(&changed);
}

/* kill: sig also reaches the threads and compilers of a process */
static void job_signal(sh_job_t *j, int sig)
{
    if (j->proc && !j->done)
        cz_proc_kill(j->pid, sig);
    job_kill(j);
}

/* ---- input --------------------------------------------------------------------- */
/* May run in an IRQ handler: jobs is changed so that it is always whole. */
static void session_input(void *sess)
{
    for (sh_job_t *j = jobs; j; j = j->next)
        if (j->sess == sess)
            cz_tty_signal_input(&j->tty);
}

void sh_job_watch(sh_job_t *j)
{
    if (j->sess)
        cz_shell_watch_input(j->sess->tty, session_input, j->sess);
}

bool sh_jobs_noecho(tty_state_t *s)
{
#ifdef CZ_IME_SKK
    for (sh_job_t *j = jobs; j; j = j->next)
        if (j->sess == s && j->fg && j->st->noecho)
            return true;
#endif
    return false;
}

/* Like tty->read.  poll: a look for Ctrl+C or a sleep; it never stops the job
 * and may return 0 early. */
int sh_job_read(sh_job_t *j, void *buf, size_t n, int timeout_ms, bool poll)
{
    u64 deadline = timeout_ms < 0 ? 0 : cz_time_ms() + (u64)timeout_ms;
    for (;;) {
        if (j->killed || (!j->sess && !j->nohup) || cz_proc_stopping())
            return -CZ_ECLOSED;         /* a detached job may still sleep: nothing is typed */
        if (j->stop_req) {
            sh_job_stop_point(j);
            continue;
        }
        int left = -1;
        if (timeout_ms >= 0) {
            u64 now = cz_time_ms();
            left = now >= deadline ? 0 : (int)(deadline - now);
        }
        if (!poll && j->st->in_pos < j->st->in_len)
            return 0;                   /* another thread queued some: the caller looks there */
        if (!j->fg && left < 0 && !poll) {
            if (!sh_job_can_stop(j))
                return -CZ_ECLOSED;     /* a script's or SSH command's background job: no input */
            sh_job_stop(j, "tty input");
            continue;
        }
        if (!j->fg || j->reading) {     /* one reader at a time, and only in the foreground */
            if (left == 0)
                return 0;
            cz_waitq_wait(&j->wq, left);
            if (poll)
                return 0;
            continue;
        }
        tty_state_t *s = j->sess;
        j->reading = true;
        j->inflight++;
        int r = s->tty->read(s->tty, buf, n, left);
        j->reading = false;
        j->inflight--;
        cz_waitq_wake_all(&j->wq);
        if (r < 0) {
            if (j->sess == s) {
                s->closed = true;
                cz_waitq_wake_all(&changed);
            }
            return -CZ_ECLOSED;
        }
        if (r > 0 && !j->fg) {          /* stopped or moved to the background meanwhile */
            if (j->sess == s)
                sh_unread(s, buf, (size_t)r);
            continue;
        }
        return r;
    }
}

static int job_tty_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    sh_job_t *j = t->priv;
    j->raw = true;                      /* a command that reads the tty itself (ssh) */
    return sh_job_read(j, buf, n, timeout_ms, false);
}

static void move_input(tty_state_t *to, tty_state_t *from)
{
    sh_unread(to, from->in + from->in_pos, from->in_len - from->in_pos);
    from->in_pos = from->in_len = 0;
    to->dec = from->dec;
    sh_keydec_reset(&from->dec);
}

/* ---- running --------------------------------------------------------------------- */
static int job_run(void *arg)
{
    sh_job_t *j = arg;
    j->status = cz_shell_exec(&j->tty, j->text);
    if (j->killed && (j->status == 0 || j->status == 130))
        j->status = 143;
    if (j->nheld)
        flush_held(j, NULL, 0, true);
    if (!j->fg && !j->notified && j->sess && j->sess->rl) {
        j->notified = true;
        j->done = true;                 /* what the line says */
        job_notice(j);
    }
    j->done = true;
    cz_waitq_wake_all(&changed);
    int status = j->status;
    if (!j->sess)
        job_reap(j);                    /* nobody else will */
    job_put(j);
    return status;
}

static void job_main(void *arg) { job_run(arg); }

static bool start_proc(sh_job_t *j, const char *name)
{
    j->ring = cz_malloc(LOG_CAP);
    if (!j->ring)
        return false;
    j->proc = true;
    j->spec = sh_text_spec(j->st, j->text);
    const cz_proc_spec_t spec = {
        .name = name,
        .main = job_run,
        .arg = j,
        .prio = CZ_PRIO_LOW,
        .stack_size = j->spec ? CZ_MAX((size_t)JOB_STACK, j->spec->stack_size) : JOB_STACK,
        .flags = CZ_PROC_F_AUTOREAP,
    };
    j->pid = cz_proc_spawn(&spec);
    return j->pid > 0;
}

static int count_jobs(tty_state_t *sess)
{
    int n = 0;
    for (sh_job_t *j = jobs; j; j = j->next)
        n += j->sess == sess && !j->done;
    return n;
}

static void number_job(sh_job_t *j)
{
    if (j->num || !j->sess)
        return;
    int max = 0;
    for (sh_job_t *k = jobs; k; k = k->next)
        if (k->sess == j->sess)
            max = CZ_MAX(max, k->num);
    j->num = max + 1;
}

/* A job of s running text, with a copy of s's directory and variables. */
static sh_job_t *job_start(tty_state_t *s, const char *text, size_t len, bool fg)
{
    while (len && strchr(" \t\r\n", text[len - 1]))
        len--;
    while (len && strchr(" \t\r\n", *text)) {
        text++;
        len--;
    }
    sh_job_t *j = cz_calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->text = strndup(text, len);
    j->st = sh_state_new(&j->tty);
    if (!j->text || !j->st)
        goto fail;
    tty_state_t *st = j->st, *sess = session_of(s);
    j->tty.read = job_tty_read;
    j->tty.write = job_write;
    j->tty.get_size = job_size;
    j->tty.priv = j;
    st->job = j;
    j->sess = sess;
    j->owner = s->serial;
    j->home = sess ? sess->serial : 0;
    j->nohup = s->job && s->job->nohup;
    j->fg = j->inherit = fg;
    j->notified = fg || s->job || !s->shell;       /* scripts get no messages */
    st->id = s->id;
    st->status = s->status;
    st->last_bg = s->last_bg;
    st->raw_out = s->raw_out;
    strlcpy(st->cwd, s->cwd, sizeof(st->cwd));
    strlcpy(st->oldpwd, s->oldpwd, sizeof(st->oldpwd));
    for (sh_var_t *v = s->vars; v; v = v->next)
        if (sh_var_set(st, v->name, v->value) < 0)
            goto fail;
    if (fg)
        move_input(st, s);
    cz_waitq_init(&j->wq);
    j->order = ++next_order;
    j->refs = 2;                        /* the list and the thread */
    char name[24];
    int nl = (int)strcspn(j->text, " \t;|&<>");
    snprintf(name, sizeof(name), "sh:%.*s", nl, j->text);
    if (fg)
        j->pid = sh_next_pid();
    if (fg ? !cz_thread_create(name, job_main, j, JOB_STACK, CZ_PRIO_NORMAL) : !start_proc(j, name)) {
        if (fg)
            move_input(s, st);
        goto fail;
    }
    j->next = jobs;
    CZ_COMPILER_BARRIER();
    jobs = j;
    return j;
fail:
    if (j->st)
        sh_state_free(j->st);
    cz_free(j->ring);
    cz_free(j->text);
    cz_free(j);
    return NULL;
}

/* A foreground job has ended: what it changed belongs to the session. */
static void take_over(tty_state_t *s, tty_state_t *st)
{
    strlcpy(s->cwd, st->cwd, sizeof(s->cwd));
    strlcpy(s->oldpwd, st->oldpwd, sizeof(s->oldpwd));
    sh_vars_free(s);
    s->vars = st->vars;
    st->vars = NULL;
    s->last_bg = st->last_bg;
    if (st->cols)
        s->cols = st->cols;
    if (st->rows)
        s->rows = st->rows;
    s->exit_req |= st->exit_req;
}

static void remember(tty_state_t *s, sh_job_t *j)
{
    s->past[s->npast % SH_PAST].pid = j->pid;
    s->past[s->npast % SH_PAST].status = j->status;
    s->npast++;
}

/* The session's thread: until the foreground job j ends or stops. */
static int wait_fg(tty_state_t *s, sh_job_t *j)
{
    while (!j->done && !j->stopped && !s->closed)
        cz_waitq_wait(&changed, -1);
    if (j->done) {
        int st = j->status;
        move_input(s, j->st);
        if (j->inherit)
            take_over(s, j->st);
        job_reap(j);
        return st;
    }
    j->fg = j->inherit = j->notified = false;
    if (!j->stopped)
        return 1;                       /* the terminal is gone: sh_jobs_end() follows */
    move_input(s, j->st);
    number_job(j);
    char line[160];
    job_line(j, line, sizeof(line), false);
    cz_tty_printf(s->tty, "\n%s\n", line);
    return 148;                         /* 128 + SIGTSTP, as in other shells */
}

bool sh_job_run_fg(tty_state_t *s, const char *text, size_t len, int *status)
{
    sh_job_t *j = job_start(s, text, len, true);
    if (j)
        *status = wait_fg(s, j);
    return j != NULL;
}

int sh_job_run_bg(tty_state_t *s, cz_tty_t *t, const char *text, size_t len)
{
    tty_state_t *sess = session_of(s);
    if (sess && count_jobs(sess) >= MAX_JOBS) {
        cz_tty_printf(t, "sh: too many jobs (%d)\n", MAX_JOBS);
        return 1;
    }
    sh_job_t *j = job_start(s, text, len, false);
    if (!j)
        return cz_shell_error(t, "sh", NULL, -CZ_ENOMEM);
    number_job(j);
    s->last_bg = j->pid;
    if (s->shell)
        cz_tty_printf(t, "[%d] %d\n", j->num, j->pid);
    return 0;
}

/* ---- the session's side ------------------------------------------------------------ */
/* Only the session's own thread frees ended jobs that still belong to it. */
void sh_jobs_notify(tty_state_t *s)
{
    for (;;) {
        sh_job_t *j = NULL;
        for (sh_job_t *k = jobs; k; k = k->next)
            if (k->sess == s && k->done && !k->inflight && (!j || k->num < j->num))
                j = k;
        if (!j)
            return;
        char line[160];
        bool say = !j->notified;
        job_line(j, line, sizeof(line), false);
        remember(s, j);
        job_reap(j);
        if (say)
            cz_tty_printf(s->tty, "%s\n", line);
    }
}

int sh_jobs_active(tty_state_t *s)
{
    int n = 0;
    for (sh_job_t *j = jobs; j; j = j->next)
        n += j->sess == s && !j->done && !j->nohup;
    return n;
}

void sh_jobs_finish(tty_state_t *s)
{
    s->interrupted = false;
    while (sh_jobs_active(s) && !s->closed && !s->interrupted) {
        cz_waitq_wait(&changed, 250);
        sh_poll_input(s, 0);            /* Ctrl+C, or the connection is gone */
    }
    s->interrupted = false;
}

void sh_jobs_end(tty_state_t *s)
{
    if (s->tty->input_ready == session_input)
        cz_shell_watch_input(s->tty, NULL, NULL);
    for (;;) {
        sh_job_t *j = jobs;
        while (j && j->sess != s)
            j = j->next;
        if (!j)
            return;
        j->refs++;
        j->sess = NULL;
        j->fg = false;
        if (!j->done && (!j->nohup || j->stop_req))
            job_signal(j, CZ_SIGTERM);  /* nobody could continue a stopped one */
        cz_waitq_wake_all(&j->wq);
        cz_waitq_wake_all(&changed);
        while (j->inflight)
            cz_waitq_wait(&j->wq, -1);
        if (j->done)
            job_reap(j);
        job_put(j);
    }
}

/* ======================= commands ==================================================== */
/* %N, %+, %%, %-, %name or nothing (the current job); NULL + message */
static sh_job_t *find_job(cz_tty_t *t, const char *cmd, const char *spec, tty_state_t *sess)
{
    sh_job_t *best = NULL;
    const char *p = spec ? spec : "%+";
    bool num = *p == '%' ? p[1] >= '0' && p[1] <= '9' : true;
    int v = num ? atoi(*p == '%' ? p + 1 : p) : 0;
    char mark = !strcmp(p, "%-") ? '-' : !strcmp(p, "%+") || !strcmp(p, "%%") || !strcmp(p, "%") ? '+' : 0;
    for (sh_job_t *j = jobs; j; j = j->next) {
        if (j->sess != sess || !j->num || j->done)
            continue;
        if (num ? j->num == v : mark ? job_mark(j) == mark : !strncmp(j->text, p + 1, strlen(p + 1))) {
            best = j;
            break;
        }
    }
    if (!best && spec)
        cz_tty_printf(t, "%s: %s: no such job\n", cmd, spec);
    else if (!best)
        cz_tty_printf(t, "%s: no current job\n", cmd);
    return best;
}

/* The session of an interactive shell's own command line, or NULL + message. */
static tty_state_t *fg_session(cz_tty_t *t, const char *cmd)
{
    tty_state_t *s = sh_state_get(t);
    if (s && !s->job && s->shell && s->shell == cz_thread_self())
        return s;
    cz_tty_printf(t, "%s: no job control here\n", cmd);
    return NULL;
}

static int cmd_jobs(cz_tty_t *t, int argc, char **argv)
{
    sh_opt_t o;
    if (sh_getopt(t, argc, argv, "la", &o) < 0)
        return 2;
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    tty_state_t *sess = session_of(s);
    int n = 0;
    for (sh_job_t *j = jobs; j; j = j->next)
        n++;
    char (*lines)[160] = cz_malloc((size_t)(n + 1) * 160);   /* printing may block: take a snapshot */
    if (!lines)
        return cz_shell_error(t, "jobs", NULL, -CZ_ENOMEM);
    int k = 0;
    for (sh_job_t *j = jobs; j; j = j->next)
        if (j->num && (o.on['a'] || j->sess == sess) && (!j->done || !j->notified)) {
            job_line(j, lines[k++], 160, o.on['l'] || o.on['a']);
            j->notified |= j->done;
        }
    while (k)
        cz_tty_printf(t, "%s\n", lines[--k]);
    cz_free(lines);
    return 0;
}
CZ_SHELL_CMD(jobs, "jobs [-l] [-a] - list jobs (-l: with their pid, -a: of all sessions)", cmd_jobs);

static int cmd_fg(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = fg_session(t, "fg");
    sh_job_t *j = s ? find_job(t, "fg", argc > 1 ? argv[1] : NULL, s) : NULL;
    if (!j)
        return 1;
    j->refs++;
    cz_tty_printf(t, "%s\n", j->text);
    if (j->done) {                      /* it ended while that was printed */
        int st = j->status;
        job_put(j);
        return st;
    }
    job_put(j);
    j->fg = true;
    j->notified = true;
    j->order = ++next_order;
    move_input(j->st, s);
    job_cont(j);
    return wait_fg(s, j);
}
CZ_SHELL_CMD(fg, "fg [%N] - bring a job to the foreground", cmd_fg);

static int cmd_bg(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = fg_session(t, "bg");
    sh_job_t *j = s ? find_job(t, "bg", argc > 1 ? argv[1] : NULL, s) : NULL;
    if (!j)
        return 1;
    j->notified = false;
    job_cont(j);
    char line[160];
    snprintf(line, sizeof(line), "[%d]%c %s &", j->num, job_mark(j), j->text);
    cz_tty_printf(t, "%s\n", line);
    return 0;
}
CZ_SHELL_CMD(bg, "bg [%N] - continue a stopped job in the background", cmd_bg);

static int cmd_kill(cz_tty_t *t, int argc, char **argv)
{
    enum { TERM, STOP, CONT } what = TERM;
    int i = 1, signo = CZ_SIGTERM;
    if (i < argc && argv[i][0] == '-') {
        const char *sig = argv[i++] + 1;
        if (!strncmp(sig, "SIG", 3))
            sig += 3;
        if (!strcmp(sig, "STOP") || !strcmp(sig, "TSTP"))
            what = STOP;
        else if (!strcmp(sig, "CONT"))
            what = CONT;
        else if (strcmp(sig, "TERM") && strcmp(sig, "INT") && strcmp(sig, "HUP") && strcmp(sig, "KILL") &&
                 !(*sig >= '0' && *sig <= '9')) {
            cz_tty_printf(t, "kill: unknown signal %s\n", sig);
            return 2;
        }
        if (!strcmp(sig, "INT") || !strcmp(sig, "2"))
            signo = CZ_SIGINT;
        else if (!strcmp(sig, "KILL") || !strcmp(sig, "9"))
            signo = CZ_SIGKILL;
    }
    if (i >= argc) {
        cz_tty_puts(t, "usage: kill [-INT|-KILL|-STOP|-CONT] %N|PID...\n");
        return 2;
    }
    tty_state_t *s = sh_state_get(t);
    int rc = 0;
    for (; s && i < argc; i++) {
        sh_job_t *j;
        if (argv[i][0] == '%') {
            j = find_job(t, "kill", argv[i], session_of(s));
        } else if (!(j = by_pid(atoi(argv[i])))) {
            /* a process that is no job of the shell */
            if (what != TERM)
                cz_tty_printf(t, "kill: %s: no such job\n", argv[i]);
            else if (cz_proc_kill(atoi(argv[i]), signo) < 0)
                cz_tty_printf(t, "kill: %s: no such process\n", argv[i]);
            else
                continue;
        }
        if (!j) {
            rc = 1;
        } else if (what == TERM) {
            job_signal(j, signo);
        } else if (what == CONT) {
            job_cont(j);
        } else if (sh_job_can_stop(j)) {
            j->why = NULL;
            j->stop_req = true;
            cz_waitq_wake_all(&j->wq);
        } else {
            cz_tty_printf(t, "kill: %s: cannot be stopped (no interactive session)\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}
CZ_SHELL_CMD(kill, "kill [-INT|-KILL|-STOP|-CONT] %N|PID... - end (stop, continue) jobs and processes", cmd_kill);

static int cmd_wait(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    if (!s)
        return 1;
    int rc = 0;
    for (int i = 1; i < argc || (i == 1 && argc == 1); i++) {
        int pid = 0;
        if (argc > 1) {
            sh_job_t *j = argv[i][0] == '%' ? find_job(t, "wait", argv[i], session_of(s)) : NULL;
            pid = j ? j->pid : argv[i][0] == '%' ? 0 : atoi(argv[i]);
            if (!pid) {
                rc = 127;
                continue;
            }
        }
        for (;;) {
            bool busy = false, found = false;
            for (sh_job_t *j = jobs; j; j = j->next) {
                if (pid ? j->pid != pid : j->owner != s->serial || j->stopped)
                    continue;
                found = true;
                busy |= !j->done;
                rc = !pid ? 0 : j->done ? j->status : j->stopped ? 148 : 0;
                if (pid && j->stopped)
                    busy = false;
            }
            if (!found && pid) {
                tty_state_t *sess = session_of(s);
                bool past = false;
                for (int k = 0; sess && k < SH_PAST; k++)
                    if (sess->past[k].pid == pid) {
                        rc = sess->past[k].status;
                        past = true;
                    }
                int r = past ? 0 : cz_proc_wait(pid, &rc, 0);   /* a process that is no job */
                busy = r == -CZ_ETIMEDOUT;
                if (r < 0)
                    rc = 127;
            }
            if (!busy)
                break;
            /* a job's end wakes this at once; Ctrl+C is looked for 4 times a second */
            cz_waitq_wait(&changed, 250);
            if (cz_shell_interrupted(t))
                return 130;
        }
    }
    return rc;
}
CZ_SHELL_CMD(wait, "wait [%N|PID...] - wait for background jobs", cmd_wait);

static int cmd_disown(cz_tty_t *t, int argc, char **argv)
{
    tty_state_t *s = sh_state_get(t);
    int rc = 0;
    for (int i = 1; s && (i < argc || i == 1); i++) {
        sh_job_t *j = find_job(t, "disown", i < argc ? argv[i] : NULL, session_of(s));
        if (!j)
            rc = 1;
        else if (j->stop_req) {
            cz_tty_printf(t, "disown: job %d is stopped: use bg first\n", j->num);
            rc = 1;
        } else
            j->nohup = true;
    }
    return rc;
}
CZ_SHELL_CMD(disown, "disown [%N...] - let a job go on after this session ends", cmd_disown);

static int cmd_nohup(cz_tty_t *t, int argc, char **argv)
{
    if (argc < 2) {
        cz_tty_puts(t, "usage: nohup COMMAND [ARG...] &\n");
        return 2;
    }
    const cz_shell_cmd_t *c = cz_shell_find(argv[1]);
    if (!c) {
        cz_tty_printf(t, "nohup: %s: command not found\n", argv[1]);
        return 127;
    }
    tty_state_t *s = sh_state_get(t);
    if (s && s->job)
        s->job->nohup = true;
    return sh_cmd_fn(s, c)(t, argc - 1, argv + 1);
}
CZ_SHELL_CMD(nohup, "nohup COMMAND [ARG...] & - run a job that outlives this session", cmd_nohup);

static int cmd_logs(cz_tty_t *t, int argc, char **argv)
{
    if (argc != 2) {
        cz_tty_puts(t, "usage: logs %N|PID\n");
        return 2;
    }
    tty_state_t *s = sh_state_get(t), *sess = s ? session_of(s) : NULL;
    bool num = argv[1][0] == '%';
    int v = atoi(argv[1] + num);
    u32 home = sess ? sess->serial : 0;
    const char *ring = NULL;
    size_t rpos = 0, n = 0;
    for (sh_job_t *j = jobs; j && !ring; j = j->next)
        if (j->ring && (num ? j->num == v && j->home == home : j->pid == v)) {
            ring = j->ring;
            rpos = j->rpos;
            n = j->rlen;
        }
    for (int i = 0; i < MAX_LOGS && !ring; i++)
        if (old_logs[i].ring && (num ? old_logs[i].num == v && old_logs[i].home == home : old_logs[i].pid == v)) {
            ring = old_logs[i].ring;
            rpos = old_logs[i].rpos;
            n = old_logs[i].rlen;
        }
    if (!ring) {
        cz_tty_printf(t, "logs: %s: no such background job\n", argv[1]);
        return 1;
    }
    char *buf = cz_malloc(n + 1);       /* the job may write or end while this prints */
    if (!buf)
        return cz_shell_error(t, "logs", NULL, -CZ_ENOMEM);
    for (size_t k = 0; k < n; k++)
        buf[k] = ring[(rpos + k) % LOG_CAP];
    cz_tty_write(t, buf, n);
    if (n && buf[n - 1] != '\n')
        cz_tty_puts(t, "\n");
    cz_free(buf);
    return 0;
}
CZ_SHELL_CMD(logs, "logs %N|PID - output of a background job (last 16 KiB)", cmd_logs);
