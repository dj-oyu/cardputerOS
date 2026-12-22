/* Background jobs: `cmd &`, jobs, kill, wait, logs.
 *
 * A job is one command run in its own process (include/cz/proc.h) on a
 * virtual tty: stdin is at end of file, output goes to a ring buffer that
 * `logs` prints, and the session (cwd, variables) is a copy of the one that
 * started it.  A job does not belong to its session: it keeps running after
 * an SSH session closes.  Jobs are listed for every session.              */
#include "sh_priv.h"
#include <cz/proc.h>

#define MAX_JOBS    16
#define LOG_CAP     (16 * 1024)
#define JOB_STACK   (64 * 1024)
#define WAIT_POLL_MS 100

enum { J_RUNNING = 0, J_DONE };

typedef struct job {
    cz_tty_t   tty;              /* first: the virtual tty */
    int        id;               /* %N */
    cz_pid_t   pid;
    int        state;
    int        rc;
    int        sig;              /* last signal sent with kill, 0 = none */
    u64        start_us, end_us;
    char       line[96];         /* for jobs */
    sh_cmd_t   cmd;              /* argv points into store */
    char      *store;
    char      *ring;
    size_t     rpos, rlen;       /* oldest byte, bytes held */
    cz_waitq_t done_wq;
} job_t;

static job_t *jobs[MAX_JOBS];
static int next_job_id = 1;

/* ---- the virtual tty --------------------------------------------------------- */
static int vt_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    /* no input ever: a blocking read sees end of file; a timed read (the
     * shell's input polling, cz_shell_sleep) waits but ends early on kill */
    if (timeout_ms < 0 || cz_proc_stopping())
        return -CZ_ECLOSED;
    if (timeout_ms > 0 && cz_proc_sleep_ms((u32)timeout_ms))
        return -CZ_ECLOSED;
    return 0;
}

static int vt_write(cz_tty_t *t, const void *buf, size_t n)
{
    job_t *j = (job_t *)t;
    const u8 *p = buf;
    if (n >= LOG_CAP) {               /* keep only the tail */
        p += n - LOG_CAP;
        n = LOG_CAP;
    }
    for (size_t k = 0; k < n; k++) {
        size_t at = (j->rpos + j->rlen) % LOG_CAP;
        j->ring[at] = (char)p[k];
        if (j->rlen < LOG_CAP)
            j->rlen++;
        else
            j->rpos = (j->rpos + 1) % LOG_CAP;
    }
    return (int)(n == 0 ? 0 : (int)n);
}

static void vt_size(cz_tty_t *t, int *cols, int *rows)
{
    *cols = 80;
    *rows = 24;
}

/* ---- table ----------------------------------------------------------------------- */
static void job_free(job_t *j)
{
    cz_free(j->store);
    cz_free(j->ring);
    cz_free(j);
}

/* a free slot, evicting the oldest finished job if needed */
static int job_slot(void)
{
    int oldest = -1;
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i])
            return i;
        if (jobs[i]->state == J_DONE && (oldest < 0 || jobs[i]->id < jobs[oldest]->id))
            oldest = i;
    }
    if (oldest >= 0) {
        job_free(jobs[oldest]);
        jobs[oldest] = NULL;
    }
    return oldest;
}

static job_t *job_by_id(int id)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i] && jobs[i]->id == id)
            return jobs[i];
    return NULL;
}

static job_t *job_by_pid(cz_pid_t pid)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i] && jobs[i]->pid == pid)
            return jobs[i];
    return NULL;
}

/* "%N" or a PID; *jp is the job if there is one */
static int parse_target(cz_tty_t *t, const char *cmd, const char *arg, cz_pid_t *pid, job_t **jp)
{
    char *end;
    *jp = NULL;
    if (arg[0] == '%') {
        long id = strtol(arg + 1, &end, 10);
        job_t *j = *end ? NULL : job_by_id((int)id);
        if (!j) {
            cz_tty_printf(t, "%s: %s: no such job\n", cmd, arg);
            return -1;
        }
        *jp = j;
        *pid = j->pid;
        return 0;
    }
    long v = strtol(arg, &end, 10);
    if (*end || v <= 0) {
        cz_tty_printf(t, "%s: %s: expected a PID or %%N\n", cmd, arg);
        return -1;
    }
    *pid = (cz_pid_t)v;
    *jp = job_by_pid(*pid);
    return 0;
}

/* ---- starting a job ----------------------------------------------------------------- */
static int job_main(void *arg)
{
    job_t *j = arg;
    int rc = sh_run_parsed(&j->tty, &j->cmd);
    cz_tty_release(&j->tty);
    j->rc = rc;
    j->end_us = cz_time_us();
    j->state = J_DONE;
    cz_waitq_wake_all(&j->done_wq);
    return rc;
}

/* Deep-copy the parsed command: the caller's store is reused for the next one. */
static int copy_cmd(job_t *j, const sh_cmd_t *c)
{
    size_t need = 0;
    for (int i = 0; i < c->argc; i++)
        need += strlen(c->argv[i]) + 1;
    if (c->redir_path)
        need += strlen(c->redir_path) + 1;
    j->store = cz_malloc(need ? need : 1);
    if (!j->store)
        return -CZ_ENOMEM;
    char *w = j->store;
    j->cmd = *c;
    for (int i = 0; i < c->argc; i++) {
        size_t n = strlen(c->argv[i]) + 1;
        memcpy(w, c->argv[i], n);
        j->cmd.argv[i] = w;
        w += n;
    }
    j->cmd.argv[c->argc] = NULL;
    if (c->redir_path) {
        memcpy(w, c->redir_path, strlen(c->redir_path) + 1);
        j->cmd.redir_path = w;
    }
    j->cmd.sep = SH_SEP_END;
    /* the line shown by jobs */
    size_t at = 0;
    for (int i = 0; i < c->argc && at + 1 < sizeof(j->line); i++)
        at += (size_t)snprintf(j->line + at, sizeof(j->line) - at, "%s%s", i ? " " : "", c->argv[i]);
    return 0;
}

const cz_shell_job_t *sh_job_spec(const cz_shell_cmd_t *cmd)
{
    extern const cz_shell_job_entry_t __shell_job_start[], __shell_job_end[];
    for (const cz_shell_job_entry_t *e = __shell_job_start; e < __shell_job_end; e++)
        if (e->cmd == cmd) return e->job;
    return NULL;
}

int sh_job_start(cz_tty_t *t, const sh_cmd_t *c)
{
    const char *name = c->argv[c->nassign];
    const cz_shell_cmd_t *cmd = c->argc > c->nassign ? cz_shell_find(name) : NULL;
    if (c->argc > c->nassign && !cmd) {
        cz_tty_printf(t, "%s: command not found\n", name);
        return 127;
    }
    int slot = job_slot();
    if (slot < 0) {
        cz_tty_printf(t, "sh: too many jobs (%d running)\n", MAX_JOBS);
        return 1;
    }
    job_t *j = cz_calloc(1, sizeof(*j));
    if (!j || !(j->ring = cz_malloc(LOG_CAP)) || copy_cmd(j, c) < 0) {
        if (j)
            job_free(j);
        return cz_shell_error(t, "sh", NULL, -CZ_ENOMEM);
    }
    j->tty.read = vt_read;
    j->tty.write = vt_write;
    j->tty.get_size = vt_size;
    cz_waitq_init(&j->done_wq);
    if (sh_state_clone(t, &j->tty) < 0) {
        cz_tty_release(&j->tty);
        job_free(j);
        return cz_shell_error(t, "sh", NULL, -CZ_ENOMEM);
    }
    const cz_shell_job_t *job = sh_job_spec(cmd);
    cz_proc_spec_t spec = {
        .name = c->argc > c->nassign ? name : "sh",
        .main = job_main,
        .arg = j,
        .prio = CZ_PRIO_LOW,
        .stack_size = job ? CZ_MAX(JOB_STACK, job->stack_size) : JOB_STACK,
        .flags = CZ_PROC_F_AUTOREAP,
    };
    j->start_us = cz_time_us();
    cz_pid_t pid = cz_proc_spawn(&spec);
    if (pid < 0) {
        cz_tty_release(&j->tty);
        job_free(j);
        return cz_shell_error(t, "sh", NULL, pid);
    }
    j->pid = pid;
    j->id = next_job_id++;
    jobs[slot] = j;
    cz_tty_printf(t, "[%d] %d\n", j->id, (int)pid);
    return 0;
}

/* ---- commands ------------------------------------------------------------------------- */
static const char *job_state(job_t *j, char *buf, size_t n)
{
    if (j->state == J_DONE) {
        if (j->sig && j->rc != 0)
            snprintf(buf, n, "killed(%d)", j->rc);
        else
            snprintf(buf, n, "done(%d)", j->rc);
        return buf;
    }
    cz_proc_info_t pi;
    if (cz_proc_info(j->pid, &pi) == 0 && pi.unresponsive)
        return "unresponsive";
    return j->sig ? "stopping" : "running";
}

static int cmd_jobs(cz_tty_t *t, int argc, char **argv)
{
    job_t *list[MAX_JOBS];
    int n = 0;
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i])
            list[n++] = jobs[i];
    for (int i = 1; i < n; i++)
        for (int k = i; k > 0 && list[k - 1]->id > list[k]->id; k--) {
            job_t *x = list[k];
            list[k] = list[k - 1];
            list[k - 1] = x;
        }
    u64 now = cz_time_us();
    for (int i = 0; i < n; i++) {
        job_t *j = list[i];
        char st[24];
        u64 secs = ((j->state == J_DONE ? j->end_us : now) - j->start_us) / 1000000;
        cz_tty_printf(t, "[%d] %5d %-12s %5llus  %s\n", j->id, (int)j->pid, job_state(j, st, sizeof(st)),
                      (unsigned long long)secs, j->line);
    }
    return 0;
}
CZ_SHELL_CMD(jobs, "jobs - list background jobs (cmd &)", cmd_jobs);

static int signal_arg(const char *s)
{
    if (s[0] == '-')
        s++;
    if (!strcmp(s, "INT") || !strcmp(s, "SIGINT") || !strcmp(s, "2"))
        return CZ_SIGINT;
    if (!strcmp(s, "TERM") || !strcmp(s, "SIGTERM") || !strcmp(s, "15"))
        return CZ_SIGTERM;
    if (!strcmp(s, "KILL") || !strcmp(s, "SIGKILL") || !strcmp(s, "9"))
        return CZ_SIGKILL;
    return -1;
}

static int cmd_kill(cz_tty_t *t, int argc, char **argv)
{
    int sig = CZ_SIGTERM;
    int i = 1;
    if (i < argc && argv[i][0] == '-' && argv[i][1]) {
        sig = signal_arg(argv[i]);
        if (sig < 0) {
            cz_tty_printf(t, "kill: %s: unknown signal (INT, TERM, KILL)\n", argv[i]);
            return 2;
        }
        i++;
    }
    if (i >= argc) {
        cz_tty_puts(t, "usage: kill [-INT|-TERM|-KILL] PID|%N...\n");
        return 2;
    }
    int rc = 0;
    for (; i < argc; i++) {
        cz_pid_t pid;
        job_t *j;
        if (parse_target(t, "kill", argv[i], &pid, &j) < 0) {
            rc = 1;
            continue;
        }
        int r = cz_proc_kill(pid, sig);
        if (r < 0) {
            cz_tty_printf(t, "kill: %s: no such process\n", argv[i]);
            rc = 1;
        } else if (j) {
            j->sig = sig;
        }
    }
    return rc;
}
CZ_SHELL_CMD(kill, "kill [-INT|-TERM|-KILL] PID|%N... - ask a process to stop", cmd_kill);

/* Wait for one job or process, Ctrl+C stops waiting.  Returns its status,
 * 130 when interrupted, or -1 when there is nothing to wait for. */
static int wait_one(cz_tty_t *t, cz_pid_t pid, job_t *j)
{
    for (;;) {
        if (j) {
            if (j->state == J_DONE)
                return j->rc;
            cz_waitq_wait(&j->done_wq, WAIT_POLL_MS);
        } else {
            int st;
            int r = cz_proc_wait(pid, &st, WAIT_POLL_MS);
            if (r == 0)
                return st;
            if (r != -CZ_ETIMEDOUT)
                return -1;
        }
        if (cz_shell_interrupted(t))
            return 130;
    }
}

static int cmd_wait(cz_tty_t *t, int argc, char **argv)
{
    if (argc == 1) {                       /* every running job */
        int rc = 0;
        for (int i = 0; i < MAX_JOBS; i++) {
            job_t *j = jobs[i];
            if (!j || j->state == J_DONE)
                continue;
            rc = wait_one(t, j->pid, j);
            if (rc == 130 && cz_shell_interrupted(t))
                return 130;
            i = -1;                        /* the table may have changed */
        }
        return rc;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        cz_pid_t pid;
        job_t *j;
        if (parse_target(t, "wait", argv[i], &pid, &j) < 0)
            return 127;
        rc = wait_one(t, pid, j);
        if (rc < 0) {
            cz_tty_printf(t, "wait: %s: no such process\n", argv[i]);
            return 127;
        }
        if (rc == 130 && cz_shell_interrupted(t))
            return 130;
    }
    return rc;
}
CZ_SHELL_CMD(wait, "wait [PID|%N...] - wait for background jobs, print nothing, return the status", cmd_wait);

static int cmd_logs(cz_tty_t *t, int argc, char **argv)
{
    if (argc != 2) {
        cz_tty_puts(t, "usage: logs PID|%N\n");
        return 2;
    }
    cz_pid_t pid;
    job_t *j;
    if (parse_target(t, "logs", argv[1], &pid, &j) < 0)
        return 1;
    if (!j) {
        cz_tty_printf(t, "logs: %s: not a background job\n", argv[1]);
        return 1;
    }
    /* copy first: the job may write while we print */
    size_t n = j->rlen;
    char *buf = cz_malloc(n + 1);
    if (!buf)
        return cz_shell_error(t, "logs", NULL, -CZ_ENOMEM);
    for (size_t k = 0; k < n; k++)
        buf[k] = j->ring[(j->rpos + k) % LOG_CAP];
    cz_tty_write(t, buf, n);
    if (n && buf[n - 1] != '\n')
        cz_tty_puts(t, "\n");
    cz_free(buf);
    return 0;
}
CZ_SHELL_CMD(logs, "logs PID|%N - output of a background job (last 16 KiB)", cmd_logs);
