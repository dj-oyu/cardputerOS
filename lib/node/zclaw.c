#ifdef CZ_ZCLAW
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/proc.h>
#include "quickjs.h"

extern bool oxide_step(const char *, size_t, int, int *);
void *take(size_t n) { return cz_malloc(n); }
void give(void *p) { cz_free(p); }
void report(const char *s) { cz_printk("oxide %s\n", s); }
void panic_report(void) { cz_printk("oxide panic\n"); }
void publish_code(const void *p, size_t size) {
    cz_dcache_clean(p, size);
    __asm__ volatile("ic iallu\n dsb sy\n isb" ::: "memory");
}
int native_poll(void) {
    if (cz_should_yield() && !cz_proc_stopping()) cz_yield();
    return cz_proc_stopping();
}

// Oxide has process-global compiler state. Never retain it across JS calls.
static JSValue step(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args) {
    static bool busy;
    (void)self;
    int x, result;
    if (argc != 2 || !JS_IsString(args[0]) || !JS_IsNumber(args[1]))
        return JS_ThrowTypeError(ctx, "oxideStep(program, state)");
    if (JS_ToInt32(ctx, &x, args[1])) return JS_EXCEPTION;
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, args[0]);
    if (!s) return JS_EXCEPTION;
    bool ok = false;
    if (n <= 192 && !__atomic_test_and_set(&busy, __ATOMIC_ACQUIRE)) {
        ok = oxide_step(s, n, x, &result);
        __atomic_clear(&busy, __ATOMIC_RELEASE);
    }
    JS_FreeCString(ctx, s);
    if (!ok) return JS_ThrowInternalError(ctx, "invalid or unavailable Oxide action");
    return JS_NewInt32(ctx, result);
}

void zclaw_bind(JSContext *ctx) {
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "oxideStep", JS_NewCFunction(ctx, step, "oxideStep", 2));
    JS_FreeValue(ctx, g);
}
#endif
