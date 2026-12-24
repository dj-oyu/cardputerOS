/* The C library of a sketch: maths, memory, strings, printf, time. */
#include "natives.h"
#include <cz/kernel.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- maths ---------------------------------------------------------------------- */
#define M1(n) N(n##f) { ret->f = n##f(F(0)); } N(n) { ret->f = n##f(F(0)); }
#define M2(n) N(n##f) { ret->f = n##f(F(0), F(1)); } N(n) { ret->f = n##f(F(0), F(1)); }
M1(sin) M1(cos) M1(tan) M1(asin) M1(acos) M1(atan) M1(sinh) M1(cosh) M1(tanh) M1(exp) M1(exp2) M1(log) M1(log2) M1(log10)
M1(cbrt) M1(round) M1(trunc) M1(sqrt) M1(fabs) M1(floor) M1(ceil)
M2(atan2) M2(pow) M2(fmod) M2(fmin) M2(fmax) M2(hypot) M2(copysign) M2(fdim)
N(isnan) { ret->i = __builtin_isnan(F(0)); }
N(isinf) { ret->i = __builtin_isinf(F(0)) != 0; }
N(isfinite) { ret->i = __builtin_isfinite(F(0)) != 0; }
static i32 to_int(float f) { return f != f ? 0 : f <= -2147483648.f ? INT32_MIN : f >= 2147483648.f ? INT32_MAX : (i32)f; }
N(lroundf) { ret->i = to_int(roundf(F(0))); }
N(abs) { ret->u = I(0) < 0 ? 0u - a[0].u : a[0].u; }
N(labs) { tgl_n_abs(vm, a, ret, nargs, floats); }
static u32 next_random(tgl_run_t *r)
{
    u32 x = r->seed;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    r->seed = x;
    return x >> 1;
}
N(rand) { ret->u = next_random(RUN); }
N(random) { ret->u = next_random(RUN); }
N(drand48) { ret->f = (float)(next_random(RUN) >> 7) / 16777216.f; }
N(srand) { RUN->seed = a[0].u * 2654435761u ^ 0x9e3779b9u; if (!RUN->seed) RUN->seed = 1; }
N(srandom) { tgl_n_srand(vm, a, ret, nargs, floats); }
N(srand48) { tgl_n_srand(vm, a, ret, nargs, floats); }

/* ---- memory ----------------------------------------------------------------------- */
N(memset) { void *d = tgl_mem(vm, a[0].u, a[2].u); if (d) memset(d, I(1), a[2].u); ret->u = a[0].u; }
N(memmove)
{
    void *d = tgl_mem(vm, a[0].u, a[2].u);
    const void *s = d ? tgl_mem(vm, a[1].u, a[2].u) : NULL;
    if (s) memmove(d, s, a[2].u);
    ret->u = a[0].u;
}
N(memcpy) { tgl_n_memmove(vm, a, ret, nargs, floats); }
N(memcmp)
{
    const void *p = tgl_mem(vm, a[0].u, a[2].u), *q = p ? tgl_mem(vm, a[1].u, a[2].u) : NULL;
    if (q) ret->i = memcmp(p, q, a[2].u);
}

/* malloc(): blocks one after another, each behind a header of 16 bytes.  The
 * sketch can write over a header, so nothing in it is trusted. */
typedef struct { u32 size, used, magic, pad; } block_t;
#define MAGIC 0x7A6C6F63u
static block_t *block(tgl_vm_t *vm, u32 at)
{
    const u32 end = vm->p->heap + vm->p->nheap;
    block_t *b = (block_t *)(void *)(vm->mem + at);
    if (!b->magic && at == vm->p->heap) *b = (block_t){ vm->p->nheap - 16, 0, MAGIC, 0 };     /* the first call */
    if (b->magic == MAGIC && !(b->size & 15) && b->size <= end - at - 16) return b;
    tgl_trap(vm, "the memory of malloc() is damaged: something wrote past the end of a block");
    return NULL;
}
static u32 take(tgl_vm_t *vm, u32 bytes)
{
    const u32 end = vm->p->heap + vm->p->nheap;
    if (bytes > vm->p->nheap) return 0;
    bytes = (CZ_MAX(bytes, 1u) + 15u) & ~15u;
    for (u32 at = vm->p->heap; at < end;) {
        block_t *b = block(vm, at);
        if (!b) return 0;
        if (!b->used) {                 /* join the free blocks behind it     */
            for (u32 next; (next = at + 16 + b->size) < end;) {
                const block_t *n = block(vm, next);
                if (!n) return 0;
                if (n->used) break;
                b->size += 16 + n->size;
            }
            if (b->size >= bytes) {
                if (b->size >= bytes + 32) {
                    *(block_t *)(void *)(vm->mem + at + 16 + bytes) = (block_t){ b->size - bytes - 16, 0, MAGIC, 0 };
                    b->size = bytes;
                }
                b->used = 1;
                return at + 16;
            }
        }
        at += 16 + b->size;
    }
    return 0;
}
static block_t *owned(tgl_vm_t *vm, u32 p)
{
    const u32 heap = vm->p->heap;
    block_t *b = NULL;
    if (vm->p->nheap && p >= heap + 16 && p < heap + vm->p->nheap && !(p & 15)) b = block(vm, p - 16);
    if (b && b->used) return b;
    tgl_trap(vm, "this pointer did not come from malloc(), or it was freed before");
    return NULL;
}
N(malloc) { ret->u = take(vm, a[0].u); }
N(calloc)
{
    const u64 n = (u64)a[0].u * a[1].u;
    ret->u = n > vm->p->nheap ? 0 : take(vm, (u32)n);
    if (ret->u) memset(vm->mem + ret->u, 0, (size_t)n);
}
N(free) { if (a[0].u) { block_t *b = owned(vm, a[0].u); if (b) b->used = 0; } }
N(realloc)
{
    if (!a[0].u) { ret->u = take(vm, a[1].u); return; }
    block_t *b = owned(vm, a[0].u);
    if (!b) return;
    const u32 old = b->size;
    if (a[1].u <= old) { ret->u = a[0].u; return; }
    ret->u = take(vm, a[1].u);
    if (!ret->u) return;
    memcpy(vm->mem + ret->u, vm->mem + a[0].u, old);
    b->used = 0;
}

/* ---- strings ------------------------------------------------------------------------ */
const char *tgl_text(tgl_vm_t *vm, u32 addr)
{
    const char *s = tgl_mem(vm, addr, 1);
    if (s && !memchr(s, 0, vm->size - addr)) { tgl_trap(vm, "the string has no end"); return NULL; }
    return s;
}
u32 tgl_heap_text(tgl_vm_t *vm, const char *s)
{
    const u32 n = (u32)strlen(s) + 1, at = vm->p->nheap ? take(vm, n) : 0;
    if (at) memcpy(vm->mem + at, s, n);
    return at;
}
N(strlen) { const char *s = tgl_text(vm, a[0].u); if (s) ret->u = (u32)strlen(s); }
static void append(tgl_vm_t *vm, u32 to, u32 skip, u32 from, u32 most)
{
    const char *s = tgl_text(vm, from);
    if (!s) return;
    const u32 n = (u32)strnlen(s, most);
    char *d = tgl_mem(vm, to + skip, n + 1);
    if (d) { memmove(d, s, n); d[n] = 0; }
}
N(strcpy) { append(vm, a[0].u, 0, a[1].u, ~0u); ret->u = a[0].u; }
N(strcat) { const char *s = tgl_text(vm, a[0].u); if (s) append(vm, a[0].u, (u32)strlen(s), a[1].u, ~0u); ret->u = a[0].u; }
N(strncpy)
{
    const char *s = tgl_text(vm, a[1].u);
    char *d = s ? tgl_mem(vm, a[0].u, a[2].u) : NULL;
    if (d) { const u32 n = (u32)strnlen(s, a[2].u); memmove(d, s, n); memset(d + n, 0, a[2].u - n); }
    ret->u = a[0].u;
}
N(strcmp) { const char *s = tgl_text(vm, a[0].u), *t = s ? tgl_text(vm, a[1].u) : NULL; if (t) ret->i = strcmp(s, t); }
N(strncmp) { const char *s = tgl_text(vm, a[0].u), *t = s ? tgl_text(vm, a[1].u) : NULL; if (t) ret->i = strncmp(s, t, a[2].u); }
static void found(tgl_cell_t *ret, u32 at, const char *s, const char *p) { ret->u = p ? at + (u32)(p - s) : 0; }
N(strchr) { const char *s = tgl_text(vm, a[0].u); if (s) found(ret, a[0].u, s, strchr(s, I(1))); }
N(strrchr) { const char *s = tgl_text(vm, a[0].u); if (s) found(ret, a[0].u, s, strrchr(s, I(1))); }
N(strstr) { const char *s = tgl_text(vm, a[0].u), *t = s ? tgl_text(vm, a[1].u) : NULL; if (t) found(ret, a[0].u, s, strstr(s, t)); }
N(strdup) { const char *s = tgl_text(vm, a[0].u); if (s) ret->u = tgl_heap_text(vm, s); }
N(atoi) { const char *s = tgl_text(vm, a[0].u); if (s) ret->i = (i32)strtol(s, NULL, 10); }
N(atof) { const char *s = tgl_text(vm, a[0].u); if (s) ret->f = strtof(s, NULL); }
#define CTYPE(n) N(n) { ret->i = a[0].u < 128 && n(I(0)); }
CTYPE(isdigit) CTYPE(isalpha) CTYPE(isalnum) CTYPE(isspace) CTYPE(isupper) CTYPE(islower)
N(toupper) { ret->i = a[0].u < 128 ? toupper(I(0)) : I(0); }
N(tolower) { ret->i = a[0].u < 128 ? tolower(I(0)) : I(0); }

/* ---- printf ------------------------------------------------------------------------- */
typedef struct { tgl_run_t *run; char *to; u32 cap, n; } sink_t;    /* to NULL: the console */
static void out(sink_t *k, const char *s, size_t n)
{
    if (!k->to) { if (k->run->host.print && n) k->run->host.print(k->run->host.user, s, n); }
    else for (size_t i = 0; i < n; i++) if (k->n + i < k->cap) k->to[k->n + i] = s[i];
    k->n += (u32)n;
}
/* a[at] is the format, the values follow. */
static void format(tgl_vm_t *vm, sink_t *o, const tgl_cell_t *a, u32 at, u32 nargs, u32 floats)
{
    const char *f = tgl_text(vm, a[at].u);
    u32 k = at + 1;
    while (f && *f) {
        const char *p = strchr(f, '%');
        if (!p) { out(o, f, strlen(f)); return; }
        out(o, f, (size_t)(p - f));
        const char *q = p + 1;
        if (*q == '%') { out(o, "%", 1); f = q + 1; continue; }
        /* flags, width and precision: at most 2 digits each */
        q += strspn(q, "-+ 0#");
        int digits = 0;
        while (*q >= '0' && *q <= '9') { q++; digits++; }
        bool ok = digits <= 2;
        if (*q == '.') { digits = 0; q++; while (*q >= '0' && *q <= '9') { q++; digits++; } ok = ok && digits <= 2; }
        const size_t head = (size_t)(q - p);
        while (*q == 'l' || *q == 'h' || *q == 'z') q++;
        char spec[16], buf[176];
        if (!ok || head > 12 || !*q || !strchr("dixXucsfgeFGE", *q)) { tgl_trap(vm, "printf: unsupported format"); return; }
        if (k >= nargs) { tgl_trap(vm, "printf: more formats than arguments"); return; }
        memcpy(spec, p, head);
        spec[head] = *q;
        spec[head + 1] = 0;
        const bool real = floats >> k & 1;
        const tgl_cell_t v = a[k++];
        int n = 0;
        if (*q == 's') {
            const char *s = real ? NULL : tgl_text(vm, v.u);
            if (!s) { tgl_trap(vm, "printf: %%s needs a string"); return; }
            if (head == 1) { out(o, s, strlen(s)); f = q + 1; continue; }
            n = snprintf(buf, sizeof(buf), spec, s);
        } else if (strchr("fgeFGE", *q)) n = snprintf(buf, sizeof(buf), spec, (double)(real ? v.f : (float)v.i));
        else n = snprintf(buf, sizeof(buf), spec, real ? to_int(v.f) : v.i);
        out(o, buf, n < 0 ? 0 : CZ_MIN((size_t)n, sizeof(buf) - 1));
        f = q + 1;
    }
}
N(printf) { sink_t o = { RUN, NULL, 0, 0 }; format(vm, &o, a, 0, nargs, floats); ret->u = o.n; }
N(fprintf) { sink_t o = { RUN, NULL, 0, 0 }; format(vm, &o, a, 1, nargs, floats); ret->u = o.n; }
N(snprintf)
{
    char *to = a[1].u ? tgl_mem(vm, a[0].u, a[1].u) : NULL, none;
    if (a[1].u && !to) return;
    sink_t o = { RUN, to ? to : &none, a[1].u ? a[1].u - 1 : 0, 0 };
    format(vm, &o, a, 2, nargs, floats);
    if (to) to[CZ_MIN(o.n, o.cap)] = 0;
    ret->u = o.n;
}
N(sprintf)
{
    char *to = tgl_mem(vm, a[0].u, 1);
    if (!to) return;
    sink_t o = { RUN, to, vm->size - a[0].u - 1, 0 };
    format(vm, &o, a, 1, nargs, floats);
    to[CZ_MIN(o.n, o.cap)] = 0;
    ret->u = o.n;
}
N(puts) { sink_t o = { RUN, NULL, 0, 0 }; const char *s = tgl_text(vm, a[0].u); if (s) { out(&o, s, strlen(s)); out(&o, "\n", 1); } }
N(putchar) { sink_t o = { RUN, NULL, 0, 0 }; const char c = (char)I(0); out(&o, &c, 1); ret->i = I(0); }
N(fflush) { }

/* ---- time and the end ------------------------------------------------------------------ */
N(time)
{
    ret->i = (i32)time(NULL);
    if (!a[0].u) return;
    void *p = tgl_mem(vm, a[0].u, 4);
    if (p) memcpy(p, &ret->i, 4);
}
N(clock) { ret->u = (u32)(cz_time_us() - RUN->opened); }
N(exit) { tgl_exit(vm); }
N(abort) { tgl_trap(vm, "the sketch called abort()"); }
N(assert) { if (!I(0)) tgl_trap(vm, "assertion failed"); }
N(__badcall) { tgl_trap(vm, I(0) ? "a call through a pointer that is no function of this type" : "a call through a null function pointer"); }
