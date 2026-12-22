/* Processes: PID table, life cycle, signals, handles, atexit, tracked memory.
 * See include/cz/proc.h and docs/MULTITASKING.md.
 *
 * Concurrency: the kernel is cooperative, so code here that does not block
 * runs atomically with respect to other threads.  The cz__proc_thread_*
 * hooks are called by the scheduler with IRQs masked (from thread context,
 * never from an IRQ handler): they only count and wake.                   */
#include <cz/proc.h>
#include <cz/mem.h>
#include <string.h>
#include "sched_priv.h"

#define PROC_MAGIC  0x50524f43u   /* "PROC" */
#define MEM_MAGIC   0x4d454d50u   /* "MEMP" */
#define SIGBIT(s)   (1u << (s))
#define STOP_SIGS   (SIGBIT(CZ_SIGINT) | SIGBIT(CZ_SIGTERM) | SIGBIT(CZ_SIGKILL))

typedef struct atexit_ent {
    struct atexit_ent *next;
    void (*fn)(void *);
    void *arg;
} atexit_ent_t;

/* 48 bytes: keeps the payload 16-byte aligned */
typedef struct {
    cz_list_t  node;
    cz_proc_t *p;
    size_t     size;
    u32        magic;
    u32        pad[3];
} mhdr_t;
_Static_assert(sizeof(mhdr_t) % 16 == 0, "mhdr_t size");

struct cz_proc {
    u32          magic;
    cz_pid_t     pid, ppid;
    char         name[24];
    int          state;
    u32          flags;
    int          exit_code;
    bool         exit_set;        /* cz_proc_exit from a non-main thread */
    bool         in_table;
    u32          sig;
    u64          start_us, kill_us, zombie_us;
    int          threads;
    int          refs;            /* waiters in cz_proc_wait */
    u64          dead_cpu_us;
    u32          dead_wakes;
    cz_waitq_t   thr_wq;          /* main thread waits for the others */
    cz_waitq_t   exit_wq;         /* cz_proc_wait */
    cz_waitq_t   sig_wq;          /* cz_proc_sleep_ms */
    cz_sem_t    *notify;
    cz_proc_main_fn main;
    void        *arg;
    cz_thread_t *main_thr;
    struct { const cz_handle_ops_t *ops; void *obj; } h[CZ_PROC_HANDLES];
    int          nhandles;
    atexit_ent_t *atexit;
    cz_list_t    mem;
    size_t       mem_used, mem_peak, mem_limit;
};

static cz_proc_t *table[CZ_PROC_MAX];
static cz_pid_t next_pid = 1;

/* ---- table ------------------------------------------------------------------- */
static cz_proc_t *find(cz_pid_t pid)
{
    if (pid <= 0)
        return NULL;
    for (int i = 0; i < CZ_PROC_MAX; i++)
        if (table[i] && table[i]->pid == pid)
            return table[i];
    return NULL;
}

static cz_pid_t alloc_pid(void)
{
    for (int tries = 0; tries < 32768; tries++) {
        cz_pid_t pid = next_pid++;
        if (next_pid >= 32768)
            next_pid = 1;
        if (!find(pid))
            return pid;
    }
    return -CZ_ENOMEM;
}

static void proc_free(cz_proc_t *p)
{
    p->magic = 0;
    cz_free(p);
}

/* remove from the table; the struct goes when the last waiter lets go */
static void reap(cz_proc_t *p)
{
    for (int i = 0; i < CZ_PROC_MAX; i++)
        if (table[i] == p)
            table[i] = NULL;
    p->in_table = false;
    if (p->refs == 0)
        proc_free(p);
}

static void zombie_cap(void)
{
    int n = 0;
    cz_proc_t *oldest = NULL;
    for (int i = 0; i < CZ_PROC_MAX; i++) {
        cz_proc_t *z = table[i];
        if (!z || z->state != CZ_PROC_ZOMBIE)
            continue;
        n++;
        if (!oldest || z->zombie_us < oldest->zombie_us)
            oldest = z;
    }
    if (n > CZ_PROC_ZOMBIES && oldest)
        reap(oldest);
}

/* ---- scheduler hooks (IRQs masked) --------------------------------------------- */
void cz__proc_thread_added(struct cz_proc *p) { p->threads++; }

void cz__proc_thread_moved_out(struct cz_proc *p, u64 cpu_us, u32 timer_wakes)
{
    p->threads--;
    p->dead_cpu_us += cpu_us;
    p->dead_wakes += timer_wakes;
    cz_waitq_wake_all(&p->thr_wq);
}

void cz__proc_thread_exited(struct cz_proc *p, u64 cpu_us, u32 timer_wakes)
{
    cz__proc_thread_moved_out(p, cpu_us, timer_wakes);
}

int cz__proc_pid(struct cz_proc *p) { return p->pid; }

/* ---- signals ------------------------------------------------------------------- */
static void deliver(cz_proc_t *p, int sig)
{
    p->sig |= SIGBIT(sig);
#ifdef CZ_POOL_RESIDENT
    if (SIGBIT(sig) & STOP_SIGS) cz__pool_cancel_proc(p);
#endif
    if (sig == CZ_SIGKILL && !p->kill_us)
        p->kill_us = cz_time_us();
    if (p->state == CZ_PROC_RUNNING && (sig == CZ_SIGTERM || sig == CZ_SIGKILL))
        p->state = CZ_PROC_STOPPING;
    cz_waitq_wake_all(&p->sig_wq);
    cz__port_signal(p);
    if (p->notify)
        cz_sem_post(p->notify);
}

int cz_proc_kill(cz_pid_t pid, int sig)
{
    if (sig != CZ_SIGINT && sig != CZ_SIGTERM && sig != CZ_SIGKILL)
        return -CZ_EINVAL;
    cz_proc_t *p = find(pid);
    if (!p || p->state == CZ_PROC_ZOMBIE)
        return -CZ_ENOENT;
    deliver(p, sig);
    return 0;
}

cz_proc_t *cz_proc_self(void) { return cz__thread_proc(cz_thread_self()); }

cz_pid_t cz_proc_getpid(void)
{
    cz_proc_t *p = cz_proc_self();
    return p ? p->pid : 0;
}

bool cz_proc_stopping(void)
{
    cz_proc_t *p = cz_proc_self();
    return p && ((p->sig & STOP_SIGS) || p->state >= CZ_PROC_EXITING);
}

u32 cz_proc_signals(void)
{
    cz_proc_t *p = cz_proc_self();
    return p ? p->sig : 0;
}

void cz_proc_clear_signal(int sig)
{
    cz_proc_t *p = cz_proc_self();
    if (p && sig > 0 && sig < 32)
        p->sig &= ~SIGBIT(sig);
}

bool cz_proc_sleep_ms(u32 ms)
{
    cz_proc_t *p = cz_proc_self();
    if (!p) {
        cz_sleep_ms(ms);
        return false;
    }
    u64 deadline = cz_time_us() + (u64)ms * 1000;
    while (!cz_proc_stopping()) {
        if (cz_waitq_wait_until(&p->sig_wq, deadline) == -CZ_ETIMEDOUT)
            break;
    }
    return cz_proc_stopping();
}

void cz_proc_set_notify(cz_sem_t *sem)
{
    cz_proc_t *p = cz_proc_self();
    if (p)
        p->notify = sem;
}

int cz_proc_adopt_thread(cz_pid_t pid, cz_thread_t *t)
{
    cz_proc_t *p = NULL;
    if (pid) {
        p = find(pid);
        if (!p || p->state >= CZ_PROC_EXITING)
            return -CZ_ENOENT;
    }
    cz__thread_set_proc(t, p);
    return 0;
}

/* ---- life cycle ---------------------------------------------------------------------- */
static void mem_release_all(cz_proc_t *p);

CZ_NORETURN static void finish(cz_proc_t *p, int rc)
{
    if (!p->exit_set)
        p->exit_code = rc;
    p->state = CZ_PROC_EXITING;
    deliver(p, CZ_SIGKILL);           /* the other threads must stop now */
    while (p->threads > 1)
        cz_waitq_wait(&p->thr_wq, -1);
#ifdef CZ_POOL_RESIDENT
    /* A cancelled worker can still be unwinding against process memory. */
    cz__pool_drain_proc(p);
#endif
    for (atexit_ent_t *a = p->atexit, *n; a; a = n) {
        n = a->next;
        a->fn(a->arg);
        cz_free(a);
    }
    p->atexit = NULL;
    for (int i = CZ_PROC_HANDLES - 1; i >= 0; i--) {
        if (!p->h[i].ops)
            continue;
        const cz_handle_ops_t *ops = p->h[i].ops;
        void *obj = p->h[i].obj;
        p->h[i].ops = NULL;
        p->h[i].obj = NULL;
        p->nhandles--;
        if (ops->close)
            ops->close(obj);
    }
    mem_release_all(p);
    /* leave the process so that the thread's exit does not touch p */
    cz__thread_set_proc(cz_thread_self(), NULL);
    p->main_thr = NULL;
    p->state = CZ_PROC_ZOMBIE;
    p->zombie_us = cz_time_us();
    /* orphans go to the kernel */
    for (int i = 0; i < CZ_PROC_MAX; i++)
        if (table[i] && table[i]->ppid == p->pid)
            table[i]->ppid = 0;
    cz_waitq_wake_all(&p->exit_wq);
    cz_proc_t *parent = find(p->ppid);
    if ((p->flags & CZ_PROC_F_AUTOREAP) || (p->ppid && (!parent || parent->state == CZ_PROC_ZOMBIE)))
        reap(p);
    else
        zombie_cap();
    cz_thread_exit();
}

static void proc_entry(void *arg)
{
    cz_proc_t *p = arg;
    int rc = p->main(p->arg);
    finish(p, rc);
}

void cz_proc_exit(int code)
{
    cz_proc_t *p = cz_proc_self();
    if (!p)
        cz_thread_exit();
    if (cz_thread_self() == p->main_thr)
        finish(p, code);
    if (!p->exit_set) {
        p->exit_code = code;
        p->exit_set = true;
    }
    deliver(p, CZ_SIGKILL);
    cz_thread_exit();
}

cz_pid_t cz_proc_spawn(const cz_proc_spec_t *spec)
{
    if (!spec || !spec->main)
        return -CZ_EINVAL;
    int slot = -1;
    for (int i = 0; i < CZ_PROC_MAX && slot < 0; i++)
        if (!table[i])
            slot = i;
    if (slot < 0) {
        zombie_cap();                 /* make room from the oldest zombie */
        for (int i = 0; i < CZ_PROC_MAX && slot < 0; i++)
            if (!table[i])
                slot = i;
        if (slot < 0)
            return -CZ_ENOMEM;
    }
    cz_pid_t pid = alloc_pid();
    if (pid < 0)
        return pid;
    cz_proc_t *p = cz_calloc(1, sizeof(*p));
    if (!p)
        return -CZ_ENOMEM;
    p->magic = PROC_MAGIC;
    p->pid = pid;
    p->ppid = cz_proc_getpid();
    strncpy(p->name, spec->name ? spec->name : "proc", sizeof(p->name) - 1);
    p->flags = spec->flags;
    p->mem_limit = spec->mem_limit;
    p->main = spec->main;
    p->arg = spec->arg;
    p->start_us = cz_time_us();
    cz_waitq_init(&p->thr_wq);
    cz_waitq_init(&p->exit_wq);
    cz_waitq_init(&p->sig_wq);
    cz_list_init(&p->mem);
    cz_thread_t *t = cz_thread_create(p->name, proc_entry, p, spec->stack_size, spec->prio);
    if (!t) {
        proc_free(p);
        return -CZ_ENOMEM;
    }
    /* t has not run yet: nothing switches before this function returns */
    cz__thread_set_proc(t, p);
    p->main_thr = t;
    p->in_table = true;
    table[slot] = p;
    return pid;
}

int cz_proc_wait(cz_pid_t pid, int *status, int timeout_ms)
{
    cz_proc_t *p = find(pid);
    if (!p)
        return -CZ_ENOENT;
    u64 deadline = timeout_ms < 0 ? ~0ull : cz_time_us() + (u64)timeout_ms * 1000;
    p->refs++;
    int r = 0;
    while (p->state != CZ_PROC_ZOMBIE) {
        if (timeout_ms == 0 || cz_waitq_wait_until(&p->exit_wq, deadline) == -CZ_ETIMEDOUT) {
            if (p->state != CZ_PROC_ZOMBIE)
                r = -CZ_ETIMEDOUT;
            break;
        }
    }
    if (r == 0 && status)
        *status = p->exit_code;
    p->refs--;
    if (r == 0 && p->in_table)
        reap(p);
    else if (!p->in_table && p->refs == 0)
        proc_free(p);
    return r;
}

/* ---- listing ----------------------------------------------------------------- */
static void fill_info(cz_proc_t *p, cz_proc_info_t *o)
{
    memset(o, 0, sizeof(*o));
    o->pid = p->pid;
    o->ppid = p->ppid;
    strncpy(o->name, p->name, sizeof(o->name) - 1);
    o->state = p->state;
    o->exit_code = p->exit_code;
    o->signals = p->sig;
    o->start_us = p->start_us;
    u64 cpu = 0;
    u32 wakes = 0;
    int n = 0;
    if (p->state != CZ_PROC_ZOMBIE)
        cz__sched_proc_usage(p, &cpu, &wakes, &n);
    o->threads = n;
    o->cpu_us = cpu + p->dead_cpu_us;
    o->timer_wakes = wakes + p->dead_wakes;
    o->mem_used = p->mem_used;
    o->mem_peak = p->mem_peak;
    o->mem_limit = p->mem_limit;
    o->handles = p->nhandles;
    o->unresponsive = p->state != CZ_PROC_ZOMBIE && p->kill_us &&
                      cz_time_us() - p->kill_us > (u64)CZ_PROC_KILL_GRACE_MS * 1000;
}

int cz_proc_list(cz_proc_info_t *out, int max)
{
    int n = 0;
    cz_proc_t *sorted[CZ_PROC_MAX];
    for (int i = 0; i < CZ_PROC_MAX; i++)
        if (table[i])
            sorted[n++] = table[i];
    for (int i = 1; i < n; i++)              /* insertion sort by PID */
        for (int j = i; j > 0 && sorted[j - 1]->pid > sorted[j]->pid; j--) {
            cz_proc_t *t = sorted[j];
            sorted[j] = sorted[j - 1];
            sorted[j - 1] = t;
        }
    if (n > max)
        n = max;
    for (int i = 0; i < n; i++)
        fill_info(sorted[i], &out[i]);
    return n;
}

int cz_proc_info(cz_pid_t pid, cz_proc_info_t *out)
{
    cz_proc_t *p = find(pid);
    if (!p)
        return -CZ_ENOENT;
    fill_info(p, out);
    return 0;
}

/* ---- handles ------------------------------------------------------------------ */
int cz_handle_add(const cz_handle_ops_t *ops, void *obj)
{
    cz_proc_t *p = cz_proc_self();
    if (!p)
        return -CZ_ENOSYS;
    if (!ops)
        return -CZ_EINVAL;
    for (int i = 0; i < CZ_PROC_HANDLES; i++) {
        if (!p->h[i].ops) {
            p->h[i].ops = ops;
            p->h[i].obj = obj;
            p->nhandles++;
            return i;
        }
    }
    return -CZ_ENOMEM;
}

static bool handle_ok(cz_proc_t *p, int h, const cz_handle_ops_t *ops)
{
    return p && h >= 0 && h < CZ_PROC_HANDLES && p->h[h].ops && (!ops || p->h[h].ops == ops);
}

void *cz_handle_get(int h, const cz_handle_ops_t *ops)
{
    cz_proc_t *p = cz_proc_self();
    return handle_ok(p, h, ops) ? p->h[h].obj : NULL;
}

void *cz_handle_take(int h, const cz_handle_ops_t *ops)
{
    cz_proc_t *p = cz_proc_self();
    if (!handle_ok(p, h, ops))
        return NULL;
    void *obj = p->h[h].obj;
    p->h[h].ops = NULL;
    p->h[h].obj = NULL;
    p->nhandles--;
    return obj;
}

int cz_handle_close(int h)
{
    cz_proc_t *p = cz_proc_self();
    if (!handle_ok(p, h, NULL))
        return -CZ_ENOENT;
    const cz_handle_ops_t *ops = p->h[h].ops;
    void *obj = cz_handle_take(h, NULL);
    if (ops->close)
        ops->close(obj);
    return 0;
}

int cz_proc_atexit(void (*fn)(void *arg), void *arg)
{
    cz_proc_t *p = cz_proc_self();
    if (!p)
        return -CZ_ENOSYS;
    if (!fn)
        return -CZ_EINVAL;
    atexit_ent_t *a = cz_malloc(sizeof(*a));
    if (!a)
        return -CZ_ENOMEM;
    a->fn = fn;
    a->arg = arg;
    a->next = p->atexit;
    p->atexit = a;
    return 0;
}

/* ---- tracked memory -------------------------------------------------------------- */
static mhdr_t *hdr_of(void *ptr)
{
    mhdr_t *h = (mhdr_t *)ptr - 1;
    if (CZ_UNLIKELY(h->magic != MEM_MAGIC))
        cz_panic("cz_proc_free/realloc: %p is not a cz_proc_malloc block", ptr);
    return h;
}

static void account(cz_proc_t *p, size_t add, size_t sub)
{
    p->mem_used = p->mem_used + add - sub;
    if (p->mem_used > p->mem_peak)
        p->mem_peak = p->mem_used;
}

void *cz_proc_malloc(size_t n)
{
    cz_proc_t *p = cz_proc_self();
    if (n > ((size_t)1 << 40))
        return NULL;
    if (p && p->mem_limit && p->mem_used + n > p->mem_limit)
        return NULL;
    mhdr_t *h = cz_memalign(16, sizeof(*h) + n);
    if (!h)
        return NULL;
    h->magic = MEM_MAGIC;
    h->size = n;
    h->p = p;
    if (p) {
        cz_list_add_tail(&p->mem, &h->node);
        account(p, n, 0);
    } else {
        cz_list_init(&h->node);
    }
    return h + 1;
}

void *cz_proc_calloc(size_t n, size_t size)
{
    if (size && n > ((size_t)1 << 40) / size)
        return NULL;
    void *ptr = cz_proc_malloc(n * size);
    if (ptr)
        memset(ptr, 0, n * size);
    return ptr;
}

void cz_proc_free(void *ptr)
{
    if (!ptr)
        return;
    mhdr_t *h = hdr_of(ptr);
    if (h->p) {
        cz_list_del(&h->node);
        account(h->p, 0, h->size);
    }
    h->magic = 0;
    cz_free(h);
}

void *cz_proc_realloc(void *ptr, size_t n)
{
    if (!ptr)
        return cz_proc_malloc(n);
    if (!n) {
        cz_proc_free(ptr);
        return NULL;
    }
    mhdr_t *h = hdr_of(ptr);
    if (n <= h->size && n >= h->size / 2) {   /* shrink a little: keep it */
        if (h->p)
            account(h->p, n, h->size);
        h->size = n;
        return ptr;
    }
    void *q = cz_proc_malloc(n);              /* allocates in h->p's process: same caller */
    if (!q)
        return NULL;
    memcpy(q, ptr, n < h->size ? n : h->size);
    cz_proc_free(ptr);
    return q;
}

size_t cz_proc_usable_size(void *ptr) { return ptr ? hdr_of(ptr)->size : 0; }

static void mem_release_all(cz_proc_t *p)
{
    while (!cz_list_empty(&p->mem)) {
        mhdr_t *h = CZ_CONTAINER_OF(p->mem.next, mhdr_t, node);
        cz_list_del(&h->node);
        h->magic = 0;
        cz_free(h);
    }
    p->mem_used = 0;
}
