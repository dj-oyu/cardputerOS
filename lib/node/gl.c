/* globalThis.tglRun() and tglApi(): scripts and agents build TinyGL sketches. */
#ifdef CZ_NODE
#include "quickjs.h"
#include <cz/mem.h>
#include <cz/tgl.h>
#include <string.h>

#define REPORT_CAP 8192u

static int (*stopping)(void *);

/* tglRun(source, {frames = 30, shot}) -> the object that `tgl run` prints */
static JSValue run(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    int32_t frames = 30;
    const char *shot = NULL;
    size_t len;
    if (JS_IsObject(argv[1])) {
        JSValue v = JS_GetPropertyStr(ctx, argv[1], "frames");
        const int bad = JS_IsException(v) || (!JS_IsUndefined(v) && JS_ToInt32(ctx, &frames, v));
        JS_FreeValue(ctx, v);
        if (bad) return JS_EXCEPTION;
        v = JS_GetPropertyStr(ctx, argv[1], "shot");
        if (JS_IsException(v)) return v;
        if (!JS_IsUndefined(v) && !(shot = JS_ToCString(ctx, v))) { JS_FreeValue(ctx, v); return JS_EXCEPTION; }
        JS_FreeValue(ctx, v);
    }
    JSValue result = JS_EXCEPTION;
    const char *src = JS_ToCStringLen(ctx, &len, argv[0]);
    char *out = src ? js_malloc(ctx, REPORT_CAP) : NULL;
    if (out) {
        tgl_report(src, len, CZ_CLAMP(frames, 0, 600), shot, stopping, JS_GetContextOpaque(ctx), out, REPORT_CAP);
        result = JS_ParseJSON(ctx, out, strlen(out), "<tglRun>");
        js_free(ctx, out);
    }
    if (src) JS_FreeCString(ctx, src);
    if (shot) JS_FreeCString(ctx, shot);
    return result;
}

/* tglApi() -> ["void glBegin(int mode)", ..., "GL_TRIANGLES", ...] */
static JSValue api(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    JSValue list = JS_NewArray(ctx);
    if (JS_IsException(list)) return list;
    const tgl_api_t *a;
    for (int i = 0; (a = tgl_api(i)); i++)
        if (JS_SetPropertyUint32(ctx, list, (uint32_t)i, JS_NewString(ctx, a->decl)) < 0) {
            JS_FreeValue(ctx, list);
            return JS_EXCEPTION;
        }
    return list;
}

/* stop(context opaque): the VM's own interrupt check */
void node_gl_init(JSContext *ctx, int (*stop)(void *))
{
    stopping = stop;
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "tglRun", JS_NewCFunction(ctx, run, "tglRun", 2));
    JS_SetPropertyStr(ctx, global, "tglApi", JS_NewCFunction(ctx, api, "tglApi", 0));
    JS_FreeValue(ctx, global);
}
#endif
