#ifdef CZ_NODE
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/proc.h>
#include <cz/tty.h>
#include <cz/term_vt.h>
#include <cz/utf8.h>
#include <cz/vfs.h>
#include <string.h>
#include "quickjs.h"
#include "io.h"
#include "view.h"

#define NODE_DIR "/sd/tools/node/"
#define MAX_REJECTIONS 16
#define NODE_STACK (1u << 20)

typedef struct {
    cz_tty_t *tty;
    int argc, status;
    char **argv;
    cz_sem_t done;
    u64 yield_at;
    bool stopped, overflow, ticks_pending, exiting;
    bool reading_stdin;
    JSValue rejected[MAX_REJECTIONS];
    JSValue resolve_import;
    int count;
    size_t limit, backing, peak;
    node_io_t io;
    node_view_t *view;
    const char *source;
    size_t source_len;
    u64 deadline;
#ifdef CZ_NODE_TRACE
    unsigned io_waits, io_deadlines;
#endif
} runner_t;

node_view_t *node_view_owner(JSContext *ctx)
{
    return ((runner_t *)JS_GetContextOpaque(ctx))->view;
}

JSValue node_memory_usage(JSContext *ctx, bool rss_only)
{
    runner_t *r = JS_GetContextOpaque(ctx);
    if (rss_only) return JS_NewInt64(ctx, r->backing);
    JSMemoryUsage usage;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &usage);
    /* I/O buffers transferred to JS bypass QuickJS malloc accounting. */
    const struct { const char *name; int64_t value; } fields[] = {
        {"rss", r->backing}, {"heapTotal", (int64_t)r->backing - usage.array_bytes},
        {"heapUsed", usage.malloc_size - usage.owned_array_bytes},
        {"external", usage.array_bytes}, {"arrayBuffers", usage.array_bytes},
        {"peakRss", r->peak}, {"memoryLimit", r->limit},
    };
    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result)) return result;
    for (size_t i = 0; i < sizeof(fields)/sizeof(fields[0]); ++i) {
        if (JS_DefinePropertyValueStr(ctx, result, fields[i].name,
                JS_NewInt64(ctx, fields[i].value), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, result);
            return JS_EXCEPTION;
        }
    }
    return result;
}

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
    if (r->exiting) return 1;
    if (r->deadline && cz_time_us() >= r->deadline) return 1;
    if (!r->stopped && (cz_should_yield() || cz_time_us() >= r->yield_at)) {
        cz_yield();
        r->stopped = cz_shell_interrupted(r->tty);
        r->yield_at = cz_time_us() + 4000;
    }
    return r->stopped;
}

/* Terminate only this invocation. The VM owner still closes all
 * pending SD transactions and network handles before releasing the VM. */
static JSValue exit_vm(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    runner_t *r = JS_GetContextOpaque(ctx);
    int32_t code;
    if (JS_ToInt32(ctx, &code, argv[0]) < 0) return JS_EXCEPTION;
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err)) return err;
    r->status = code & 255;
    r->exiting = true;
    JS_SetUncatchableError(ctx, err);
    return JS_Throw(ctx, err);
}

static JSValue clock_ms(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    return JS_NewFloat64(ctx, cz_time_us() / 1000.0);
}

static JSValue schedule_ticks(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    runner_t *r = JS_GetContextOpaque(ctx);
    r->ticks_pending = true;
    return JS_UNDEFINED;
}

static JSValue tty_io(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    (void)argc;
    runner_t *r = JS_GetContextOpaque(ctx);
    if (JS_IsBool(argv[0])) {
        r->reading_stdin = JS_ToBool(ctx, argv[0]);
    } else {
        size_t n;
        const u8 *p = JS_GetUint8Array(ctx, &n, argv[0]);
        if (!p) return JS_EXCEPTION;
        cz_tty_write(r->tty, (const char *)p, n);
    }
    return JS_UNDEFINED;
}

// Take at most one line per turn. Leave subsequent input in the shell's
// type-ahead buffer if the JS consumer pauses or closes in its callback.
static int pump_stdin(JSContext *ctx, runner_t *r, JSValueConst process)
{
    u8 buf[256];
    size_t n = 0;
    while (n < sizeof(buf)) {
        int c = cz_tty_getc(r->tty, 0);
        if (c == -CZ_ETIMEDOUT) break;
        if (c < 0 || c == 3) {
            r->stopped = true;
            return -1;
        }
        buf[n++] = (u8)c;
        if (c == '\n' || c == '\r' || c == 4) break;
    }
    if (!n) return 0;
    JSValue data = JS_NewUint8ArrayCopy(ctx, buf, n);
    if (JS_IsException(data)) return -1;
    JSValue fn = JS_GetPropertyStr(ctx, process, "_stdinData");
    JSValue ret = JS_IsException(fn) ? JS_EXCEPTION : JS_Call(ctx, fn, process, 1, &data);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, data);
    JS_FreeValue(ctx, ret);
    return JS_IsException(ret) ? -1 : 1;
}

static JSValue console_width(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    if (!argc) return JS_NewInt32(ctx, 0);
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!s) return JS_EXCEPTION;
    u32 width = 0;
    for (size_t at = 0; at < n;) {
        u32 cp;
        int k = cz_utf8_decode(s + at, n - at, &cp);
        at += k ? k : 1;
        if (cp >= 32 && cp != 127) width += cz_vt_wcwidth(cp);
    }
    JS_FreeCString(ctx, s);
    return JS_NewUint32(ctx, width);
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
    bool allowed = !strncmp(path, "/sd/", 4);
#ifdef CZ_CZGITFS
    allowed |= !strncmp(path, "/wt/", 4);
#endif
    if (!allowed || cz_stat(path, &st) || st.is_dir ||
        st.size > (1u << 20) || cz_read_file(path, &source, &n))
        return JS_ThrowReferenceError(ctx, "cannot read %s (max 1 MiB)", path);
    if (!strncmp(path, NODE_DIR, sizeof(NODE_DIR)-1) &&
        !strchr(path + sizeof(NODE_DIR)-1, '/'))
        flags |= JS_EVAL_FLAG_OMIT_SOURCE;
    JSValue result = JS_Eval(ctx, source, n, name, flags);
    cz_free(source);
    return result;
}

JSValue node_buffer_numbers(JSContext *ctx)
{
    const char *path = NODE_DIR "buffer-numbers.js";
    return eval_file(ctx, path, path, JS_EVAL_TYPE_GLOBAL);
}

static const struct { const char *name, *path; } builtins[] = {
    {"node:assert", NODE_DIR "assert.js"},
    {"node:assert/strict", NODE_DIR "assert-strict.js"},
    {"node:timers/promises", NODE_DIR "promises.js"},
    {"node:timers", NODE_DIR "timers.js"},
    {"node:process", NODE_DIR "process.js"},
    {"node:console", NODE_DIR "console.js"},
    {"node:async_hooks", NODE_DIR "async-hooks.js"},
    {"node:diagnostics_channel", NODE_DIR "diagnostics-channel.js"},
    {"node:perf_hooks", NODE_DIR "perf-hooks.js"},
    {"node:module", NODE_DIR "module.js"},
    {"node:net", NODE_DIR "net.js"},
    {"node:dgram", NODE_DIR "dgram.js"},
    {"node:dns", NODE_DIR "dns-callback.js"},
    {"node:dns/promises", NODE_DIR "dns.js"},
    {"node:tls", NODE_DIR "tls.js"},
    {"node:http", NODE_DIR "http.js"},
    {"node:https", NODE_DIR "https.js"},
    {"node:fs/promises", NODE_DIR "fs-promises.js"},
    {"node:fs", NODE_DIR "fs.js"},
    {"node:buffer", NODE_DIR "buffer.js"},
    {"node:crypto", NODE_DIR "crypto.js"},
    {"node:zlib", NODE_DIR "zlib.js"},
    {"node:ws", NODE_DIR "ws.js"},
    {"node:url", NODE_DIR "url.js"},
    {"node:events", NODE_DIR "events.js"},
    {"node:path", NODE_DIR "path.js"},
    {"node:path/posix", NODE_DIR "path.js"},
    {"node:querystring", NODE_DIR "querystring.js"},
    {"node:os", NODE_DIR "os.js"},
    {"node:util", NODE_DIR "util.js"},
    {"node:readline", NODE_DIR "readline.js"},
    {"node:readline/promises", NODE_DIR "readline-promises.js"},
    {"node:util/types", NODE_DIR "util-types.js"},
    {"node:string_decoder", NODE_DIR "string_decoder.js"},
    {"node:stream", NODE_DIR "stream.js"},
    {"node:stream/web", NODE_DIR "stream-web.js"},
    {"node:stream/promises", NODE_DIR "stream-promises.js"},
    {"node:stream/consumers", NODE_DIR "stream-consumers.js"},
};

/* Only the fixed, synchronous builtins can be required this way. Let
 * QuickJS link their existing ESM instances without pumping pending jobs. */
extern JSValue cz_node_frame(JSContext *, JSValueConst, int, JSValueConst *);

static JSValue require_builtin(JSContext *ctx, const char *name)
{
    char src[96] = "export {default} from '";
    char id[64] = "require:";
    strlcat(src, name, sizeof(src));
    strlcat(src, "';", sizeof(src));
    strlcat(id, name, sizeof(id));
    JSValue code = JS_Eval(ctx, src, strlen(src), id, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(code)) return code;
    JSValue promise = JS_EvalFunction(ctx, JS_DupValue(ctx, code));
    JSValue result = JS_EXCEPTION;
    if (!JS_IsException(promise)) {
        int state = JS_PromiseState(ctx, promise);
        if (state == JS_PROMISE_FULFILLED) {
            JSValue ns = JS_GetModuleNamespace(ctx, JS_VALUE_GET_PTR(code));
            if (!JS_IsException(ns)) result = JS_GetPropertyStr(ctx, ns, "default");
            JS_FreeValue(ctx, ns);
        } else if (state == JS_PROMISE_REJECTED) {
            JS_PromiseMarkAsHandled(ctx, promise);
            result = JS_Throw(ctx, JS_PromiseResult(ctx, promise));
        } else result = JS_ThrowTypeError(ctx, "Asynchronous module requires import()");
    }
    JS_FreeValue(ctx, promise);
    JS_FreeValue(ctx, code);
    return result;
}

JSValue node_web_streams(JSContext *ctx)
{
    return require_builtin(ctx, "node:stream/web");
}

JSValue node_perf_hooks(JSContext *ctx)
{
    return require_builtin(ctx, "node:perf_hooks");
}

static JSValue sd_helper(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args, int module)
{
    (void)self;
    (void)argc;
    (void)args;
    static const char *const helpers[] = {
        NODE_DIR "comparisons.js", NODE_DIR "parse-args.js", NODE_DIR "fs-sync.js",
        NODE_DIR "stream-operators.js", NODE_DIR "read-stream.js", NODE_DIR "write-stream.js",
        "node:readline", "node:util", NODE_DIR "console-table.js", "node:console",
        NODE_DIR "console-impl.js", NODE_DIR "stream-adapters.js"
    };
    return require_builtin(ctx, helpers[module]);
}

static JSValue cjs_file(JSContext *ctx, const char *path, int op)
{
    cz_stat_t st;
    if (strncmp(path, "/sd/", 4) || cz_stat(path, &st))
        return op == 0 ? JS_NewInt32(ctx, 0) : JS_ThrowReferenceError(ctx, "Cannot read %s", path);
    if (!op) return JS_NewInt32(ctx, st.is_dir ? 2 : 1);
    size_t n;
    char *data;
    if (st.is_dir || st.size > (1u << 20) || cz_read_file(path, &data, &n))
        return JS_ThrowReferenceError(ctx, "Cannot read %s (max 1 MiB)", path);
    char *src = data;
    if (n >= 3 && !memcmp(src, "\xef\xbb\xbf", 3)) { src += 3; n -= 3; }
    JSValue result = JS_EXCEPTION;
    if (op == 1) {
        result = JS_ParseJSON(ctx, src, n, path);
    } else {
        static const char prefix[] = "(function(exports, require, module, __filename, __dirname) {";
        static const char suffix[] = "\n})";
        if (n >= 2 && src[0] == '#' && src[1] == '!') src[0] = src[1] = '/';
        size_t len = sizeof(prefix)-1 + n + sizeof(suffix)-1;
        char *wrapper = js_malloc(ctx, len+1);
        if (wrapper) {
            memcpy(wrapper, prefix, sizeof(prefix)-1);
            memcpy(wrapper + sizeof(prefix)-1, src, n);
            memcpy(wrapper + sizeof(prefix)-1+n, suffix, sizeof(suffix));
            cz_free(data);
            result = JS_Eval(ctx, wrapper, len, path, JS_EVAL_TYPE_GLOBAL);
            js_free(ctx, wrapper);
            return result;
        }
    }
    cz_free(data);
    return result;
}

static JSValue module_access(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args)
{
    if (!argc) {
        JSValue names = JS_NewArray(ctx);
        if (JS_IsException(names)) return names;
        for (size_t i = 0; i < sizeof(builtins)/sizeof(*builtins); ++i) {
            JSValue name = JS_NewString(ctx, builtins[i].name + 5);
            if (JS_IsException(name) || JS_SetPropertyUint32(ctx, names, i, name) < 0) {
                JS_FreeValue(ctx, names);
                return JS_EXCEPTION;
            }
        }
        return names;
    }
    int32_t op;
    if (argc != 2 || !JS_IsString(args[1]) || JS_ToInt32(ctx, &op, args[0]))
        return JS_ThrowTypeError(ctx, "Invalid module request");
    size_t n;
    const char *name = JS_ToCStringLen(ctx, &n, args[1]);
    if (!name) return JS_EXCEPTION;
    JSValue value = JS_UNDEFINED;
    if (strlen(name) != n) value = JS_ThrowTypeError(ctx, "NUL in module name");
    else if (op == 3) {
        for (size_t i = 0; i < sizeof(builtins)/sizeof(*builtins); ++i)
            if (!strcmp(name, builtins[i].name + 5)) {
                value = require_builtin(ctx, builtins[i].name);
                break;
            }
    } else value = cjs_file(ctx, name, op);
    JS_FreeCString(ctx, name);
    return value;
}

/* Normalize before QuickJS caches modules so bare and prefixed imports
 * share one binding, including the single socket dispatcher. */
static char *resolve_import(JSContext *ctx, const char *base, const char *name)
{
    runner_t *r = JS_GetContextOpaque(ctx);
    if (JS_IsUndefined(r->resolve_import)) {
        JSValue mod = require_builtin(ctx, "node:module");
        if (JS_IsException(mod)) return NULL;
        JSValue fn = JS_GetPropertyStr(ctx, mod, "_resolveImport");
        JS_FreeValue(ctx, mod);
        if (JS_IsException(fn)) return NULL;
        r->resolve_import = fn;
    }
    JSValue args[] = {JS_NewString(ctx, name), JS_NewString(ctx, base)};
    char *result = NULL;
    if (!JS_IsException(args[0]) && !JS_IsException(args[1])) {
        JSValue value = JS_Call(ctx, r->resolve_import, JS_UNDEFINED, 2, args);
        if (!JS_IsException(value)) {
            size_t len;
            const char *file = JS_ToCStringLen(ctx, &len, value);
            if (file) {
                if (len >= CZ_PATH_MAX || strlen(file) != len)
                    JS_ThrowReferenceError(ctx, "invalid package path");
                else result = js_strdup(ctx, file);
                JS_FreeCString(ctx, file);
            }
            JS_FreeValue(ctx, value);
        }
    }
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    return result;
}

static char *normalize(JSContext *ctx, const char *base, const char *name, void *opaque)
{
    /* Both specifiers must expose the same POSIX object, including via require. */
    if (!strcmp(name, "path/posix") || !strcmp(name, "node:path/posix"))
        return js_strdup(ctx, "node:path");
    for (size_t i = 0; i < sizeof(builtins) / sizeof(*builtins); i++)
        if (!strcmp(name, builtins[i].name + 5)) return js_strdup(ctx, builtins[i].name);
    if (*name != '.' && *name != '/' && strncmp(name, "node:", 5) && !strncmp(base, "/sd/", 4))
        return resolve_import(ctx, base, name);
    if (*name != '.') return js_strdup(ctx, name);
    for (size_t i = 0; i < sizeof(builtins) / sizeof(*builtins); i++) {
        if (!strcmp(base, builtins[i].name)) {
            base = builtins[i].path;
            break;
        }
    }
    char buf[CZ_PATH_MAX], dir[CZ_PATH_MAX];
    if (strlcpy(dir, base, sizeof(dir)) >= sizeof(dir)) goto invalid;
    char *slash = strrchr(dir, '/');
    if (!slash) goto invalid;
    *slash = 0;
    if (!cz_path_join(buf, sizeof(buf), dir, name)) return js_strdup(ctx, buf);
invalid:
    JS_ThrowReferenceError(ctx, "invalid module path");
    return NULL;
}

static JSValue module_url(JSContext *ctx, const char *path)
{
    static const char hex[] = "0123456789ABCDEF";
    char url[7 + 3 * CZ_PATH_MAX] = "file://";
    size_t at = 7;
    for (const u8 *p = (const u8 *)path; *p; ++p) {
        if (at + 3 > sizeof(url)) return JS_ThrowRangeError(ctx, "Module URL too long");
        if ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= 'a' && *p <= 'z') || strchr("-._~/", *p)) url[at++] = *p;
        else {
            url[at++] = '%';
            url[at++] = hex[*p >> 4];
            url[at++] = hex[*p & 15];
        }
    }
    return JS_NewStringLen(ctx, url, at);
}

static int install_types(JSContext *ctx, JSValueConst meta)
{
    JSValue types = node_util_types(ctx);
    if (JS_IsException(types)) return -1;
    return JS_SetPropertyStr(ctx, meta, "types", types);
}

static JSValue compile_module(JSContext *ctx, const char *name, bool main)
{
    runner_t *runner = JS_GetContextOpaque(ctx);
    bool commonjs = !strncmp(name, "cjs:/sd/", 8);
    const char *path = commonjs ? name + 4 : name;
    for (size_t i = 0; i < sizeof(builtins) / sizeof(*builtins); i++)
        if (!strcmp(name, builtins[i].name)) path = builtins[i].path;
    int flags = JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY;
    static const char entry[] = "import {loadCommonJS} from 'node:module';"
        "export default loadCommonJS(import.meta.filename,import.meta.main);";
    const char *ext = strrchr(name, '.');
    JSValue v = main && runner->source
        ? JS_Eval(ctx, runner->source, runner->source_len, name, flags)
        : commonjs || (ext && !strcmp(ext, ".cjs") && !strncmp(name, "/sd/", 4))
        ? JS_Eval(ctx, entry, sizeof(entry)-1, name, flags)
        : eval_file(ctx, path, name, flags);
    if (JS_IsException(v)) return v;
    JSValue meta = JS_GetImportMeta(ctx, JS_VALUE_GET_PTR(v));
    if (JS_IsException(meta) ||
        JS_SetPropertyStr(ctx, meta, "filename", JS_NewString(ctx, path)) < 0 ||
        JS_SetPropertyStr(ctx, meta, "url", module_url(ctx, path)) < 0 ||
        (!strcmp(name, "node:util") &&
            (JS_SetPropertyStr(ctx, meta, "comparisons",
                JS_NewCFunctionMagic(ctx, sd_helper, "comparisons", 0, JS_CFUNC_generic_magic, 0)) < 0 ||
             JS_SetPropertyStr(ctx, meta, "parseArgs",
                JS_NewCFunctionMagic(ctx, sd_helper, "parseArgs", 0, JS_CFUNC_generic_magic, 1)) < 0)) ||
        (!strcmp(name, "node:console") &&
            (JS_SetPropertyStr(ctx, meta, "print", JS_NewCFunction(ctx, log_line, "print", 1)) < 0 ||
             JS_SetPropertyStr(ctx, meta, "implementation",
                JS_NewCFunctionMagic(ctx, sd_helper, "implementation", 0, JS_CFUNC_generic_magic, 10)) < 0)) ||
        (!strcmp(name, NODE_DIR "console-impl.js") &&
            (JS_SetPropertyStr(ctx, meta, "print", JS_NewCFunction(ctx, log_line, "print", 1)) < 0 ||
             JS_SetPropertyStr(ctx, meta, "util",
                JS_NewCFunctionMagic(ctx, sd_helper, "util", 0, JS_CFUNC_generic_magic, 7)) < 0 ||
             JS_SetPropertyStr(ctx, meta, "table",
                JS_NewCFunctionMagic(ctx, sd_helper, "table", 0, JS_CFUNC_generic_magic, 8)) < 0)) ||
        (!strcmp(name, NODE_DIR "console-table.js") && JS_SetPropertyStr(ctx, meta, "width",
            JS_NewCFunction(ctx, console_width, "width", 1)) < 0) ||
        (!strcmp(name, "node:async_hooks") && JS_SetPropertyStr(ctx, meta, "frame",
            JS_NewCFunction(ctx, cz_node_frame, "frame", 0)) < 0) ||
        (!strcmp(name, "node:fs") && JS_SetPropertyStr(ctx, meta, "sync",
            JS_NewCFunctionMagic(ctx, sd_helper, "sync", 0, JS_CFUNC_generic_magic, 2)) < 0) ||
        (!strcmp(name, "node:stream") &&
            (JS_SetPropertyStr(ctx, meta, "operators",
                JS_NewCFunctionMagic(ctx, sd_helper, "operators", 0, JS_CFUNC_generic_magic, 3)) < 0 ||
             JS_SetPropertyStr(ctx, meta, "adapters",
                JS_NewCFunctionMagic(ctx, sd_helper, "adapters", 0, JS_CFUNC_generic_magic, 11)) < 0)) ||
        (!strcmp(name, NODE_DIR "file-handle.js") &&
            (JS_SetPropertyStr(ctx, meta, "readStream",
                JS_NewCFunctionMagic(ctx, sd_helper, "readStream", 0, JS_CFUNC_generic_magic, 4)) < 0 ||
             JS_SetPropertyStr(ctx, meta, "writeStream",
                JS_NewCFunctionMagic(ctx, sd_helper, "writeStream", 0, JS_CFUNC_generic_magic, 5)) < 0 ||
             JS_SetPropertyStr(ctx, meta, "readline",
                JS_NewCFunctionMagic(ctx, sd_helper, "readline", 0, JS_CFUNC_generic_magic, 6)) < 0)) ||
        (!strcmp(name, NODE_DIR "parse-args.js") && JS_SetPropertyStr(ctx, meta, "argvStart",
            JS_NewInt32(ctx, !strcmp(runner->argv[1], "-e") ? 1 : 2)) < 0) ||
        (!strcmp(name, "node:util/types") && install_types(ctx, meta) < 0) ||
        (!strcmp(name, "node:process") && JS_SetPropertyStr(ctx, meta, "exitVM",
            JS_NewCFunction(ctx, exit_vm, "exitVM", 1)) < 0) ||
        (!strcmp(name, "node:process") && JS_SetPropertyStr(ctx, meta, "ttyIO",
            JS_NewCFunction(ctx, tty_io, "ttyIO", 1)) < 0) ||
        JS_SetPropertyStr(ctx, meta, "main", JS_NewBool(ctx, main)) < 0 ||
        ((!strcmp(name, "node:module") || !strcmp(name, "node:process")) && JS_SetPropertyStr(ctx, meta, "access",
            JS_NewCFunction(ctx, module_access, "access", 0)) < 0)) {
        JS_FreeValue(ctx, v);
        v = JS_EXCEPTION;
    }
    JS_FreeValue(ctx, meta);
    return v;
}

static JSModuleDef *load_module(JSContext *ctx, const char *name, void *opaque)
{
    JSValue v = compile_module(ctx, name, false);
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
    JSValue args[] = {JS_NewCFunctionMagic(ctx, sd_helper, "console", 0, JS_CFUNC_generic_magic, 9),
                      JS_NewCFunction(ctx, clock_ms, "now", 0), JS_NewArray(ctx),
                      JS_NewString(ctx, cz_shell_cwd(r->tty)), node_binding(ctx, &r->io),
                      JS_NewCFunction(ctx, cz_node_frame, "frame", 0)};
    JSValue tick = JS_EXCEPTION;
    for (int i = 0; i < 6; i++) if (JS_IsException(args[i])) goto out;
    int index = 0;
    for (int i = 0; i < r->argc; i++) {
        if (i && i < start && !(i == 1 && start == 2)) continue;
        JSValue v = JS_NewString(ctx, i == 0 ? "node" : i == 1 ? entry : r->argv[i]);
        if (JS_IsException(v) || JS_SetPropertyUint32(ctx, args[2], index++, v) < 0) goto out;
    }
    tick = JS_Call(ctx, fn, JS_UNDEFINED, 6, args);
    const char *bootstrap[] = {NODE_DIR "bytes.js", NODE_DIR "web-url.js",
                               NODE_DIR "web-events.js", NODE_DIR "fetch.js", NODE_DIR "websocket.js"};
    for (size_t i = 0; i < sizeof(bootstrap)/sizeof(*bootstrap) && !JS_IsException(tick); ++i) {
        JSValue value = eval_file(ctx, bootstrap[i], bootstrap[i], JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(value)) {
            JS_FreeValue(ctx, tick);
            tick = JS_EXCEPTION;
        } else JS_FreeValue(ctx, value);
    }
out:
    for (int i = 0; i < 6; i++) JS_FreeValue(ctx, args[i]);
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
    JSValue drain = JS_UNDEFINED;
    JSValue process = JS_UNDEFINED;
    JSValue main = JS_UNDEFINED;
    JSValue ui = JS_UNDEFINED, entry = JS_UNDEFINED;
    bool mounted = false;
    int status = 1;
    if (JS_IsException(tick)) goto error;
    JSValue setup = eval_file(ctx, NODE_DIR "task-queues.js", NODE_DIR "task-queues.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(setup)) goto error;
    JSValue hooks[] = {JS_NewCFunction(ctx, schedule_ticks, "scheduleTicks", 0),
                       JS_NewCFunction(ctx, cz_node_frame, "frame", 0)};
    drain = JS_IsException(hooks[0]) || JS_IsException(hooks[1]) ? JS_EXCEPTION
            : JS_Call(ctx, setup, JS_UNDEFINED, 2, hooks);
    JS_FreeValue(ctx, hooks[0]);
    JS_FreeValue(ctx, hooks[1]);
    JS_FreeValue(ctx, setup);
    if (JS_IsException(drain)) goto error;
    process = require_builtin(ctx, "node:process");
    if (JS_IsException(process)) goto error;
    if (r->view) {
        JSValue init = eval_file(ctx, NODE_DIR "ui.js", NODE_DIR "ui.js", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(init)) goto error;
        JSValue hooks_ui[] = {JS_NewCFunction(ctx, node_view_publish, "publish", 9),
                              JS_NewCFunction(ctx, node_surface, "surface", 2)};
        ui = JS_IsException(hooks_ui[0]) || JS_IsException(hooks_ui[1]) ? JS_EXCEPTION :
             JS_Call(ctx, init, JS_UNDEFINED, 2, hooks_ui);
        JS_FreeValue(ctx, hooks_ui[0]);
        JS_FreeValue(ctx, hooks_ui[1]);
        JS_FreeValue(ctx, init);
        if (JS_IsException(ui)) goto error;
    }
    main = expr ? JS_Eval(ctx, r->argv[2], strlen(r->argv[2]), path, JS_EVAL_TYPE_MODULE)
                : compile_module(ctx, path, true);
    if (!expr && !JS_IsException(main)) {
        if (r->view) entry = JS_DupValue(ctx, main);
        main = JS_EvalFunction(ctx, main);
    }
    if (JS_IsException(main)) goto error;
    JSRuntime *rt = JS_GetRuntime(ctx);
    /* ESM entry already runs inside a microtask checkpoint. CommonJS and
     * subsequent host callbacks start outside it, with ticks first. */
    const char *ext = strrchr(path, '.');
    bool in_module = expr || !ext || strcmp(ext, ".cjs");
    bool prefer_input = true;
    /* QuickJS normally allows 50% growth between cycle collections. At
     * high occupancy the arenas and outstanding I/O can hit the VM limit
     * first. Collect at a job boundary and require fresh growth before
     * retrying if most of the heap is still live. */
    const size_t pressure = r->limit - r->limit / 8;
    size_t low_water = 0;
    while (!cooperate(rt, r)) {
        if (r->backing < low_water) low_water = r->backing;
        if (r->backing >= pressure && r->backing - low_water >= r->limit / 32) {
            JS_RunGC(rt);
            low_water = r->backing;
        }
        JSContext *owner;
        int rc;
        do {
            if (!in_module && r->ticks_pending) {
                JSValue result = JS_Call(ctx, drain, JS_UNDEFINED, 0, NULL);
                if (JS_IsException(result)) goto error;
                JS_FreeValue(ctx, result);
                r->ticks_pending = false;
            }
            in_module = false;
            while ((rc = JS_ExecutePendingJob(rt, &owner)) > 0)
                if (cooperate(rt, r)) goto out;
            if (rc < 0) goto error;
        } while (r->ticks_pending);
        if (r->count || r->overflow || JS_PromiseState(ctx, main) == JS_PROMISE_REJECTED) {
            report(ctx, r, JS_PromiseResult(ctx, r->count ? r->rejected[0] : main));
            goto out;
        }
        /* Readiness is level-triggered. Coalesce earlier ACK/input bursts
         * before checking all sources. New signals survive until the wait. */
        cz_irqflags_t flags = cz_irq_save();
        r->io.ready.count = 0;
        cz_irq_restore(flags);
        /* Signals are sticky. Check after coalescing notifications so a
         * stop posted before this iteration cannot be slept through. */
        if (cz_proc_stopping()) {
            r->stopped = true;
            break;
        }
        if (r->view && JS_PromiseState(ctx, main) == JS_PROMISE_FULFILLED) {
            /* A module may request a frame before its default export mounts. */
            int action = JS_IsUndefined(entry) ? node_view_action(r->view) : -1;
            if (!JS_IsUndefined(entry) || action >= 0) {
                JSValue args[] = {JS_NewInt32(ctx, action), JS_UNDEFINED};
                if (action == NODE_FRAME) args[1] = JS_NewFloat64(ctx, (double)cz_time_us()/1000.0);
#if defined(CZ_ZCLAW) && defined(CZ_IME_SKK)
                if (action >= NODE_COMMIT) {
                    args[1] = node_view_commit(ctx,r->view);
                    if (JS_IsException(args[1])) goto error;
                }
#endif
                if (!JS_IsUndefined(entry)) {
                    JSValue ns = JS_GetModuleNamespace(ctx, JS_VALUE_GET_PTR(entry));
                    if (JS_IsException(ns)) goto error;
                    args[1] = JS_GetPropertyStr(ctx, ns, "default");
                    JS_FreeValue(ctx, ns);
                    JS_FreeValue(ctx, entry);
                    entry = JS_UNDEFINED;
                    if (JS_IsException(args[1])) goto error;
                }
                JSValue result = JS_Call(ctx, ui, JS_UNDEFINED, 2, args);
                JS_FreeValue(ctx, args[1]);
                if (JS_IsException(result)) goto error;
                mounted = JS_ToBool(ctx, result);
                JS_FreeValue(ctx, result);
                if (action == NODE_FRAME) node_frame_done(r->view, rt, r->backing);
                continue;
            }
        }
        if (r->reading_stdin && prefer_input) {
            int input = pump_stdin(ctx, r, process);
            if (input < 0) goto error;
            if (input) {
                prefer_input = false;
                continue;
            }
        }
        bool retry_input = !prefer_input;
        prefer_input = true;
        bool reading = r->reading_stdin;
        JSValue active = JS_NewBool(ctx, mounted || reading || r->io.active > r->io.unreferenced);
        JSValue v = JS_Call(ctx, tick, JS_UNDEFINED, 1, &active);
        if (JS_IsException(v)) goto error;
        int32_t ms;
        rc = JS_ToInt32(ctx, &ms, v);
        JS_FreeValue(ctx, v);
        if (rc < 0) goto error;
        if (r->ticks_pending || JS_IsJobPending(rt)) continue;
        if (r->reading_stdin && (retry_input || !reading)) continue;
        /* Idle HTTP connections still receive readiness events while other
         * work is alive, but must not keep an otherwise finished VM alive. */
        if (((mounted || r->reading_stdin) && ms != 0) ||
            (r->io.active && (ms > 0 || (ms < 0 && r->io.active > r->io.unreferenced)))) {
            if (!r->reading_stdin && cz_shell_check_input(r->tty)) {
                r->stopped = true;
                break;
            }
#ifdef CZ_NODE_TRACE
            r->io_waits++;
            if (ms > 0) r->io_deadlines++;
#endif
            cz_sem_wait(&r->io.ready, ms);
            if (r->view) r->deadline = cz_time_us() + 5000000;
            r->stopped = cz_proc_stopping() || cz_shell_check_input(r->tty);
            continue;
        }
        if (ms < 0) {
            if (JS_PromiseState(ctx, main) == JS_PROMISE_PENDING) {
                cz_tty_puts(r->tty, "node: unsettled top-level await\n");
                goto out;
            }
            JSValue on_exit = JS_GetPropertyStr(ctx, process, "_emitExit");
            if (JS_IsException(on_exit)) goto error;
            JSValue code = JS_Call(ctx, on_exit, process, 0, NULL);
            JS_FreeValue(ctx, on_exit);
            if (JS_IsException(code)) goto error;
            if (!JS_IsException(code) && JS_ToInt32(ctx, &ms, code) == 0) status = ms & 255;
            JS_FreeValue(ctx, code);
            goto out;
        }
        if (ms > 0) {
            r->stopped = cz_shell_sleep(r->tty, ms);
            if (r->view) r->deadline = cz_time_us() + 5000000;
        }
    }
    goto out;
error:
    if (!r->stopped && !r->exiting) report(ctx, r, JS_GetException(ctx));
out:
    JS_FreeValue(ctx, entry);
    JS_FreeValue(ctx, ui);
    JS_FreeValue(ctx, process);
    JS_FreeValue(ctx, main);
    JS_FreeValue(ctx, drain);
    JS_FreeValue(ctx, tick);
    return r->exiting ? r->status : r->stopped ? 130 : status;
}

static void run_vm(runner_t *r)
{
    JSRuntime *rt = JS_NewRuntime2(&allocator, r);
    if (rt) {
        JS_SetMemoryLimit(rt, r->limit);
        JS_SetMaxStackSize(rt, 768u << 10);
        JS_SetInterruptHandler(rt, cooperate, r);
        JS_SetModuleLoaderFunc(rt, normalize, load_module, NULL);
        JS_SetHostPromiseRejectionTracker(rt, rejection, r);
        JSContext *ctx = JS_NewContext(rt);
        if (ctx) {
            JS_SetContextOpaque(ctx, r);
#ifdef CZ_ZCLAW
            extern void zclaw_bind(JSContext *, const char *, bool);
            zclaw_bind(ctx, r->argv[1], r->view && !r->source);
#endif
            cz_sem_init(&r->io.ready, 0);
            r->io.tty = r->tty;
            cz_shell_watch_input(r->tty, signal_input, &r->io.ready);
            cz_proc_set_notify(&r->io.ready);
            r->resolve_import = JS_UNDEFINED;
            r->status = run(ctx, r);
            cz_proc_set_notify(NULL);
            JS_FreeValue(ctx, r->resolve_import);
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
}

int node_view_vm(node_view_t *view, cz_tty_t *tty, const char *path, const char *source, size_t len)
{
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    char *args[] = {"node", (char *)path, NULL};
    runner_t r = {.view = view, .source = source, .source_len = len,
                  .tty = tty, .argc = 2, .argv = args, .status = 1,
                  .limit = heap.free / 2, .deadline = cz_time_us() + 5000000};
    run_vm(&r);
    if (cz_time_us() >= r.deadline && !r.stopped) {
        cz_tty_puts(tty, "UI time limit exceeded\n");
        return 1;
    }
    return r.status;
}

static void worker(void *arg)
{
    runner_t *r = arg;
    run_vm(r);
    cz_sem_post(&r->done);
}

static int launch(cz_tty_t *tty, int argc, char **argv, bool own_stack)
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
    if (own_stack) {
        run_vm(&r);
    } else {
        cz_sem_init(&r.done, 0);
        if (!cz_thread_create("node", worker, &r, NODE_STACK, CZ_PRIO_NORMAL)) return 1;
        cz_sem_wait(&r.done, -1);
    }
    return r.status;
}

static int cmd_node(cz_tty_t *t, int argc, char **argv) { return launch(t, argc, argv, false); }
static int job_node(cz_tty_t *t, int argc, char **argv) { return launch(t, argc, argv, true); }
static const cz_shell_job_t node_job = {NODE_STACK, job_node};
CZ_SHELL_CMD_JOB(node, "node file.js [args] | node -e 'code' - run an ES module", cmd_node, &node_job);
#ifdef CZ_ZCLAW
int cz_sora_run(cz_tty_t *tty, int argc, char **args)
{
    return launch(tty, argc, args, true);
}

static int cmd_zclaw(cz_tty_t *tty, int argc, char **argv)
{
    extern int cz_zcode_generated(const char *tree, const char *name, bool jsx);
    char *args[66] = {"node", "/sd/zclaw/make.mjs"};
    if (argc < 4 || argc > 64) {
        cz_tty_puts(tty, "Usage: zclaw TREE NAME [--jsx|--hono] prompt... | --demo | --studio | --motion\n");
        return 1;
    }
    for (int i = 1; i < argc; ++i) args[i+1] = argv[i];
    int rc = launch(tty, argc+1, args, false);
    if (!rc && cz_zcode_generated(argv[1], argv[2], !strcmp(argv[3], "--jsx")))
        cz_tty_puts(tty, "Open the new file manually with Ctrl+O.\n");
    return rc;
}
CZ_SHELL_CMD(zclaw, "zclaw TREE NAME prompt... - create an Oxide app and open zcode", cmd_zclaw);
#endif
#endif
