/* Ports: messages between threads and processes, by name (owner: kernel).
 *
 * A service creates a port and answers calls; it can also publish its state.
 * Everybody else needs only the name:
 *
 *     service                                   client
 *     p = cz_port_create("weather", 8, 64);
 *     cz_port_recv(p, &m, buf, 64, -1);         cz_port_call("weather", ...);
 *     cz_port_reply(p, &m, &res, sizeof res);
 *     cz_port_publish(p, &state, sizeof state); cz_port_watch("weather", ...);
 *
 * Data is always copied, so neither side has to outlive the other.  A port
 * created in a process is one of its handles: when the process ends, for
 * whatever reason, the port is closed and everybody who waits for it gets
 * -CZ_ECLOSED.
 *
 * Every wait sleeps without a timer unless it has a timeout, and ends with
 * -CZ_ECANCELED when the waiting process is asked to stop.  timeout_ms: -1 =
 * for ever, 0 = do not wait.  Thread context only, core 0 only (not from a
 * pool unit).  A waiting caller does not raise the service's priority.      */
#pragma once
#include <cz/proc.h>

#define CZ_PORT_NAME_MAX 24             /* with the final 0                  */
#define CZ_PORT_DATA_MAX 65536          /* bytes in one message or state     */

typedef struct cz_port cz_port_t;

typedef struct {
    u32      id;                        /* for cz_port_reply(); 0 = one-way  */
    cz_pid_t from;                      /* sender's PID, 0 = kernel          */
    size_t   len;
} cz_msg_t;

/* ---- service side ---- */
/* depth: messages that may wait; max_len: longest message.  NULL and *err
 * (may be NULL) = -CZ_EEXIST, -CZ_EINVAL or -CZ_ENOMEM. */
cz_port_t *cz_port_create(const char *name, int depth, size_t max_len, int *err);
int  cz_port_close(cz_port_t *p);       /* 0; -CZ_EPERM from another process */
/* Next message.  Length (>= 0), -CZ_ETIMEDOUT, -CZ_ECANCELED, -CZ_ECLOSED,
 * or -CZ_ENOSPC if cap is too small (the message stays). */
int  cz_port_recv(cz_port_t *p, cz_msg_t *m, void *buf, size_t cap, int timeout_ms);
/* Answer a call, now or later, in any order.  -CZ_ENOENT: the caller has given
 * up, or m needs no answer. */
int  cz_port_reply(cz_port_t *p, const cz_msg_t *m, const void *data, size_t len);
/* Replace the port's state and wake its watchers. */
int  cz_port_publish(cz_port_t *p, const void *data, size_t len);

/* ---- client side ---- */
/* Send and wait for the answer.  Its length, or -CZ_ENOENT (no such port),
 * -CZ_EAGAIN (queue full), -CZ_ETIMEDOUT, -CZ_ECANCELED, -CZ_ECLOSED (the
 * service ended), -CZ_ENOSPC (answer longer than cap), -CZ_EINVAL (message
 * longer than the port takes), -CZ_ENOMEM. */
int  cz_port_call(const char *name, const void *req, size_t len, void *res, size_t cap, int timeout_ms);
/* One way: 0 = queued. */
int  cz_port_send(const char *name, const void *data, size_t len);
/* The published state, once it differs from the one seen as *seq (start with
 * 0).  States in between are skipped: a slow watcher sees the latest.  Its
 * length, or the errors of cz_port_call(). */
int  cz_port_watch(const char *name, u32 *seq, void *buf, size_t cap, int timeout_ms);
/* Wait until the port exists: 0, -CZ_ETIMEDOUT, -CZ_ECANCELED. */
int  cz_port_wait(const char *name, int timeout_ms);

typedef struct {
    char     name[CZ_PORT_NAME_MAX];
    cz_pid_t pid;                       /* owner, 0 = kernel                 */
    int      queued, depth, pending;    /* pending: calls not answered yet   */
    size_t   state_len;
    u64      messages;                  /* accepted since creation           */
} cz_port_info_t;
int  cz_port_list(cz_port_info_t *out, int max);
