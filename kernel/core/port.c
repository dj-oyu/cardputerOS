/* Ports (include/cz/port.h).
 *
 * No locks: only threads on core 0 get here, and nothing switches between a
 * check and the wait that follows it.
 *
 * Who owns what:
 *   - a queued message is a heap block of its own;
 *   - a call is a record on the caller's stack.  The port links it while it
 *     is unanswered, and the caller unlinks it when it gives up;
 *   - a port is freed when it is closed and no thread waits on it any more.  */
#include <cz/port.h>
#include <cz/mem.h>
#include <string.h>
#include "sched_priv.h"

typedef struct {
    cz_list_t node;                     /* cz_port.calls */
    u32    id;
    void  *res;
    size_t cap;
    int    result;
    bool   done;
} call_t;

typedef struct {
    cz_list_t node;                     /* cz_port.queue */
    cz_msg_t  m;
    u8        data[];
} msg_t;

struct cz_port {
    cz_list_t node;                     /* ports */
    char      name[CZ_PORT_NAME_MAX];
    cz_pid_t  pid;
    int       handle;                   /* -1 = owned by the kernel */
    int       depth, queued, refs;
    size_t    max_len;
    bool      closed;
    cz_list_t queue, calls;             /* calls: queued or received, unanswered */
    void     *state;
    size_t    state_len;
    u32       seq;                      /* 0 = nothing published */
    u64       messages;
};

/* A blocked thread.  `on` says what it waits for (an address, only compared). */
typedef struct {
    cz_list_t   node;
    cz_waitq_t  wq;
    cz_proc_t  *proc;
    const void *on;
} waiter_t;

static cz_list_t ports = CZ_LIST_INIT(ports);
static cz_list_t waiters = CZ_LIST_INIT(waiters);
static u32 last_id, last_seq;           /* global: a new port continues them */

/* ---- waiting --------------------------------------------------------------- */
static void wake(const void *on)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &waiters) {
        waiter_t *w = CZ_CONTAINER_OF(pos, waiter_t, node);
        if (w->on == on)
            cz_waitq_wake_all(&w->wq);
    }
}

/* proc.c: a signal arrived */
void cz__port_signal(cz_proc_t *proc)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &waiters) {
        waiter_t *w = CZ_CONTAINER_OF(pos, waiter_t, node);
        if (w->proc == proc)
            cz_waitq_wake_all(&w->wq);
    }
}

static u64 deadline(int timeout_ms) { return timeout_ms < 0 ? ~0ull : cz_time_us() + (u64)timeout_ms * 1000u; }

/* 0 = look again */
static int block(const void *on, u64 until)
{
    if (cz_proc_stopping())
        return -CZ_ECANCELED;
    waiter_t w = { .proc = cz_proc_self(), .on = on };
    cz_waitq_init(&w.wq);
    cz_list_add_tail(&waiters, &w.node);
    int r = cz_waitq_wait_until(&w.wq, until);
    cz_list_del(&w.node);
    return r;
}

/* ---- ports ----------------------------------------------------------------- */
static u32 next_nonzero(u32 *v)
{
    if (!++*v)
        ++*v;
    return *v;
}

static cz_port_t *find(const char *name)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &ports) {
        cz_port_t *p = CZ_CONTAINER_OF(pos, cz_port_t, node);
        if (name && !strcmp(p->name, name))
            return p;
    }
    return NULL;
}

static void unref(cz_port_t *p)
{
    if (p->refs || !p->closed)
        return;
    cz_free(p->state);
    cz_free(p);
}

static void finish_call(call_t *c, int result)
{
    cz_list_del(&c->node);
    c->result = result;
    c->done = true;
    wake(c);
}

static call_t *find_call(cz_port_t *p, u32 id)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &p->calls) {
        call_t *c = CZ_CONTAINER_OF(pos, call_t, node);
        if (id && c->id == id)
            return c;
    }
    return NULL;
}

static void destroy(void *obj)          /* also the handle's close() */
{
    cz_port_t *p = obj;
    cz_list_del(&p->node);
    p->closed = true;
    while (!cz_list_empty(&p->queue)) {
        msg_t *q = CZ_CONTAINER_OF(p->queue.next, msg_t, node);
        cz_list_del(&q->node);
        cz_free(q);
    }
    p->queued = 0;
    while (!cz_list_empty(&p->calls))
        finish_call(CZ_CONTAINER_OF(p->calls.next, call_t, node), -CZ_ECLOSED);
    wake(&p->queue);
    wake(&p->seq);
    unref(p);
}
static const cz_handle_ops_t handle_ops = { "port", destroy };

cz_port_t *cz_port_create(const char *name, int depth, size_t max_len, int *err)
{
    int e = 0;
    cz_port_t *p = NULL;
    if (!name || !*name || strlen(name) >= CZ_PORT_NAME_MAX || depth < 1 || max_len > CZ_PORT_DATA_MAX)
        e = -CZ_EINVAL;
    else if (find(name))
        e = -CZ_EEXIST;
    else if (!(p = cz_calloc(1, sizeof *p)))
        e = -CZ_ENOMEM;
    if (p) {
        strcpy(p->name, name);
        p->pid = cz_proc_getpid();
        p->depth = depth;
        p->max_len = max_len;
        cz_list_init(&p->queue);
        cz_list_init(&p->calls);
        p->handle = cz_proc_self() ? cz_handle_add(&handle_ops, p) : -1;
        if (cz_proc_self() && p->handle < 0) {
            e = p->handle;
            cz_free(p);
            p = NULL;
        } else {
            cz_list_add_tail(&ports, &p->node);
            wake(&ports);
        }
    }
    if (err)
        *err = e;
    return p;
}

int cz_port_close(cz_port_t *p)
{
    if (!p)
        return -CZ_EINVAL;
    if (p->pid != cz_proc_getpid() || (p->handle >= 0 && cz_handle_take(p->handle, &handle_ops) != p))
        return -CZ_EPERM;
    destroy(p);
    return 0;
}

int cz_port_recv(cz_port_t *p, cz_msg_t *m, void *buf, size_t cap, int timeout_ms)
{
    u64 until = deadline(timeout_ms);
    int r = 0;
    p->refs++;
    while (!p->closed && cz_list_empty(&p->queue) && r == 0)
        r = block(&p->queue, until);
    if (p->closed) {
        r = -CZ_ECLOSED;
    } else if (!cz_list_empty(&p->queue)) {
        msg_t *q = CZ_CONTAINER_OF(p->queue.next, msg_t, node);
        if (q->m.len > cap) {
            r = -CZ_ENOSPC;
        } else {
            cz_list_del(&q->node);
            p->queued--;
            *m = q->m;
            if (m->len)
                memcpy(buf, q->data, m->len);
            r = (int)m->len;
            cz_free(q);
        }
    }
    p->refs--;
    unref(p);
    return r;
}

int cz_port_reply(cz_port_t *p, const cz_msg_t *m, const void *data, size_t len)
{
    if (len > CZ_PORT_DATA_MAX)
        return -CZ_EINVAL;
    call_t *c = find_call(p, m->id);
    if (!c)
        return -CZ_ENOENT;
    if (len > c->cap) {
        finish_call(c, -CZ_ENOSPC);
        return 0;
    }
    if (len)
        memcpy(c->res, data, len);
    finish_call(c, (int)len);
    return 0;
}

int cz_port_publish(cz_port_t *p, const void *data, size_t len)
{
    if (len > CZ_PORT_DATA_MAX)
        return -CZ_EINVAL;
    if (len != p->state_len || !p->state) {
        void *s = cz_malloc(CZ_MAX(len, (size_t)1));
        if (!s)
            return -CZ_ENOMEM;
        cz_free(p->state);
        p->state = s;
        p->state_len = len;
    }
    if (len)
        memcpy(p->state, data, len);
    p->seq = next_nonzero(&last_seq);
    wake(&p->seq);
    return 0;
}

/* ---- clients --------------------------------------------------------------- */
static int post(const char *name, const void *data, size_t len, u32 id, cz_port_t **out)
{
    cz_port_t *p = find(name);
    if (!p)
        return -CZ_ENOENT;
    if (len > p->max_len)
        return -CZ_EINVAL;
    if (p->queued >= p->depth)
        return -CZ_EAGAIN;
    msg_t *q = cz_malloc(sizeof *q + len);
    if (!q)
        return -CZ_ENOMEM;
    q->m = (cz_msg_t){ .id = id, .from = cz_proc_getpid(), .len = len };
    if (len)
        memcpy(q->data, data, len);
    cz_list_add_tail(&p->queue, &q->node);
    p->queued++;
    p->messages++;
    wake(&p->queue);
    *out = p;
    return 0;
}

int cz_port_send(const char *name, const void *data, size_t len)
{
    cz_port_t *p;
    return post(name, data, len, 0, &p);
}

int cz_port_call(const char *name, const void *req, size_t len, void *res, size_t cap, int timeout_ms)
{
    u64 until = deadline(timeout_ms);
    cz_port_t *p;
    call_t c = { .id = next_nonzero(&last_id), .res = res, .cap = cap };
    int r = post(name, req, len, c.id, &p);
    if (r < 0)
        return r;
    cz_list_add_tail(&p->calls, &c.node);
    while (!c.done && r == 0)
        r = block(&c, until);
    if (c.done)
        return c.result;
    /* gave up: p is still open, or c would be done */
    cz_list_del(&c.node);
    cz_list_t *pos;
    cz_list_for_each(pos, &p->queue) {
        msg_t *q = CZ_CONTAINER_OF(pos, msg_t, node);
        if (q->m.id == c.id) {
            cz_list_del(&q->node);
            p->queued--;
            cz_free(q);
            break;
        }
    }
    return r;
}

int cz_port_watch(const char *name, u32 *seq, void *buf, size_t cap, int timeout_ms)
{
    u64 until = deadline(timeout_ms);
    cz_port_t *p = find(name);
    if (!p)
        return -CZ_ENOENT;
    int r = 0;
    p->refs++;
    while (!p->closed && (!p->seq || p->seq == *seq) && r == 0)
        r = block(&p->seq, until);
    if (p->closed) {
        r = -CZ_ECLOSED;
    } else if (p->seq && p->seq != *seq) {
        if (p->state_len > cap) {
            r = -CZ_ENOSPC;
        } else {
            if (p->state_len)
                memcpy(buf, p->state, p->state_len);
            *seq = p->seq;
            r = (int)p->state_len;
        }
    }
    p->refs--;
    unref(p);
    return r;
}

int cz_port_wait(const char *name, int timeout_ms)
{
    u64 until = deadline(timeout_ms);
    int r = 0;
    while (!find(name) && r == 0)
        r = block(&ports, until);
    return find(name) ? 0 : r;
}

int cz_port_list(cz_port_info_t *out, int max)
{
    int n = 0;
    cz_list_t *pos;
    cz_list_for_each(pos, &ports) {
        cz_port_t *p = CZ_CONTAINER_OF(pos, cz_port_t, node);
        if (n == max)
            break;
        cz_port_info_t *o = &out[n++];
        memset(o, 0, sizeof *o);
        strcpy(o->name, p->name);
        o->pid = p->pid;
        o->queued = p->queued;
        o->depth = p->depth;
        o->state_len = p->state_len;
        o->messages = p->messages;
        cz_list_t *c;
        cz_list_for_each(c, &p->calls)
            o->pending++;
    }
    return n;
}
