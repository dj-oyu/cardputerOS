"""Build the freestanding QuickJS-NG core. The compiler lives on SD."""
import hashlib
import json
import os
import re
import subprocess
from pathlib import Path
import sys
import tarfile

flags = sys.argv[sys.argv.index("--") + 1:]
node = Path(sys.argv[sys.argv.index("--module") + 1]).name == "node"
oxide = node and "-DCZ_OXIDE_SHELL" in flags
if not oxide and ("-DCZ_NODE" if node else "-DCZ_TYPESCRIPT") not in flags:
    print("{}")
    sys.exit(0)

out = Path(sys.argv[sys.argv.index("--out") + 1])
deps = Path(os.environ.get("CZ_TS_DEPS", "build/ts"))


def write(name, data):
    path = out / name
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)
    return str(path)


def iterator_slots(data):
    """Reuse private iteration state, never observable promises or results."""
    def change(old, new):
        nonlocal data
        assert data.count(old) == 1, old
        data = data.replace(old, new)

    # Async functions, async generators and AsyncFromSync all perform
    # PromiseResolve on their input. Only primitives without a promise
    # hook can skip that allocation. Keep constructor/then lookups intact.
    data, count = re.subn(
        rb"js_promise_resolve\(ctx, ctx->promise_ctor,\n +1, vc\(&value\), 0\);",
        b"node_await_input(ctx, value);", data)
    assert count == 3
    anchor = b"static bool js_async_function_resume(JSContext *ctx, JSAsyncFunctionData *s)\n{"
    change(anchor, b"""static JSValue node_await_input(JSContext *ctx, JSValue value)
{
    if (!JS_IsObject(value) && !ctx->rt->promise_hook)
        return js_dup(value);
    return js_promise_resolve(ctx, ctx->promise_ctor, 1, vc(&value), 0);
}

static bool node_await_ready(JSContext *ctx, JSValueConst input)
{
    return !JS_IsObject(input) || JS_PromiseState(ctx, input) == JS_PROMISE_FULFILLED;
}

""" + anchor)
    change(b"js_async_function_resolve_create(ctx, s, resolving_funcs)",
           b"js_async_function_resolve_create(ctx, s, resolving_funcs, node_await_ready(ctx, promise))")
    # On success an async function needs just its resolve callback.
    start = data.index(b"static int js_async_function_resolve_create(")
    end = data.index(b"static JSValue node_await_input", start)
    func = data[start:end]
    assert func.count(b"JSValue *resolving_funcs)") == func.count(b"for(i = 0; i < 2; i++) {") == 1
    change(func, func.replace(b"JSValue *resolving_funcs)", b"JSValue *resolving_funcs, bool ready)")
           .replace(b"for(i = 0; i < 2; i++) {", b"""resolving_funcs[1] = JS_UNDEFINED;
    for(i = 0; i < (ready ? 1 : 2); i++) {"""))
    # The existing job queue roots the generator and the value until
    # resume. No pair of closures, and no generator -> callback cycle.
    anchor = b"static int js_async_generator_await(JSContext *ctx,"
    change(anchor, b"""static JSValue node_resume_generator(JSContext *ctx, int argc, JSValueConst *args)
{
    return js_async_generator_resolve_function(ctx, JS_UNDEFINED, 1, args + 1, 0, args);
}

""" + anchor)
    anchor = b"    if (js_async_generator_resolve_function_create(ctx, JS_MKPTR(JS_TAG_OBJECT, s->generator),"
    change(anchor, b"""    if (node_await_ready(ctx, promise)) {
        JSValue args[2] = { JS_MKPTR(JS_TAG_OBJECT, s->generator),
            JS_IsObject(promise) ? JS_PromiseResult(ctx, promise) : js_dup(promise) };
        res = JS_EnqueueJob(ctx, node_resume_generator, 2, vc(args));
        JS_FreeValue(ctx, args[1]);
        JS_FreeValue(ctx, promise);
        return res;
    }
""" + anchor)

    # A fulfilled input has no reaction to park. Enqueue exactly one job
    # with the current async frame. Rejections retain host tracking.
    anchor = b"    rd_array[0] = NULL;\n    rd_array[1] = NULL;"
    change(anchor, b"""    if (!JS_IsObject(promise) || s->promise_state == JS_PROMISE_FULFILLED) {
        JSValueConst handler = resolve_reject[0];
        JSValueConst args[] = { cap_resolving_funcs[0], cap_resolving_funcs[1],
            JS_IsFunction(ctx, handler) ? handler : JS_UNDEFINED, JS_FALSE,
            s ? s->promise_result : promise };
        if (s)
            s->is_handled = true;
        return JS_EnqueueJob(ctx, promise_reaction_job, 5, args);
    }
""" + anchor)

    # Keep the first request in the generator. The queue alone cannot
    # indicate availability: resolving a detached request can reenter JS.
    change(b"} JSAsyncGeneratorData;", b"""    JSAsyncGeneratorRequest first;
    bool first_busy, settling;
} JSAsyncGeneratorData;""")
    change(b"    req = js_mallocz(ctx, sizeof(*req));", b"""    if (!s->first_busy) {
        s->first_busy = true;
        req = &s->first;
    } else {
        req = js_mallocz(ctx, sizeof(*req));
    }""")
    change(b"        js_free_rt(rt, req);", b"""        if (req != &s->first)
            js_free_rt(rt, req);""")
    change(b"    js_free(ctx, next);", b"""    if (next == &s->first)
        s->first_busy = false;
    else
        js_free(ctx, next);""")

    # Promise resolution reads result.then, which can itself call next().
    # Only the active drain may resume the frame, including after return().
    change(b"    list_del(&next->link);\n    ret = JS_Call(ctx, next->resolving_funcs",
           b"    list_del(&next->link);\n    s->settling = true;\n    ret = JS_Call(ctx, next->resolving_funcs")
    change(b"    if (next == &s->first)", b"    s->settling = false;\n    if (next == &s->first)")
    change(b"    if (s->state != JS_ASYNC_GENERATOR_STATE_EXECUTING) {",
           b"    if (!s->settling && s->state != JS_ASYNC_GENERATOR_STATE_EXECUTING) {")
    change(b"""            goto done;
        case JS_ASYNC_GENERATOR_STATE_SUSPENDED_YIELD:""",
           b"""            break;
        case JS_ASYNC_GENERATOR_STATE_SUSPENDED_YIELD:""")
    change(b"            js_async_generator_resolve(ctx, s, arg, true);\n        }",
           b"            js_async_generator_resolve(ctx, s, arg, true);\n        }\n        js_async_generator_resume_next(ctx, s);")

    # AsyncFromSync wraps each value in a fresh result after await. Its
    # handler captures only the done bit, so share two per realm.
    for pattern in (b"    JSValue promise_ctor;", b"    ctx->promise_ctor = JS_NULL;",
                    b"    JS_MarkValue(rt, ctx->promise_ctor, mark_func);",
                    b"    JS_FreeValue(ctx, ctx->promise_ctor);"):
        fields = [pattern.replace(b"promise_ctor", b"iter_unwrap[2]")] if pattern.startswith(b"    JSValue") else [
            pattern.replace(b"promise_ctor", b"iter_unwrap[" + i + b"]") for i in (b"0", b"1")]
        change(pattern, b"\n".join([pattern, *fields]))
    change(b"""    func_data[0] = js_bool(done);
    return JS_NewCFunctionData(ctx, js_async_from_sync_iterator_unwrap,
                               1, 0, 1, func_data);""", b"""    JSValue *slot = &ctx->iter_unwrap[done];
    if (JS_IsNull(*slot)) {
        func_data[0] = js_bool(done);
        JSValue fn = JS_NewCFunctionData(ctx, js_async_from_sync_iterator_unwrap,
                                         1, 0, 1, func_data);
        if (JS_IsException(fn))
            return fn;
        *slot = fn;
    }
    return js_dup(*slot);""")
    return data


def async_frames(data):
    """Capture Node context at reaction registration, not at settlement."""
    def change(old, new, count=1):
        nonlocal data
        assert data.count(old) == count, old
        data = data.replace(old, new)

    # One optional object pointer per continuation. No wrapper functions,
    # JS property lookups or extra allocations on the Promise path.
    change(b"    JSValue current_exception;", b"""    JSObject *node_frame;
    JSValue current_exception;""")
    change(b"    JSJobFunc *job_func;", b"""    JSObject *node_frame;
    JSJobFunc *job_func;""")
    change(b"    JSValue handler;\n} JSPromiseReactionData;",
           b"    JSValue handler;\n    JSObject *node_frame;\n} JSPromiseReactionData;")
    sig = b"""int JS_EnqueueJob(JSContext *ctx, JSJobFunc *job_func,
                  int argc, JSValueConst *argv)"""
    change(sig, b"""static inline JSValue node_frame_value(JSObject *frame)
{
    return frame ? JS_MKPTR(JS_TAG_OBJECT, frame) : JS_UNDEFINED;
}

static inline JSObject *node_capture(JSObject *frame)
{
    if (frame) js_dup(node_frame_value(frame));
    return frame;
}

/* No argument reads the frame. Exchange transfers the old root to JS. */
JSValue cz_node_frame(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    JSValue prior = node_frame_value(ctx->rt->node_frame);
    if (!argc) return js_dup(prior);
    ctx->rt->node_frame = JS_IsObject(argv[0]) ? node_capture(JS_VALUE_GET_OBJ(argv[0])) : NULL;
    return prior;
}

static int node_enqueue(JSContext *ctx, JSJobFunc *job_func,
                        int argc, JSValueConst *argv, JSObject *frame)""")
    change(b"    e->job_func = job_func;", b"""    e->node_frame = node_capture(frame);
    e->job_func = job_func;""")
    anchor = b"bool JS_IsJobPending(JSRuntime *rt)"
    change(anchor, sig + b"""
{
    return node_enqueue(ctx, job_func, argc, argv, ctx->rt->node_frame);
}

""" + anchor)
    change(b"    res = e->job_func(e->ctx, e->argc, vc(e->argv));", b"""    JSObject *prior = rt->node_frame;
    rt->node_frame = e->node_frame;
    res = e->job_func(e->ctx, e->argc, vc(e->argv));
    JS_FreeValueRT(rt, node_frame_value(rt->node_frame));
    rt->node_frame = prior;""")
    change(b"    rt->in_free = true;", b"""    rt->in_free = true;
    JS_FreeValueRT(rt, node_frame_value(rt->node_frame));
    rt->node_frame = NULL;""")
    change(b"        js_free_rt(rt, e);\n    }\n    init_list_head(&rt->job_list);",
           b"""        JS_FreeValueRT(rt, node_frame_value(e->node_frame));
        js_free_rt(rt, e);
    }
    init_list_head(&rt->job_list);""")
    change(b"        rd->handler = js_dup(handler);", b"""        rd->node_frame = node_capture(ctx->rt->node_frame);
        rd->handler = js_dup(handler);""")
    change(b"    JS_FreeValueRT(rt, rd->handler);", b"""    JS_FreeValueRT(rt, node_frame_value(rd->node_frame));
    JS_FreeValueRT(rt, rd->handler);""")
    change(b"            JS_MarkValue(rt, rd->handler, mark_func);",
           b"""            JS_MarkValue(rt, node_frame_value(rd->node_frame), mark_func);
            JS_MarkValue(rt, rd->handler, mark_func);""")
    change(b"JS_EnqueueJob(ctx, promise_reaction_job, 5, args);",
           b"node_enqueue(ctx, promise_reaction_job, 5, args, rd->node_frame);", 2)
    return data


def archive(name, digest):
    path = deps / name
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Unexpected {path}")
    return tarfile.open(path)


def library_source_hooks(data):
    # Mirror the bytecode writer's STRIP_SOURCE at compile time. Keep
    # pc2line and filenames for stack traces, even for bundled modules.
    for anchor, extra in (
        (b"bool is_module; /* parsing a module */", b"\n    bool omit_source;"),
        (b"s->is_module = (m != NULL);", b"\n    s->omit_source = flags & JS_EVAL_FLAG_OMIT_SOURCE;"),
    ):
        assert data.count(anchor) == 1
        data = data.replace(anchor, anchor + extra)
    assert data.count(b"->source = js_strndup(") == 3
    for start in (b"js_free(ctx, ctor_fd->source);", b"fd->source_len = s->last_ptr - ptr;",
                  b"fd->source_len = s->buf_ptr - ptr;"):
        assert data.count(start) == 1
        pos = data.index(start)
        indent = data[data.rindex(b"\n", 0, pos)+1:pos]
        end = data.index(b"goto fail;", pos) + len(b"goto fail;")
        block = data[pos:end]
        assert block.count(b"->source = js_strndup(") == 1
        data = (data[:pos] + b"if (!s->omit_source) {\n    " + indent +
                block.replace(b"\n", b"\n    ") + b"\n" + indent + b"}" + data[end:])
    return data


def decode_hooks(data):
    """Reuse QuickJS's scan for valid input. Preserve internal WTF-8 strings."""
    sig = b"JSValue JS_NewStringLen(JSContext *ctx, const char *buf, size_t buf_len)"
    assert data.count(sig) == 1
    data = data.replace(sig, b"""extern size_t cz_utf8_lossy(uint16_t *, const uint8_t *, size_t);
static JSValue node_string_len(JSContext *ctx, const char *buf, size_t buf_len, bool lossy);
JSValue JS_NewStringLen(JSContext *ctx, const char *buf, size_t buf_len)
{
    return node_string_len(ctx, buf, buf_len, false);
}
JSValue cz_node_decode(JSContext *ctx, const char *buf, size_t buf_len)
{
    return node_string_len(ctx, buf, buf_len, true);
}
static JSValue node_string_len(JSContext *ctx, const char *buf, size_t buf_len, bool lossy)""")
    scan = b"    kind = utf8_scan(buf, buf_len, &len);"
    assert data.count(scan) == 1
    return data.replace(scan, scan + b"""
    if (unlikely(lossy && (kind & UTF8_HAS_ERRORS))) {
        if (buf_len > JS_STRING_LEN_MAX)
            return JS_ThrowRangeError(ctx, "invalid string length");
        str = js_alloc_string(ctx, buf_len, 1);
        if (unlikely(!str))
            return JS_EXCEPTION;
        str->len = cz_utf8_lossy(str16(str), (const uint8_t *)buf, buf_len);
        return JS_MKPTR(JS_TAG_STRING, str);
    }""")


def json_hooks(data):
    """Keep the pinned engine's escaping, traversal and exception handling.

    Write quoted keys and values into the caller's buffer. Keep val1 borrowed
    so the callers retain their usual single cleanup on success or failure.
    """
    a = data.index(b"static JSValue JS_ToQuotedString(")
    b = data.index(b"static __maybe_unused void JS_DumpObjectHeader", a)
    quote = data[a:b]
    quote = quote.replace(b"static JSValue JS_ToQuotedString(JSContext *ctx, JSValueConst val1)",
                          b"""extern size_t cz_json_run(const uint8_t *, size_t, bool);
static int js_write_quoted(JSContext *ctx, JSValueConst val1, StringBuffer *b)""")
    quote = quote.replace(b"    StringBuffer b_s, *b = &b_s;\n", b"")
    quote = quote.replace(b"return val;", b"return -1;")
    # Reserve at least the input length plus quotes in the final buffer.
    # For UTF-16 this also widens once before any code units are appended.
    quote = quote.replace(b"    if (string_buffer_init(ctx, b, p->len + 2))", b"""    int required = p->len > JS_STRING_LEN_MAX - b->len - 2
        ? JS_STRING_LEN_MAX + 1 : b->len + p->len + 2;
    if (required > b->size &&
        string_buffer_realloc(b, required, p->is_wide_char ? 0x100 : 0))""")
    quote = quote.replace(b"        c = string_getc(p, &i);", b"""        if (!p->is_wide_char && p->len - i >= 16) {
            const uint8_t *src = str8(p) + i;
            int n = cz_json_run(src, p->len - i, false);
            if (n && string_buffer_write8(b, src, n))
                goto fail;
            i += n;
            if (i == p->len)
                break;
        }
        c = string_getc(p, &i);""")
    quote = quote.replace(b"return string_buffer_end(b);", b"return 0;")
    quote = quote.replace(b"string_buffer_free(b);\n    return JS_EXCEPTION;", b"return -1;")
    data = data[:a] + quote + data[b:]
    a = data.index(b"static JSValue JS_ToQuotedStringFree(")
    b = data.index(b"static JSValue js_json_check(", a)
    data = data[:a] + data[b:]
    a = data.index(b"                    prop = JS_ToQuotedStringFree(")
    b = data.index(b"                    string_buffer_putc8(jsc->b, ':');", a)
    data = data[:a] + b"""                    if (string_buffer_concat_value(jsc->b, sep) ||
                        js_write_quoted(ctx, prop, jsc->b)) {
                        JS_FreeValue(ctx, v);
                        goto exception;
                    }
""" + data[b:]
    a = data.index(b"        val = JS_ToQuotedStringFree(")
    b = data.index(b"    case JS_TAG_FLOAT64:", a)
    data = data[:a] + b"""        ret = js_write_quoted(ctx, val, jsc->b);
        JS_FreeValue(ctx, val);
        return ret;
""" + data[b:]
    # Stop on high bytes here so the existing UTF-8 decoder sees them.
    a = data.index(b"        while (p < s->buf_end", data.index(b"static int json_parse_string("))
    b = data.index(b"        // Write batched ASCII", a)
    data = data[:a] + b"""        if (s->buf_end - p >= 16 && *p >= 0x20 && *p < 0x80 &&
            *p != '"' && *p != '\\\\')
            p += cz_json_run(p, s->buf_end - p, true);
        else {
""" + b"".join(b"    " + line for line in data[a:b].rstrip().splitlines(keepends=True)) + b"\n        }\n" + data[b:]
    return data


if node:
    # Compile the no_std search library directly for the target, without
    # cargo build scripts or a host executable.
    with archive("memchr.crate", "cf8baf1c55e62ffcace7a9f06f4bd9cd3f0c4beb022d3b367256b91b87513d98") as ar:
        for entry in ar:
            if entry.isfile() and entry.name.startswith("memchr-2.8.3/"):
                (out / entry.name).parent.mkdir(parents=True, exist_ok=True)
                write(entry.name, ar.extractfile(entry).read())
    search = out / "libmemchr.rlib"
    subprocess.run(["rustc", "--edition=2021", "--target=aarch64-unknown-none",
                    "--crate-name=memchr", "--crate-type=rlib", "-Cpanic=abort",
                    "-Copt-level=3", "-Adeprecated", "-Adead-code",
                    out / "memchr-2.8.3/src/lib.rs", "-o", search], check=True)
    sources = []
    for unit in (("frames",) if oxide else ("frames", "json_scan", "utf8")):
        asm = out / f"{unit}.s"
        crate = ["--crate-type=lib", f"--emit=asm={asm}"]
        if unit == "utf8":
            # Request final linkage too so LTO includes core::str::Utf8Chunks
            # in this assembly unit. The kernel only consumes the assembly.
            crate = ["--crate-type=staticlib", "-Clto=fat", "-Ccodegen-units=1",
                     "--extern", f"memchr={search}",
                     f"--emit=asm={asm},link={out / 'utf8.a'}"]
        subprocess.run(["rustc", "--edition=2021", "--target=aarch64-unknown-none",
                        "--out-dir", out, *crate, "-Cpanic=abort", "-Copt-level=s", "-Dwarnings",
                        f"lib/node/{unit}.rs"], check=True)
        # GCC depfiles omit assembler .include inputs. Change the wrapper
        # whenever rustc changed the assembly, even on incremental builds.
        digest = hashlib.sha256(asm.read_bytes()).hexdigest()
        sources.append(write(f"{unit}_rust.S", f'/* {digest} */\n.include "{asm}"\n'.encode()))
    # The streaming codec needs neither gzFile nor a host filesystem.
    units = {"adler32.c", "crc32.c", "deflate.c", "trees.c", "zutil.c",
             "inflate.c", "inftrees.c", "inffast.c"}
    (out / "zlib").mkdir(exist_ok=True)
    with archive("zlib.tar.gz", "02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584") as ar:
        for item in ar:
            p = Path(item.name)
            if str(p.parent) != "zlib-1.4":
                continue
            if p.name in units or p.suffix == ".h" or p.name == "LICENSE":
                write("zlib/" + p.name, ar.extractfile(item).read())
            if p.name in units:
                wrapper = '#include "codec_config.h"\n#include "zlib/' + p.name + '"\n'
                sources.append(write("node_z_" + p.name, wrapper.encode()))
    write("codec_config.h", b"""#include <string.h>
#define Z_SOLO
#define Z_U4 unsigned
#define Z_U8 unsigned long
#define HAVE_MEMCPY
""")

    if oxide:
        # Oxide links the same no_std search through cargo rustc, without QuickJS.
        print(json.dumps({"sources": sources, "include": [str(out)]}))
        sys.exit(0)
else:
    sources = []
with archive("q.crate", "cee271d0eeba64f0915b846cb7ae02e16faf3dfdffdca91731101d9d30fe3423") as ar:
    for item in ar:
        p = Path(item.name)
        if str(p.parent) != "rquickjs-sys-0.14.0/quickjs":
            continue
        if node and p.name == "quickjs.c":
            # Use the engine's own object brands for util.types, including
            # combined builds where TypeScript supplies the engine object.
            engine = ar.extractfile(item).read()
            start = engine.rindex(b"enum {", 0, engine.index(b"JS_CLASS_OBJECT = 1"))
            stop = engine.index(b"};", engine.index(b"JS_CLASS_INIT_COUNT", start)) + 2
            write("node_classes.h", engine[start:stop] + b"\n")
        if p.name in ("quickjs.c", "libregexp.c", "libunicode.c", "dtoa.c"):
            # Both hosts need headers. Link just one copy of the engine.
            if node and "-DCZ_TYPESCRIPT" in flags:
                continue
            sources.append(str(out / p.name))
        elif p.suffix != ".h" and p.name != "LICENSE":
            continue
        data = ar.extractfile(item).read()
        if p.name == "quickjs.h" and "-DCZ_NODE" in flags:
            unused = b"#define JS_EVAL_FLAG_UNUSED   (1 << 4) /* unused */"
            assert data.count(unused) == 1
            data = data.replace(unused, b"#define JS_EVAL_FLAG_OMIT_SOURCE (1 << 4)")
            end = b"} JSMemoryUsage;"
            assert data.count(end) == 1
            data = data.replace(end, b"    int64_t array_bytes, owned_array_bytes;\n" + end)
        if p.name == "cutils.h":
            if "-DCZ_NODE" in flags:
                # WTF-8 accepts surrogate code points, UTF-8 does not.
                check = b"if (p_next == p)\n                    kind |= UTF8_HAS_ERRORS;"
                assert data.count(check) == 1
                data = data.replace(check, check.replace(b"p_next == p", b"p_next == p || (c >> 11) == 0x1b"))
            # Select the threadless implementation, preserving native stack checks.
            data = data.replace(b"defined(EMSCRIPTEN)", b"defined(__CARDPUTER_OS__)")
            a = data.index(b"{", data.index(b"static inline size_t js__malloc_usable_size"))
            b = data.index(b"\n}", a)
            data = b"#include <cz/mem.h>\n" + data[:a] + b"{ return cz_malloc_usable_size((void *)ptr);" + data[b:]
            data = data.replace(b"defined(__linux__)", b"0")
        if p.name == "quickjs.c":
            if "-DCZ_FRAME_STATS" in flags and "-DCZ_NODE" in flags:
                # Count arena requests too, not just TLSF backing blocks.
                hooks = [
                    (b"struct JSRuntime {", b"    size_t frame_stats[4];"),
                    (b"    ptr = js_arena_malloc(rt, size);", b"    if (ptr) { rt->frame_stats[0]++; rt->frame_stats[1] += size; }"),
                    (b"ptr = js_arena_calloc(rt, count, size);", b"    if (ptr) { rt->frame_stats[0]++; rt->frame_stats[1] += count * size; }"),
                    (b"ptr = js_arena_realloc(rt, ptr, size);", b"    if (ptr) { rt->frame_stats[2]++; rt->frame_stats[1] += size; }"),
                    (b"void JS_RunGC(JSRuntime *rt)\n{", b"    rt->frame_stats[3]++;"),
                ]
                for anchor, extra in hooks:
                    assert data.count(anchor) == 1, anchor
                    data = data.replace(anchor, anchor + b"\n" + extra)
                data += b"\nvoid cz_frame_stats(JSRuntime *rt, size_t *out) { memcpy(out, rt->frame_stats, sizeof(rt->frame_stats)); }\n"
            if "-DCZ_NODE" in flags:
                data = iterator_slots(async_frames(data))
            # Mark intentional switch fallthroughs in the pinned source for GCC.
            for line in (b"c = (uint32_t)p[i+2];", b"b = (uint32_t)p[i+1];",
                         b"// fallthru\n    }\n    default:\n        return false;",
                         b"if (JS_IsFunction(ctx, val))\n            break;\n    case JS_TAG_STRING:"):
                assert data.count(line) == 1
                end = line.find(b"\n    default:")
                if end < 0:
                    end = line.find(b"\n    case ")
                if end < 0:
                    end = len(line)
                data = data.replace(line, line[:end] + b" /* fall through */" + line[end:])
            data = data.replace(b"#define CONFIG_ATOMICS\n", b"")
            token = b"static __exception int next_token(JSParseState *s)\n{"
            assert data.count(token) == 1
            data = data.replace(token, token + b"\n    if (js_poll_interrupts(s->ctx)) return -1;")
            if "-DCZ_NODE" in flags:
                # Node's getOwnNonIndexProperties must not allocate one atom
                # per byte. Suppress synthetic fast indices in both passes.
                fast = b"if (p->fast_array) {\n            if (flags & JS_GPN_STRING_MASK) {"
                assert data.count(fast) == 2
                data = data.replace(fast, fast.replace(b"if (flags & JS_GPN_STRING_MASK)",
                                    b"if ((flags & JS_GPN_STRING_MASK) && !(flags & (1 << 6)))"))
                data = library_source_hooks(decode_hooks(json_hooks(data)))
                # Count backing stores in the existing heap walk, never views.
                line = b"s->memory_used_size += abuf->byte_length;"
                assert data.count(line) == 1
                data = data.replace(line, line + b"""
                        s->array_bytes += abuf->byte_length;
                        if (abuf->realloc_func == js_array_buffer_realloc)
                            s->owned_array_bytes += abuf->byte_length;""")
                # Borrow the engine's Latin-1 or UTF-16 string directly while
                # the caller pins both arguments. No JS calls during the copy.
                data += b"""
extern void cz_yield(void);
// QuickJS js_new_string8_len / js_new_string16_len, with cooperative
// copies. Input may start on an odd byte. AArch64 runs little endian.
JSValue cz_node_byte_string(JSContext *ctx, const uint8_t *src, size_t size, int mode)
{
    const bool utf16 = mode == 2;
    const size_t len = utf16 ? size / 2 : size;
    if (!len) return js_empty_string(ctx->rt);
    if (len > JS_STRING_LEN_MAX)
        return JS_ThrowRangeError(ctx, "invalid string length");
    bool wide = false;
    if (utf16) {
        // Match QuickJS's substring compaction for Latin-1 code units.
        for (size_t i = 0; i < len && !wide;) {
            size_t end = i + 16384;
            if (end > len) end = len;
            uint8_t high = 0;
            for (; i < end; i++) high |= src[i*2 + 1];
            wide = high != 0;
            if (i < len) cz_yield();
        }
    }
    JSString *str = js_alloc_string(ctx, (int)len, wide);
    if (!str) return JS_EXCEPTION;
    for (size_t i = 0; i < len;) {
        size_t end = i + (utf16 ? 16384 : 32768);
        if (end > len) end = len;
        if (wide) {
            memcpy(str16(str) + i, src + 2*i, (end-i)*2);
        } else if (utf16) {
            for (size_t j = i; j < end; ++j) str8(str)[j] = src[2*j];
        } else if (mode == 1) {
            for (size_t j = i; j < end; ++j) str8(str)[j] = src[j] & 127;
        } else {
            memcpy(str8(str) + i, src + i, end-i);
        }
        i = end;
        if (i < len) cz_yield();
    }
    if (!wide) str8(str)[len] = 0;
    return JS_MKPTR(JS_TAG_STRING, str);
}
size_t cz_node_utf8_length(JSValueConst input, const uint8_t **ascii)
{
    JSString *s = JS_VALUE_GET_STRING(input);
    size_t n = 0;
    if (!s->is_wide_char) {
        // Same high-bit count as JS_ToCStringLen2, in cooperative chunks.
        const uint8_t *src = str8(s);
        n = s->len;
        for (size_t i = 0; i < s->len;) {
            size_t end = i + 32768;
            if (end > s->len) end = s->len;
            for (; i < end; i++) n += src[i] >> 7;
            if (i < s->len) cz_yield();
        }
        if (n == s->len) *ascii = src;
    } else {
        int i = 0;
        while (i < s->len) {
            int end = i + 32768;
            if (end > s->len) end = s->len;
            while (i < end) n += utf8_encode_len(string_getc(s, &i));
            if (i < s->len) cz_yield();
        }
    }
    return n;
}
size_t cz_node_write_text(JSValueConst input, uint8_t *dst, size_t capacity,
                          int mode, const signed char *symbols, int *read, bool partial)
{
    JSString *s = JS_VALUE_GET_STRING(input);
    size_t n = 0;
    int i = 0, next_yield = 32768;
    unsigned acc = 0, bits = 0;
    while (i < s->len && n < capacity) {
        if (i >= next_yield) {
            cz_yield();
            next_yield = i + 32768;
        }
        if (mode == 0) { // UTF-8
            int next = i;
            unsigned c = string_getc(s, &next);
            if (c < 128) {
                dst[n++] = c;
            } else {
                if (is_surrogate(c)) c = 0xfffd;
                if (capacity - n >= UTF8_CHAR_LEN_MAX) {
                    n += utf8_encode(dst + n, c);
                } else {
                    uint8_t tmp[UTF8_CHAR_LEN_MAX];
                    size_t k = utf8_encode(tmp, c);
                    if (capacity - n < k) {
                        if (!partial) break;
                        k = capacity - n;
                    }
                    memcpy(dst + n, tmp, k);
                    n += k;
                }
            }
            i = next;
        } else if (mode == 1) { // ASCII / Latin-1
            dst[n++] = string_get(s, i++);
        } else if (mode == 2) { // UTF-16LE
            if (capacity - n < 2 && !partial) break;
            unsigned c = string_get(s, i++);
            dst[n++] = c;
            if (n < capacity) dst[n++] = c >> 8;
        } else if (mode == 3) { // hex
            if (i + 1 >= s->len) break;
            int a = from_hex(string_get(s, i) & 255);
            int b = from_hex(string_get(s, i + 1) & 255);
            if ((a | b) < 0) break;
            dst[n++] = (a << 4) | b;
            i += 2;
        } else { // Buffer's permissive Base64 and Base64URL alphabet
            unsigned c = string_get(s, i++) & 255;
            if (c == '=') break;
            if (symbols[c] < 0) continue;
            acc = (acc << 6) | symbols[c];
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                dst[n++] = acc >> bits;
            }
        }
    }
    *read = i;
    return n;
}
"""
        write(p.name, data)

print(json.dumps({"sources": sources, "include": [str(out)]}))
