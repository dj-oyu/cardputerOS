#ifdef CZ_TYPESCRIPT
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/proc.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

#define TS_DIR "/sd/tools/typescript/"
#ifdef CZ_TS_TRACE
#define PHASE(label) do { u64 now = cz_time_us(); \
    CZ_LOGI("ts", label " %u us", (unsigned)(now - mark)); mark = now; } while (0)
#else
#define PHASE(label) ((void)0)
#endif
static int load(const char *path, size_t limit, char **data, size_t *len)
{
    cz_file_t *f;
    if (cz_open(path, CZ_O_RDONLY, &f)) return -1;
    i64 size = cz_fsize(f);
    char *buf = size > 0 && (u64)size <= limit ? cz_malloc((size_t)size + 1) : NULL;
    size_t used = 0;
    while (buf && used < (size_t)size && !cz_proc_stopping()) {
        size_t n = (size_t)size - used;
        if (n > 32768) n = 32768;
        ssize_t got = cz_read(f, buf + used, n);
        if (got <= 0) break;
        used += (size_t)got;
        cz_yield();
    }
    if (cz_close(f) || !buf || used != (size_t)size) {
        cz_free(buf);
        return -1;
    }
    buf[used] = 0;
    *data = buf;
    *len = used;
    return 0;
}

static int load_compiler(JSRuntime *rt, char **buf, size_t *len)
{
#ifdef CZ_NODE
    cz_stat_t st;
    if (cz_stat(TS_DIR "typescript.js", &st) == -CZ_ENOENT) {
        extern bool cz_ts_inflate(JSRuntime *, char *, unsigned, char *, unsigned);
        char *packed;
        size_t size;
        if (load(TS_DIR "typescript.js.gz", 16u << 20, &packed, &size)) return -1;
        u32 n = 0;
        if (size >= 18) memcpy(&n, packed + size - 4, 4); /* little-endian ISIZE */
        char *out = n && n <= (16u << 20) ? cz_malloc(n+1) : NULL;
        bool ok = out && cz_ts_inflate(rt, packed, size, out, n);
        cz_free(packed);
        if (!ok) {
            cz_free(out);
            return -1;
        }
        out[n] = 0;
        *buf = out;
        *len = n;
        return 0;
    }
#endif
    return load(TS_DIR "typescript.js", 16u << 20, buf, len);
}

static bool running;

static int cooperate(JSRuntime *rt, void *opaque)
{
    u64 *next = opaque;
    if (cz_time_us() >= next[1]) return 1;
    if (cz_should_yield() || cz_time_us() >= *next) {
        cz_yield();
        if (cz_proc_stopping()) return 1;
        *next = cz_time_us() + 4000;
    }
    return 0;
}

/* Only zcode retains a compiler. Its two callers run serially on core 0.
 * No JS values cross into the application runtime. */
typedef struct {
    JSRuntime *rt;
    JSContext *ctx;
    u64 deadlines[2];
    char document[CZ_PATH_MAX];
    bool service, active, closing;
} session_t;
static session_t editor;

static void dispose(session_t *session)
{
    if (session->ctx) JS_FreeContext(session->ctx);
    if (session->rt) JS_FreeRuntime(session->rt);
    *session = (session_t){0};
}

void cz_ts_editor_close(void)
{
    if (editor.active) editor.closing = true;
    else dispose(&editor);
}

/* A bounded, read-only view of the open file's directory. The language
 * service receives strings, never an API for opening arbitrary paths. */
static JSValue siblings(JSContext *ctx, const char *path)
{
    JSValue files = JS_NewObject(ctx);
    if (JS_IsException(files)) return files;
    char dir[CZ_PATH_MAX], full[CZ_PATH_MAX];
    strlcpy(dir, path, sizeof(dir));
    char *base = strrchr(dir, '/');
    if (!base) return files;
    *base++ = 0;
    cz_dir_t *d;
    if (cz_opendir(dir, &d)) return files;
    cz_dirent_t ent;
    size_t budget = 2u << 20;
    unsigned count = 0;
    for (unsigned i = 0; i < 512 && count < 32 && cz_readdir(d, &ent) > 0; i++) {
        if (!(i % 32)) cz_yield();
        const char *ext = strrchr(ent.name, '.');
        if (ent.is_dir || !ext || (strcasecmp(ext, ".ts") && strcasecmp(ext, ".tsx") &&
            strcasecmp(ext, ".jsx")) || !strcasecmp(base, ent.name)
            || !strcmp(ent.name, "lib.es5.d.ts") || ent.size > budget || ent.size > (1u << 20)
            || cz_path_join(full, sizeof(full), dir, ent.name) < 0) continue;
        size_t n;
        char *buf;
        if (load(full, budget, &buf, &n)) continue;
        JSValue value = JS_NewStringLen(ctx, buf, n);
        cz_free(buf);
        if (JS_IsException(value) || JS_SetPropertyStr(ctx, files, ent.name, value) < 0) {
            JS_FreeValue(ctx, files);
            files = JS_EXCEPTION;
            break;
        }
        count++;
        budget -= n;
    }
    cz_closedir(d);
    return files;
}

static int run(session_t *session, const char *source, size_t len, const char *dest,
               char *msg, size_t cap, const char *kind, u32 pos, const char *query, const char *path,
               char **emitted)
{
    if (running || len > 1024 * 1024) {
        strlcpy(msg, running ? "Compiler busy" : "Source exceeds 1 MiB", cap);
        return -1;
    }
    running = true;
    session->active = true;
#ifdef CZ_TS_TRACE
    u64 mark = cz_time_us();
#endif
    int result = -1;
    bool diagnostic = false;
    strlcpy(msg, "Compiler out of memory", cap);
    bool cold = !session->ctx;
    session->deadlines[0] = cz_time_us() + 4000;
    session->deadlines[1] = cz_time_us() + 90000000;
    if (cold) {
        JSRuntime *rt = session->rt = JS_NewRuntime();
        if (!rt) goto done;
        JS_SetInterruptHandler(rt, cooperate, session->deadlines);
        JS_SetMemoryLimit(rt, 128u << 20);
        JS_SetMaxStackSize(rt, 1536u << 10);
        session->ctx = JS_NewContext(rt);
        if (!session->ctx) goto done;
    } else {
        /* Preview runs on its own process stack, checks on zcode-ts. */
        JS_UpdateStackTop(session->rt);
    }
    JSContext *ctx = session->ctx;
    JSValue global = JS_GetGlobalObject(ctx);
    char *buf = NULL;
    size_t nbytes;
    JSValue value;
    if (cold) {
        if (load_compiler(session->rt, &buf, &nbytes)) goto missing;
        PHASE("read");
        int flags = JS_EVAL_TYPE_GLOBAL;
#ifdef JS_EVAL_FLAG_OMIT_SOURCE
        flags |= JS_EVAL_FLAG_OMIT_SOURCE;
#endif
        value = JS_Eval(ctx, buf, nbytes, "typescript.js", flags);
        cz_free(buf);
        PHASE("init");
        if (JS_IsException(value)) goto exception;
        JS_FreeValue(ctx, value);
        if (load(TS_DIR "lib.es5.d.ts", 2u << 20, &buf, &nbytes)) goto missing;
        JSValue lib = JS_NewStringLen(ctx, buf, nbytes);
        cz_free(buf);
        if (JS_IsException(lib) || JS_SetPropertyStr(ctx, global, "standardLib", lib) < 0)
            goto exception;
        if (!load(TS_DIR "ui.d.ts", 64u << 10, &buf, &nbytes)) {
            JSValue ui = JS_NewStringLen(ctx, buf, nbytes);
            cz_free(buf);
            if (JS_IsException(ui) || JS_SetPropertyStr(ctx, global, "uiDeclarations", ui) < 0)
                goto exception;
        }
    }
    if (kind) {
        if (!session->service) {
            if (load(TS_DIR "service.js", 256u << 10, &buf, &nbytes)) goto missing;
            value = JS_Eval(ctx, buf, nbytes, "service.js", JS_EVAL_TYPE_GLOBAL);
            cz_free(buf);
            if (JS_IsException(value)) goto exception;
            JS_FreeValue(ctx, value);
            session->service = true;
        }
        JSValue fn = JS_GetPropertyStr(ctx, global, "zcodeQuery");
        const char *leaf = strrchr(path, '/');
        bool refresh = cold || strcmp(path, session->document) || strcmp(kind, "complete");
        strlcpy(session->document, path, sizeof(session->document));
        JSValue args[] = { JS_NewString(ctx, kind), JS_NewUint32(ctx, pos),
                           JS_NewStringLen(ctx, source, len), JS_NewString(ctx, query),
                           JS_NewString(ctx, leaf ? leaf+1 : path),
                           refresh ? siblings(ctx, path) : JS_NULL };
        bool ok = JS_IsFunction(ctx, fn);
        for (int i = 0; i < 6; i++) ok &= !JS_IsException(args[i]);
        value = ok ? JS_Call(ctx, fn, JS_UNDEFINED, 6, args) : JS_EXCEPTION;
        JS_FreeValue(ctx, fn);
        for (int i = 0; i < 6; i++) JS_FreeValue(ctx, args[i]);
        if (JS_IsException(value)) goto exception;
        size_t size;
        const char *s = JS_ToCStringLen(ctx, &size, value);
        if (s && size < cap) {
            memcpy(msg, s, size + 1);
            result = 0;
        } else {
            strlcpy(msg, "Result too long", cap);
        }
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, value);
        goto cleanup;
    }
    JSValue name = JS_NewString(ctx, path);
    if (JS_IsException(name) || JS_SetPropertyStr(ctx, global, "sourceName", name) < 0)
        goto exception;
    JSValue input = JS_NewStringLen(ctx, source, len);
    if (JS_IsException(input) || JS_SetPropertyStr(ctx, global, "sourceText", input) < 0)
        goto exception;
    if (load(TS_DIR "driver.js", 256u << 10, &buf, &nbytes)) goto missing;
    PHASE("host");
    value = JS_Eval(ctx, buf, nbytes, "driver.js", JS_EVAL_TYPE_GLOBAL);
    PHASE("check+emit");
    cz_free(buf);
    if (JS_IsException(value)) goto exception;
    JSValue error = JS_GetPropertyStr(ctx, value, "error");
    if (JS_IsString(error)) {
        const char *s = JS_ToCString(ctx, error);
        if (s) {
            strlcpy(msg, s, cap);
            diagnostic = true; /* An ordinary type error leaves the VM usable. */
        }
        JS_FreeCString(ctx, s);
    } else {
        JSValue output = JS_GetPropertyStr(ctx, value, "output");
        size_t n = 0;
        const char *s = JS_IsString(output) ? JS_ToCStringLen(ctx, &n, output) : NULL;
        if (cz_proc_stopping()) {
            strlcpy(msg, "Compilation interrupted", cap);
        } else if (s && emitted) {
            *emitted = cz_malloc(n+1);
            if (*emitted) {
                memcpy(*emitted,s,n+1);
                result = 0;
            }
        } else if (s && !dest) {
            strlcpy(msg, "TypeScript OK", cap);
            result = 0;
        } else if (s) {
            cz_file_t *f;
            if (cz_open(dest, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_EXCL, &f)) {
                strlcpy(msg, "Cannot create JS (exists?)", cap);
            } else {
                bool ok = cz_write(f, s, n) == (ssize_t)n && !cz_fsync(f);
                if (!cz_close(f) && ok) {
                    strlcpy(msg, "JavaScript saved", cap);
                    result = 0;
                } else {
                    cz_unlink(dest);
                    strlcpy(msg, "Write failed", cap);
                }
            }
        }
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, output);
    }
    JS_FreeValue(ctx, error);
    JS_FreeValue(ctx, value);
    goto cleanup;
missing:
    strlcpy(msg, "Check /sd/tools/typescript", cap);
    goto cleanup;
exception:
    value = JS_GetException(ctx);
    const char *why = JS_ToCString(ctx, value);
    if (why) snprintf(msg, cap, "Compiler: %s", why);
    JS_FreeCString(ctx, why);
    JS_FreeValue(ctx, value);
cleanup:
    JS_FreeValue(ctx, global);
done:
    session->active = false;
    if (session != &editor || session->closing || (result && !diagnostic) || cz_proc_stopping())
        dispose(session);
    PHASE("finish");
    running = false;
    return result;
}

int cz_ts_query(const char *source, size_t len, char *msg, size_t cap, const char *kind,
                u32 pos, const char *query, const char *path)
{
    return run(&editor, source, len, NULL, msg, cap, kind, pos, query, path, NULL);
}

int cz_ts_emit(const char *path, const char *source, size_t len, char *msg, size_t cap, char **js)
{
    *js = NULL;
    return run(&editor, source, len, NULL, msg, cap, NULL, 0, NULL, path, js);
}

typedef struct {
    cz_sem_t done;
    char *src;
    size_t len;
    const char *dest;
    const char *path;
    char msg[256];
    int result;
} ts_job_t;

static void compile_thread(void *arg)
{
    ts_job_t *job = arg;
    session_t cli = {0};
    job->result = run(&cli, job->src, job->len, job->dest, job->msg, sizeof(job->msg), NULL, 0, NULL, job->path, NULL);
    cz_sem_post(&job->done);
}

static int cmd_tsc(cz_tty_t *tty, int argc, char **argv)
{
    char input[CZ_PATH_MAX], out[CZ_PATH_MAX];
    cz_stat_t st;
    ts_job_t job = {0};
    if ((argc != 2 && argc != 3) || cz_shell_path(tty, argv[1], input, sizeof(input)) ||
        (argc == 3 && cz_shell_path(tty, argv[2], out, sizeof(out))) ||
        cz_stat(input, &st) || st.is_dir || st.size > 1024 * 1024 ||
        cz_read_file(input, &job.src, &job.len)) {
        cz_tty_puts(tty, "Usage: tsc input.ts|tsx|jsx [new.js] (max 1 MiB)\n");
        return 1;
    }
    job.path = input;
    job.dest = argc == 3 ? out : NULL;
    cz_sem_init(&job.done, 0);
    if (cz_thread_create("tsc", compile_thread, &job, 2u << 20, CZ_PRIO_NORMAL)) {
        cz_sem_wait(&job.done, -1);
        if (!cz_proc_stopping()) cz_tty_printf(tty, "%s\n", job.msg);
    } else {
        job.result = -1;
        cz_tty_puts(tty, "Cannot start compiler\n");
    }
    cz_free(job.src);
    return cz_proc_stopping() ? 130 : job.result != 0;
}
CZ_SHELL_CMD(tsc, "tsc input.ts|tsx|jsx [new.js] - check and optionally emit JS", cmd_tsc);
#endif
