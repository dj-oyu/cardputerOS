/* Per-tty shell state and job control, shared by shell.c and sh_jobs.c. */
#pragma once
#include "sh_priv.h"

typedef struct sh_var {
    struct sh_var *next;
    char *name, *value;
} sh_var_t;

typedef struct sh_job sh_job_t;

#define SH_PAST 16

/* Per-tty state: input queue, key decoder, history and the shell session.
 * A job (sh_jobs.c) has a tty and a state of its own: a copy of the session's
 * directory and variables, its own interrupt flag and type-ahead. */
typedef struct tty_state {
    struct tty_state *next;
    cz_tty_t *tty;
    u8     in[256];
    size_t in_pos, in_len;
    sh_keydec_t dec;
    bool   closed;
#ifdef CZ_IME_SKK
    bool   noecho;                /* a password is being typed */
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
    /* jobs */
    sh_job_t *job;                /* the state of this job; NULL: of a session */
    cz_thread_t *shell;           /* session: the thread in cz_shell_run, NULL: not interactive */
    sh_ledit_t *rl;               /* session: the line editor on the screen */
    cz_mutex_t out_mx;            /* session: the line editor vs. the output of jobs */
    int    last_bg;               /* $! */
    u32    serial;                /* names this state as the owner of jobs */
    struct { int pid, status; } past[SH_PAST];   /* ended jobs, for `wait PID` */
    int    npast;
} tty_state_t;

struct sh_job {
    sh_job_t *next;               /* all jobs of all sessions */
    cz_tty_t tty;                 /* what its commands get; priv = the job */
    tty_state_t *sess;            /* NULL: the session is gone (output dropped, input at its end) */
    tty_state_t *st;              /* its own state */
    u32    owner;                 /* serial of the state that started it */
    int    num;                   /* %N, 0 until it is in the job table */
    int    pid;
    u32    order;                 /* the highest is %+ */
    char  *text;
    int    refs;
    int    inflight;              /* calls into the session's tty right now */
    int    status;
    bool   fg;                    /* owns the terminal's input */
    bool   inherit;               /* started in the foreground, never stopped: cd, NAME=value... reach the session */
    bool   stop_req, stopped;     /* asked to stop; a thread of it arrived at a stop point */
    bool   killed;
    bool   nohup;                 /* survives its session */
    bool   raw;                   /* its command reads keys itself: Ctrl+Z is a key like any other */
    bool   reading;               /* a thread of it is in the session tty's read */
    bool   done, notified;
    const char *why;              /* "tty input"... with stopped */
    bool   proc;                  /* `cmd &`: a process (cz/proc.h), pid is its PID */
    const cz_shell_job_t *spec;   /* the command's own entry for background jobs */
    u32    home;                  /* serial of its session, also after that is gone */
    char  *ring;                  /* `cmd &`: the last output, for `logs` */
    size_t rpos, rlen;
    cz_waitq_t wq;
    char   held[256];             /* an unfinished output line while the user edits a command */
    size_t nheld;
};

/* shell.c */
tty_state_t *sh_state_find(cz_tty_t *t);
tty_state_t *sh_state_get(cz_tty_t *t);
tty_state_t *sh_state_new(cz_tty_t *t);          /* NULL: out of memory */
void sh_state_free(tty_state_t *s);
int  sh_var_set(tty_state_t *s, const char *name, const char *value);
void sh_vars_free(tty_state_t *s);
int  sh_next_pid(void);
/* Bytes for the front of the type-ahead queue. */
void sh_unread(tty_state_t *s, const void *buf, size_t n);
/* Look for Ctrl+C / Ctrl+Z, waiting up to timeout_ms; the rest is type-ahead. */
void sh_poll_input(tty_state_t *s, int timeout_ms);
cz_shell_fn sh_cmd_fn(tty_state_t *s, const cz_shell_cmd_t *cmd);
const cz_shell_job_t *sh_text_spec(tty_state_t *s, const char *text);

/* sh_jobs.c */
const cz_shell_job_t *sh_job_spec(const cz_shell_cmd_t *cmd);
void sh_job_watch(sh_job_t *j);                  /* input at the session's tty calls j->tty.input_ready */
bool sh_jobs_noecho(tty_state_t *s);             /* the foreground job reads a password */
int  sh_job_read(sh_job_t *j, void *buf, size_t n, int timeout_ms, bool poll);
void sh_job_stop_point(sh_job_t *j);             /* waits here while the job is stopped */
void sh_job_stop(sh_job_t *j, const char *why);  /* stop the calling thread's job now */
bool sh_job_can_stop(sh_job_t *j);
/* Run text (one pipeline) in the foreground of the interactive session s:
 * false when no job could be started, else *status. */
bool sh_job_run_fg(tty_state_t *s, const char *text, size_t len, int *status);
/* Start text in the background; prints "[1] 23" in interactive sessions. */
int  sh_job_run_bg(tty_state_t *s, cz_tty_t *t, const char *text, size_t len);
void sh_jobs_notify(tty_state_t *s);             /* "[1]+ Done ..." before a prompt */
int  sh_jobs_active(tty_state_t *s);             /* jobs that the end of s would end */
void sh_jobs_finish(tty_state_t *s);             /* a session without a shell: wait for its jobs */
void sh_jobs_end(tty_state_t *s);                /* s goes away: end or detach its jobs */
