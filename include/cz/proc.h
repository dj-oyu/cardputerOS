/* Processes: containers for threads, handles, tracked memory and an exit
 * code (owner: kernel).  See docs/MULTITASKING.md.
 *
 * A process is not an address space and not a security boundary: every
 * thread still shares the one address space and a crash still panics.  It
 * groups the threads of one program so that the program can be listed,
 * stopped and cleaned up as a whole.
 *
 *   - A program's helper threads join its process with cz_proc_thread_create().
 *     Threads of cz_thread_create() belong to PID 0, the kernel, whoever makes
 *     them: a driver or service may start its worker on its first use.
 *   - A process ends when its main function returns (or calls cz_proc_exit).
 *     Its other threads are asked to stop (CZ_SIGKILL) and waited for; then,
 *     on the main thread, the atexit functions run (last first), every open
 *     handle is closed (last first) and every tracked allocation is freed.
 *   - Signals are flags, not interrupts.  Code checks cz_proc_stopping() (the
 *     shell's cz_shell_interrupted() does), sleeps with cz_proc_sleep_ms(), or
 *     has its event loop woken through cz_proc_set_notify().  Nothing is ever
 *     destroyed by force: a process that ignores CZ_SIGKILL for
 *     CZ_PROC_KILL_GRACE_MS is reported as unresponsive and keeps its PID.
 *   - The exit code stays (zombie) until cz_proc_wait() reaps it, unless the
 *     process was spawned with CZ_PROC_F_AUTOREAP.  At most CZ_PROC_ZOMBIES
 *     zombies are kept; beyond that the oldest is reaped.
 *
 * Thread context only, like the rest of the kernel API.                     */
#pragma once
#include <cz/kernel.h>

typedef int cz_pid_t;
typedef struct cz_proc cz_proc_t;
typedef int (*cz_proc_main_fn)(void *arg);   /* return value = exit code */

enum { CZ_SIGINT = 2, CZ_SIGKILL = 9, CZ_SIGTERM = 15 };
enum { CZ_PROC_RUNNING = 0, CZ_PROC_STOPPING, CZ_PROC_EXITING, CZ_PROC_ZOMBIE };

#define CZ_PROC_MAX            32     /* processes at a time (zombies included) */
#define CZ_PROC_HANDLES        64     /* open handles per process              */
#define CZ_PROC_ZOMBIES        16
#define CZ_PROC_KILL_GRACE_MS  5000
#define CZ_PROC_F_AUTOREAP     1u     /* no zombie: nobody will cz_proc_wait */

typedef struct {
    const char     *name;        /* shown by ps -p                             */
    cz_proc_main_fn main;
    void           *arg;
    int             prio;        /* main thread's priority (CZ_PRIO_*)        */
    size_t          stack_size;  /* 0 = CZ_STACK_DEFAULT                       */
    size_t          mem_limit;   /* bytes of tracked memory; 0 = no limit     */
    u32             flags;       /* CZ_PROC_F_*                                */
} cz_proc_spec_t;

/* Start a process; its main thread runs once the caller blocks or yields.
 * Returns the PID (> 0), -CZ_EINVAL or -CZ_ENOMEM (no memory, table full). */
cz_pid_t   cz_proc_spawn(const cz_proc_spec_t *spec);
cz_proc_t *cz_proc_self(void);                 /* NULL in the kernel (PID 0) */
cz_pid_t   cz_proc_getpid(void);               /* 0 in the kernel            */
/* End the calling process with code.  From its main thread this does the
 * cleanup at once; from another thread it records the code, asks the
 * process to stop and ends the calling thread. */
CZ_NORETURN void cz_proc_exit(int code);

/* Send CZ_SIGINT / CZ_SIGTERM / CZ_SIGKILL.  0, -CZ_ENOENT (no such running
 * process) or -CZ_EINVAL.  Wakes cz_proc_sleep_ms() and posts the notify
 * semaphore. */
int  cz_proc_kill(cz_pid_t pid, int sig);
/* Wait for pid to end (timeout_ms -1 = forever), store its exit code and
 * reap it.  0, -CZ_ETIMEDOUT, -CZ_ENOENT. */
int  cz_proc_wait(cz_pid_t pid, int *status, int timeout_ms);

/* The calling process was asked to stop (INT, TERM or KILL pending, or it
 * is exiting).  Always false in the kernel. */
bool cz_proc_stopping(void);
u32  cz_proc_signals(void);                    /* pending: bit (1u << sig)   */
void cz_proc_clear_signal(int sig);            /* e.g. after handling SIGINT */
/* Sleep up to ms; returns true at once / early if the process is asked to
 * stop.  In the kernel it is cz_sleep_ms() and returns false. */
bool cz_proc_sleep_ms(u32 ms);
/* An event loop's semaphore, posted on every signal (NULL to clear). */
void cz_proc_set_notify(cz_sem_t *sem);
/* cz_thread_create() for a helper of the calling process: a thread of that
 * process, at most at the caller's priority.  The process ends only after it,
 * so it must watch cz_proc_stopping() or end by itself.  In the kernel it is
 * cz_thread_create(). */
cz_thread_t *cz_proc_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack_size, int prio);
/* Move thread t into process pid (for accounting; 0 = the kernel). */
int  cz_proc_adopt_thread(cz_pid_t pid, cz_thread_t *t);

typedef struct {
    cz_pid_t pid, ppid;
    char     name[24];
    int      state;              /* CZ_PROC_*                                 */
    bool     unresponsive;       /* ignores KILL for CZ_PROC_KILL_GRACE_MS    */
    int      threads;            /* live threads                              */
    int      exit_code;          /* zombies                                   */
    u32      signals;            /* pending (bit per signal)                  */
    u64      start_us;           /* cz_time_us() at spawn                     */
    u64      cpu_us;             /* all its threads, dead ones included       */
    u32      timer_wakes;        /* idem (see cz_thread_info_t)               */
    size_t   mem_used, mem_peak, mem_limit;   /* tracked memory               */
    int      handles;            /* open handles                              */
} cz_proc_info_t;
int  cz_proc_list(cz_proc_info_t *out, int max);   /* PID order; returns count */
int  cz_proc_info(cz_pid_t pid, cz_proc_info_t *out);

/* ---- handles ------------------------------------------------------------
 * Anything a process opens that must be closed if it ends without closing
 * it (a socket, a file, a timer).  A handle is a small int, private to the
 * process.  close() runs on the process's main thread during the cleanup.  */
typedef struct {
    const char *kind;                          /* "socket", "file", ...      */
    void (*close)(void *obj);
} cz_handle_ops_t;
int   cz_handle_add(const cz_handle_ops_t *ops, void *obj);  /* >= 0, -CZ_ENOMEM, -CZ_ENOSYS (kernel) */
void *cz_handle_get(int h, const cz_handle_ops_t *ops);      /* NULL: no such handle of that kind */
void *cz_handle_take(int h, const cz_handle_ops_t *ops);     /* remove without closing */
int   cz_handle_close(int h);                                 /* 0 or -CZ_ENOENT */

/* Run fn(arg) during the cleanup (last registered first).  -CZ_ENOSYS in
 * the kernel. */
int   cz_proc_atexit(void (*fn)(void *arg), void *arg);

/* ---- tracked memory -------------------------------------------------------
 * Counted against the calling process's mem_limit and freed when it ends.
 * Free a block only from the process that allocated it, and not after it has
 * ended.  In the kernel these behave like cz_malloc() (16-byte aligned). */
void  *cz_proc_malloc(size_t n);
void  *cz_proc_calloc(size_t n, size_t size);
void  *cz_proc_realloc(void *p, size_t n);
void   cz_proc_free(void *p);
size_t cz_proc_usable_size(void *p);
