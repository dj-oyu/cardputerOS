#ifdef CZ_NODE
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <string.h>
#include "quickjs.h"
#include "io.h"

#define NODE_DIR "/sd/tools/node/"
#define MAX_REJECTIONS 16

typedef struct {
    cz_tty_t *tty;
    int argc, status;
    char **argv;
    cz_sem_t done;
    u64 yield_at;
    bool stopped, overflow;
    JSValue rejected[MAX_REJECTIONS];
    int count;
    size_t limit, backing, peak;
    node_io_t io;
#ifdef CZ_NODE_TRACE
    unsigned io_waits, io_deadlines;
#endif
} runner_t;

/* Keep QuickJS's small-object arenas. Charge the actual TLSF blocks behind
 * those arenas and large objects, including the header documented in mem.h. */
static size_t usable(const void *p)
{
    return cz_malloc_usable_size((void *)p);
}

static size_t charge(void *p)
{
    return p ? usable(p) + 32 : 0;
}

static void release(void *opaque, void *p)
{
    runner_t *r = opaque;
    r->backing -= charge(p);
    cz_free(p);
}

static void *resize(void *opaque, void *p, size_t n)
{
    runner_t *r = opaque;
    if (!n) {
        release(r, p);
        return NULL;
    }
    size_t other = r->backing - charge(p);
    /* Admission before realloc. Rounding and a small unsplit tail can
     * make actual consumption slightly higher than the request. */
    if (other >= r->limit || n > r->limit - other) return NULL;
    void *next = cz_realloc(p, n);
    if (next) {
        r->backing = other + charge(next);
        if (r->backing > r->peak) r->peak = r->backing;
    }
    return next;
}

void *node_buffer(node_io_t *io, void *ptr, size_t size)
{
    return resize(CZ_CONTAINER_OF(io, runner_t, io), ptr, size);
}

static void *allocate(void *opaque, size_t n)
{
    return resize(opaque, NULL, n);
}

static void *zeroed(void *opaque, size_t count, size_t size)
{
    if (!size || count > ((runner_t *)opaque)->limit / size) return NULL;
    void *p = allocate(opaque, count * size);
    if (p) memset(p, 0, count * size);
    return p;
}

static const JSMallocFunctions allocator = {zeroed, allocate, release, resize, usable};

static int cooperate(JSRuntime *rt, void *opaque)
{
    runner_t *r = opaque;
    if (!r->stopped && cz_time_us() >= r->yield_at) {
        cz_yield();
        r->stopped = cz_shell_interrupted(r->tty);
        r->yield_at = cz_time_us() + 4000;
    }
    return r->stopped;
}

static JSValue clock_ms(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    return JS_NewFloat64(ctx, cz_time_us() / 1000.0);
}

static JSValue log_line(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    runner_t *r = JS_GetContextOpaque(ctx);
    for (int i = 0; i < argc; i++) {
        size_t n;
        const char *s = JS_ToCStringLen(ctx, &n, argv[i]);
        if (!s) return JS_EXCEPTION;
        if (i) cz_tty_puts(r->tty, " ");
        cz_tty_write(r->tty, s, n);
        JS_FreeCString(ctx, s);
    }
    cz_tty_puts(r->tty, "\n");
    return JS_UNDEFINED;
}

static JSValue eval_file(JSContext *ctx, const char *path, const char *name, int flags)
{
    cz_stat_t st;
    char *source;
    size_t n;
    if (strncmp(path, "/sd/", 4) || cz_stat(path, &st) || st.is_dir ||
        st.size > (1u << 20) || cz_read_file(path, &source, &n))
        return JS_ThrowReferenceError(ctx, "cannot read %s (SD, max 1 MiB)", path);
    JSValue result = JS_Eval(ctx, source, n, name, flags);
    cz_free(source);
    return result;
}

static JSModuleDef *load_module(JSContext *ctx, const char *name, void *opaque)
{
    const char *path = name;
    if (!strcmp(name, "node:timers/promises")) path = NODE_DIR "promises.js";
    else if (!strcmp(name, "node:timers")) path = NODE_DIR "timers.js";
    else if (!strcmp(name, "node:process")) path = NODE_DIR "process.js";
    else if (!strcmp(name, "node:net")) path = NODE_DIR "net.js";
    else if (!strcmp(name, "node:dns/promises")) path = NODE_DIR "dns.js";
    else if (!strcmp(name, "node:tls")) path = NODE_DIR "tls.js";
    else if (!strcmp(name, "node:http")) path = NODE_DIR "http.js";
    else if (!strcmp(name, "node:https")) path = NODE_DIR "https.js";
    else if (!strcmp(name, "node:fs/promises")) path = NODE_DIR "fs-promises.js";
    else if (!strcmp(name, "node:fs")) path = NODE_DIR "fs.js";
    JSValue v = eval_file(ctx, path, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) return NULL;
    JSModuleDef *module = JS_VALUE_GET_PTR(v);
    JS_FreeValue(ctx, v);  /* Context retains loaded modules. */
    return module;
}

static void rejection(JSContext *ctx, JSValueConst p, JSValueConst reason, bool handled, void *opaque)
{
    runner_t *r = opaque;
    if (!handled) {
        if (r->count == MAX_REJECTIONS) r->overflow = true;
        else r->rejected[r->count++] = JS_DupValue(ctx, p);
        return;
    }
    for (int i = 0; i < r->count; i++) {
        if (!JS_IsStrictEqual(ctx, r->rejected[i], p)) continue;
        JS_FreeValue(ctx, r->rejected[i]);
        r->rejected[i] = r->rejected[--r->count];
        break;
    }
}

static JSValue install(JSContext *ctx, runner_t *r, const char *entry, int start)
{
    JSValue fn = eval_file(ctx, NODE_DIR "runtime.js", NODE_DIR "runtime.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(fn)) return fn;
    JSValue args[] = {JS_NewCFunction(ctx, log_line, "log", 1),
                      JS_NewCFunction(ctx, clock_ms, "now", 0), JS_NewArray(ctx),
                      JS_NewString(ctx, cz_shell_cwd(r->tty)), node_binding(ctx, &r->io)};
    JSValue tick = JS_EXCEPTION;
    for (int i = 0; i < 5; i++) if (JS_IsException(args[i])) goto out;
    int index = 0;
    for (int i = 0; i < r->argc; i++) {
        if (i && i < start && !(i == 1 && start == 2)) continue;
        JSValue v = JS_NewString(ctx, i == 0 ? "node" : i == 1 ? entry : r->argv[i]);
        if (JS_IsException(v) || JS_SetPropertyUint32(ctx, args[2], index++, v) < 0) goto out;
    }
    tick = JS_Call(ctx, fn, JS_UNDEFINED, 5, args);
    if (!JS_IsException(tick)) {
        JSValue fetch = eval_file(ctx, NODE_DIR "fetch.js", NODE_DIR "fetch.js", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(fetch)) {
            JS_FreeValue(ctx, tick);
            tick = JS_EXCEPTION;
        } else JS_FreeValue(ctx, fetch);
    }
out:
    for (int i = 0; i < 5; i++) JS_FreeValue(ctx, args[i]);
    JS_FreeValue(ctx, fn);
    return tick;
}

static void report(JSContext *ctx, runner_t *r, JSValue error)
{
    const char *why = JS_ToCString(ctx, error);
    cz_tty_printf(r->tty, "node: %s\n", why ? why : "execution failed");
    JS_FreeCString(ctx, why);
    JS_FreeValue(ctx, error);
}

static void signal_input(void *arg)
{
    cz_sem_post(arg);
}

static int run(JSContext *ctx, runner_t *r)
{
    char path[CZ_PATH_MAX];
    bool expr = !strcmp(r->argv[1], "-e");
    if (cz_shell_path(r->tty, expr ? "[eval]" : r->argv[1], path, sizeof(path))) return 1;
    JSValue tick = install(ctx, r, path, expr ? 3 : 2);
    JSValue main = JS_UNDEFINED;
    int status = 1;
    if (JS_IsException(tick)) goto error;
    main = expr ? JS_Eval(ctx, r->argv[2], strlen(r->argv[2]), path, JS_EVAL_TYPE_MODULE)
                : eval_file(ctx, path, path, JS_EVAL_TYPE_MODULE);
    if (JS_IsException(main)) goto error;
    JSRuntime *rt = JS_GetRuntime(ctx);
    while (!cooperate(rt, r)) {
        JSContext *owner;
        int rc;
        while ((rc = JS_ExecutePendingJob(rt, &owner)) > 0)
            if (cooperate(rt, r)) goto out;
        if (rc < 0) goto error;
        if (r->count || r->overflow || JS_PromiseState(ctx, main) == JS_PROMISE_REJECTED) {
            report(ctx, r, JS_PromiseResult(ctx, r->count ? r->rejected[0] : main));
            goto out;
        }
        /* Readiness is level-triggered. Coalesce earlier ACK/input bursts
         * before checking all sources. New signals survive until the wait. */
        cz_irqflags_t flags = cz_irq_save();
        r->io.ready.count = 0;
        cz_irq_restore(flags);
        JSValue v = JS_Call(ctx, tick, JS_UNDEFINED, 0, NULL);
        if (JS_IsException(v)) goto error;
        int32_t ms;
        rc = JS_ToInt32(ctx, &ms, v);
        JS_FreeValue(ctx, v);
        if (rc < 0) goto error;
        if (JS_IsJobPending(rt)) continue;
        if (r->io.active && ms != 0) {
            if (cz_shell_check_input(r->tty)) {
                r->stopped = true;
                break;
            }
#ifdef CZ_NODE_TRACE
            r->io_waits++;
            if (ms > 0) r->io_deadlines++;
#endif
            cz_sem_wait(&r->io.ready, ms);
            r->stopped = cz_shell_check_input(r->tty);
            continue;
        }
        if (ms < 0) {
            if (JS_PromiseState(ctx, main) == JS_PROMISE_PENDING) {
                cz_tty_puts(r->tty, "node: unsettled top-level await\n");
                goto out;
            }
            JSValue global = JS_GetGlobalObject(ctx);
            JSValue process = JS_GetPropertyStr(ctx, global, "process");
            JSValue code = JS_IsException(process) ? JS_EXCEPTION : JS_GetPropertyStr(ctx, process, "exitCode");
            if (!JS_IsException(code) && JS_ToInt32(ctx, &ms, code) == 0) status = ms & 255;
            JS_FreeValue(ctx, code);
            JS_FreeValue(ctx, process);
            JS_FreeValue(ctx, global);
            goto out;
        }
        if (ms > 0) r->stopped = cz_shell_sleep(r->tty, ms);
    }
    goto out;
error:
    if (!r->stopped) report(ctx, r, JS_GetException(ctx));
out:
    JS_FreeValue(ctx, main);
    JS_FreeValue(ctx, tick);
    return r->stopped ? 130 : status;
}

static void worker(void *arg)
{
    runner_t *r = arg;
    JSRuntime *rt = JS_NewRuntime2(&allocator, r);
    if (rt) {
        JS_SetMemoryLimit(rt, r->limit);
        JS_SetMaxStackSize(rt, 768u << 10);
        JS_SetInterruptHandler(rt, cooperate, r);
        JS_SetModuleLoaderFunc(rt, NULL, load_module, NULL);
        JS_SetHostPromiseRejectionTracker(rt, rejection, r);
        JSContext *ctx = JS_NewContext(rt);
        if (ctx) {
            JS_SetContextOpaque(ctx, r);
            cz_sem_init(&r->io.ready, 0);
            r->io.tty = r->tty;
            cz_shell_watch_input(r->tty, signal_input, &r->io.ready);
            r->status = run(ctx, r);
            cz_shell_watch_input(r->tty, NULL, NULL);
            node_fs_shutdown(ctx, &r->io);
            node_io_close(&r->io);
            JS_SetHostPromiseRejectionTracker(rt, NULL, NULL);
            for (int i = 0; i < r->count; i++) JS_FreeValue(ctx, r->rejected[i]);
#ifdef CZ_NODE_TRACE
            JSMemoryUsage usage;
            JS_ComputeMemoryUsage(rt, &usage);
            cz_tty_printf(r->tty, "node io: waits=%u deadlines=%u active_after_close=%u\n",
                          r->io_waits, r->io_deadlines, r->io.active);
            cz_tty_printf(r->tty, "node memory: limit=%lu qjs=%lu backing=%lu peak=%lu",
                          (unsigned long)r->limit, (unsigned long)usage.malloc_size, (unsigned long)r->backing,
                          (unsigned long)r->peak);
#endif
            JS_FreeContext(ctx);
        }
        JS_FreeRuntime(rt);
    }
#ifdef CZ_NODE_TRACE
    cz_tty_printf(r->tty, " released_remaining=%lu\n", (unsigned long)r->backing);
#endif
    cz_sem_post(&r->done);
}

static int cmd_node(cz_tty_t *tty, int argc, char **argv)
{
    /* Provisional sharing policy: leave an equal share for other workloads.
     * This is a launch-time budget, not an OS reservation. */
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    size_t limit = heap.free / 2;
    if (argc > 1 && !strncmp(argv[1], "--memory-limit-mib=", 19)) {
        unsigned mib = 0;
        for (const char *p = argv[1] + 19; *p; p++) {
            if (*p < '0' || *p > '9' || mib > 512) return 1;
            mib = mib * 10 + *p - '0';
        }
        if (!mib || mib > 512 || ((size_t)mib << 20) > limit) {
            cz_tty_puts(tty, "node: memory limit must fit the available share\n");
            return 1;
        }
        limit = (size_t)mib << 20;
        argc--;
        argv++;
    }
    if (argc < 2 || (!strcmp(argv[1], "-e") && argc < 3)) {
        cz_tty_puts(tty, "Usage: node [--memory-limit-mib=N] script.js [args] | node -e 'code'\n");
        return 1;
    }
    runner_t r = {.tty = tty, .argc = argc, .argv = argv, .status = 1, .limit = limit};
    cz_sem_init(&r.done, 0);
    if (!cz_thread_create("node", worker, &r, 1u << 20, CZ_PRIO_NORMAL)) return 1;
    cz_sem_wait(&r.done, -1);
    return r.status;
}
CZ_SHELL_CMD(node, "node file.js [args] | node -e 'code' - run an ES module", cmd_node);
#endif
