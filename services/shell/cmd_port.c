/* `port`: list, use and try out message ports (include/cz/port.h). */
#include "sh_priv.h"
#include <cz/proc.h>
#include <cz/port.h>

#define DATA_MAX 256
#define LIST_MAX 32

static int fail(cz_tty_t *t, const char *name, int r)
{
    if (r == -CZ_ECANCELED)
        return 130;
    const char *why = r == -CZ_ENOENT ? "no such port" : r == -CZ_ECLOSED ? "the service has ended" :
                      r == -CZ_ETIMEDOUT ? "no answer" : r == -CZ_EAGAIN ? "its queue is full" :
                      r == -CZ_EEXIST ? "the name is in use" : NULL;
    if (why)
        cz_tty_printf(t, "port: %s: %s\n", name, why);
    else
        cz_tty_printf(t, "port: %s: error %d\n", name, r);
    return 1;
}

static int list(cz_tty_t *t)
{
    cz_port_info_t *p = cz_malloc(LIST_MAX * sizeof *p);
    if (!p)
        return fail(t, "list", -CZ_ENOMEM);
    int n = cz_port_list(p, LIST_MAX);
    cz_tty_printf(t, "name                      pid  queue  calls  state  messages\n");
    for (int i = 0; i < n; i++)
        cz_tty_printf(t, "%-23s %5d %3d/%-3d %5d %6d %9llu\n", p[i].name, p[i].pid, p[i].queued, p[i].depth, p[i].pending,
                      (int)p[i].state_len, (unsigned long long)p[i].messages);
    cz_free(p);
    return 0;
}

/* A job sleeps until something happens; the command line has to look for ^C. */
static int slice_ms(void) { return cz_proc_self() ? -1 : 250; }

/* A resident service for trying things out: answers with the text in capitals
 * and publishes "<count> <text>". */
static int demo(cz_tty_t *t, const char *name)
{
    int e, r = 0;
    cz_port_t *p = cz_port_create(name, 8, DATA_MAX, &e);
    if (!p)
        return fail(t, name, e);
    char buf[DATA_MAX], state[DATA_MAX + 16];
    for (int count = 1; !cz_shell_interrupted(t);) {
        cz_msg_t m;
        r = cz_port_recv(p, &m, buf, sizeof buf, slice_ms());
        if (r == -CZ_ETIMEDOUT)
            continue;
        if (r < 0)
            break;
        cz_tty_printf(t, "from %d: %.*s\n", m.from, r, buf);
        int n = snprintf(state, sizeof state, "%d %.*s", count++, r, buf);
        for (int i = 0; i < r; i++)
            if (buf[i] >= 'a' && buf[i] <= 'z')
                buf[i] -= 'a' - 'A';
        if (m.id)
            cz_port_reply(p, &m, buf, (size_t)r);
        cz_port_publish(p, state, (size_t)n);
    }
    cz_port_close(p);
    return 130;
}

static int watch(cz_tty_t *t, const char *name)
{
    char buf[DATA_MAX + 16];
    u32 seq = 0;
    while (!cz_shell_interrupted(t)) {
        int r = cz_port_watch(name, &seq, buf, sizeof buf, slice_ms());
        if (r >= 0)
            cz_tty_printf(t, "%.*s\n", r, buf);
        else if (r != -CZ_ETIMEDOUT)
            return fail(t, name, r);
    }
    return 130;
}

static void echo_thread(void *arg)
{
    static u8 buf[4096];
    cz_msg_t m;
    int r;
    while ((r = cz_port_recv(arg, &m, buf, sizeof buf, -1)) >= 0)
        cz_port_reply(arg, &m, buf, (size_t)r);
}

/* Round trips to a thread of the same priority. */
static int bench(cz_tty_t *t)
{
    static u8 buf[4096];
    int e, r = 0;
    cz_port_t *p = cz_port_create("port-bench", 4, sizeof buf, &e);
    if (!p)
        return fail(t, "port-bench", e);
    cz_thread_t *th = cz_proc_thread_create("port-bench", echo_thread, p, 0, cz_thread_get_prio(cz_thread_self()));
    for (size_t len = 16; th && r >= 0 && len <= sizeof buf; len *= 16) {
        enum { N = 5000 };
        u64 t0 = cz_time_us();
        for (int i = 0; i < N && r >= 0; i++)
            r = cz_port_call("port-bench", buf, len, buf, len, 1000);
        u64 ns = (cz_time_us() - t0) * 1000 / N;
        if (r >= 0)
            cz_tty_printf(t, "%4d bytes there and back: %llu.%02llu us\n", (int)len, (unsigned long long)(ns / 1000),
                          (unsigned long long)(ns % 1000 / 10));
    }
    cz_port_close(p);
    if (!th)
        return fail(t, "port-bench", -CZ_ENOMEM);
    cz_thread_join(th);
    return r < 0 ? fail(t, "port-bench", r) : 0;
}

static int cmd_port(cz_tty_t *t, int argc, char **argv)
{
    const char *op = argc > 1 ? argv[1] : "list", *name = argc > 2 ? argv[2] : NULL;
    if (!strcmp(op, "list") && argc <= 2)
        return list(t);
    if (!strcmp(op, "bench") && argc == 2)
        return bench(t);
    if (!strcmp(op, "demo") && argc <= 3)
        return demo(t, name ? name : "demo");
    if (!strcmp(op, "watch") && argc == 3)
        return watch(t, name);
    if (!strcmp(op, "send") && argc == 4) {
        int r = cz_port_send(name, argv[3], strlen(argv[3]));
        return r < 0 ? fail(t, name, r) : 0;
    }
    if (!strcmp(op, "call") && argc == 4) {
        char res[DATA_MAX];
        int r = cz_port_call(name, argv[3], strlen(argv[3]), res, sizeof res, 5000);
        if (r < 0)
            return fail(t, name, r);
        cz_tty_printf(t, "%.*s\n", r, res);
        return 0;
    }
    cz_tty_puts(t, "usage: port [list | call NAME TEXT | send NAME TEXT | watch NAME | demo [NAME] | bench]\n");
    return 2;
}
CZ_SHELL_CMD(port, "port [list|call|send|watch|demo|bench] - messages to resident services", cmd_port);
