/* `tgltest parts`: what each thing a sketch does costs, as gcc's code, machine
 * code (jit.c) and in the VM.  Only with -D CZ_SELFTEST_TGL.
 *
 * A part is one piece of source: the preprocessor makes both a C function and
 * the text of a sketch of it. */
#ifdef CZ_SELFTEST_TGL
#pragma GCC diagnostic ignored "-Wunused-function"
#include "run_priv.h"
#include "selftest_count.h"
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#undef sqrtf                            /* our math.h makes it a builtin; the sketch needs the name */

#define RD(r)    ({ u64 v_; __asm__ volatile("mrs %0, " #r : "=r"(v_) :: "memory"); v_; })
#define WR(r, x) __asm__ volatile("msr " #r ", %0" :: "r"((u64)(x)) : "memory")
#define ISB()    __asm__ volatile("isb" ::: "memory")

/* Cortex-A53 TRM, table of performance monitor events */
static const u8 events[2][TGL_EVENTS] = {
    { 0x08, 0x03, 0x17, 0x01, 0x10, 0xC7 },
    { 0xE1, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8 },
};
static bool counting;
static u64 from_ticks, from_cycles;

bool tgl_count_open(void)
{
    counting = ((RD(id_aa64dfr0_el1) >> 8) & 15u) - 1u < 14u && ((RD(pmcr_el0) >> 11) & 31u) >= TGL_EVENTS && !RD(pmcntenset_el0);
    if (counting) {
        WR(pmcr_el0, 1u | 1u << 6);     /* on, 64-bit cycles */
        WR(pmccfiltr_el0, 0);
    }
    return counting;
}

void tgl_count_close(void)
{
    if (counting) { WR(pmcntenclr_el0, ~0u); WR(pmovsclr_el0, ~0u); WR(pmcr_el0, 0); }
    counting = false;
}

void tgl_count_begin(int set)
{
    if (counting) {
        WR(pmcntenclr_el0, ~0u);
        WR(pmevtyper0_el0, events[set][0]); WR(pmevtyper1_el0, events[set][1]); WR(pmevtyper2_el0, events[set][2]);
        WR(pmevtyper3_el0, events[set][3]); WR(pmevtyper4_el0, events[set][4]); WR(pmevtyper5_el0, events[set][5]);
        WR(pmcr_el0, 1u | 1u << 1 | 1u << 6);       /* events to zero */
        ISB();
        WR(pmcntenset_el0, 1u << 31 | 0x3fu);
        ISB();
        from_cycles = RD(pmccntr_el0);
    }
    ISB();
    from_ticks = RD(cntpct_el0);
}

void tgl_count_end(tgl_count_t *c)
{
    ISB();
    const u64 cycles = counting ? RD(pmccntr_el0) : 0, ticks = RD(cntpct_el0);
    if (counting) {
        WR(pmcntenclr_el0, ~0u);
        ISB();
        c->cycles += cycles - from_cycles;
        c->ev[0] += (u32)RD(pmevcntr0_el0); c->ev[1] += (u32)RD(pmevcntr1_el0); c->ev[2] += (u32)RD(pmevcntr2_el0);
        c->ev[3] += (u32)RD(pmevcntr3_el0); c->ev[4] += (u32)RD(pmevcntr4_el0); c->ev[5] += (u32)RD(pmevcntr5_el0);
    }
    c->ns += (ticks - from_ticks) * 1000000000u / RD(cntfrq_el0);
}

void tgl_count_head(cz_tty_t *tty, const char *what)
{
    cz_tty_printf(tty, "%-26s|%33s|%-45s|%s\n%-26s|%11s%11s%11s|%9s%9s%9s%9s%9s|%9s%9s%9s%9s%9s%9s\n", "", "", " misses, and stores that found the buffer full",
                  " cycles the pipeline waits for", what, "ns", "cycles", "instr", "L1D", "L2", "L1I", "branch", "stbuf",
                  "fetch", "int", "address", "fp", "load", "store");
}

void tgl_count_line(cz_tty_t *tty, const char *name, const char *who, const tgl_count_t s[2], u32 n)
{
    const u64 big[3] = { s[0].ns, s[0].cycles, s[0].ev[0] };
    cz_tty_printf(tty, "%-18s %-7s|", name, who);
    for (int i = 0; i < 3; i++) { const u32 v = (u32)(big[i] * 100u / n); cz_tty_printf(tty, "%8u.%02u", v / 100u, v % 100u); }
    for (int set = 0; set < 2; set++) {
        cz_tty_printf(tty, "|");
        for (int i = !set; i < TGL_EVENTS; i++) { const u32 v = (u32)((u64)s[set].ev[i] * 100u / n); cz_tty_printf(tty, "%6u.%02u", v / 100u, v % 100u); }
    }
    cz_tty_printf(tty, "\n");
}

/* ------------------------------------------------------------------ parts */

enum { TURNS = 1000, RUNS = 8 };
float result;                           /* also the first variable of each sketch */

/* PART(id, name, globals, what one of the 1000 turns does...) */
#define PARTS(PART) \
    PART(loop, "empty loop", int n1 = 7;, n1 += i;, result = n1;) \
    PART(ints, "int arithmetic", int n2 = 7;, n2 = (n2 ^ i) * 5 + (n2 >> 3); n2 &= 0xffff;, result = n2;) \
    PART(floats, "float arithmetic", float f3 = 1.5f; float g3 = 0.25f;, f3 = f3 * 0.99f + g3; g3 = g3 * 0.5f - f3 * 0.125f;, result = f3 + g3;) \
    PART(divide, "float division", float f4 = 3;, f4 = 7.5f / (f4 + 1);, result = f4;) \
    PART(branch, "random branch", unsigned x5 = 1; int n5;, x5 = x5 * 1664525u + 1013904223u; if (x5 & 0x100000u) n5 += i; else n5 ^= 3;, result = n5 & 0xffff;) \
    PART(read1, "array read", float a6[64];, a6[5] = 2; result += a6[i & 63];, result += 1;) \
    PART(write2, "2D array write", float a7[32][32];, a7[i >> 5][i & 31] = i;, result = a7[3][4];) \
    PART(pointer, "pointer read/write", float a8[64]; float *p8;, p8 = a8 + (i & 63); *p8 = *p8 + 1;, result = a8[9];) \
    PART(call, "call of a function", float f9; float half9(float x) { return x * 0.5f + 1; }, f9 = half9(f9);, result = f9;) \
    PART(root, "sqrtf", float f10 = 2;, f10 = sqrtf(f10 + 1);, result = f10;) \
    PART(sine, "sinf", float f11;, f11 += sinf(i * 0.01f);, result = f11;) \
    PART(vertex, "glVertex3f", int n12;, if (!i) glBegin(GL_TRIANGLES); glVertex3f(i * 0.01f, 0.5f, 1);, glEnd(); result = 1;) \
    PART(vertex3, "+ normal, color", int n13;, if (!i) glBegin(GL_TRIANGLES); glNormal3f(0, 1, 0); glColor3f(i * 0.001f, 0.5f, 1); glVertex3f(i * 0.01f, 0.5f, 1);, glEnd(); result = 1;) \
    PART(matrix, "push rotate pop", int n14;, glPushMatrix(); glRotatef(i, 0, 1, 0); glPopMatrix();, result = 1;) \
    PART(single, "one triangle", int n15;, glColor3f(i * 0.001f, 0.5f, 1); glBegin(GL_TRIANGLES); glVertex3f(i * 0.01f, 0.5f, 1); glVertex3f(1, 0.5f, 1); glVertex3f(1, 1, 1); glEnd();, result = 1;)

#define NATIVE(id, name, globals, body, after) \
    globals static void id##_native(void) { for (int i = 0; i < 1000; i++) { body } after }
PARTS(NATIVE)

#define TEXT_(...) #__VA_ARGS__
#define SKETCH(id, name, globals, body, after) \
    { name, "float result; " TEXT_(globals) " void draw(void) { result = 0; for (int i = 0; i < 1000; i++) { " TEXT_(body) " } " TEXT_(after) " }", id##_native },
static const struct { const char *name, *text; void (*native)(void); } parts[] = { PARTS(SKETCH) };

/* The quickest run counts: others met an interrupt or cold caches. */
static void keep(tgl_count_t *best, const tgl_count_t *c)
{
    if (!best->ns || c->ns < best->ns) *best = *c;
}

/* Where the vertices go: the V3D reads uncached memory.  Is a cached copy quicker? */
static void memory(cz_tty_t *tty)
{
    static const char *const names[] = { "store vertex: V3D", "store: cached", "cached, copied" };
    const size_t bytes = TURNS * sizeof(cz_v3d_gl_vertex_t);
    cz_v3d_gl_vertex_t *slow = cz_dma_alloc(bytes, 64), *quick = cz_malloc(bytes);
    for (int m = 0; slow && quick && m < 3; m++) {
        tgl_count_t best[2] = { 0 };
        for (int k = 0; k < RUNS * 2; k++) {
            tgl_count_t c = { 0 };
            volatile cz_v3d_gl_vertex_t *v = m ? quick : slow;
            tgl_count_begin(k & 1);
            for (int i = 0; i < TURNS; i++, v++) {
                v->x = (float)i; v->y = .5f; v->z = 1; v->nx = 0; v->ny = 1; v->nz = 0; v->r = v->g = v->b = 1;
            }
            if (m == 2) memcpy(slow, quick, bytes);
            __asm__ volatile("dsb sy" ::: "memory");
            tgl_count_end(&c);
            keep(&best[k & 1], &c);
        }
        tgl_count_line(tty, names[m], "gcc", best, TURNS);
    }
    cz_dma_free(slow);
    cz_free(quick);
}

int tgl_selftest_parts(cz_tty_t *tty, const char *only);
int tgl_selftest_parts(cz_tty_t *tty, const char *only)
{
    static const char *const who[] = { "gcc", "machine", "VM" };
    static tgl_error_t err;
    static bool again;                  /* the C functions keep their variables */
    int failures = 0;
    const bool counters = tgl_count_open();
    cz_tty_printf(tty, "one turn, best of %d runs; %s\n", RUNS, counters ? "all counters" : "no counters here, times only");
    tgl_count_head(tty, "part");
    for (u32 p = 0; p < CZ_ARRAY_SIZE(parts); p++) {
        if (only && !strstr(parts[p].name, only)) continue;
        float got[3] = { 0 };
        for (int w = 0; w < 3; w++) {
            const tgl_host_t h = { .frame_limit_ms = 60000, .interpret = w == 2 };
            tgl_run_t *r = tgl_run_open(parts[p].text, strlen(parts[p].text), CZ_LCD_WIDTH, CZ_LCD_HEIGHT, &h, &err);
            if (!r || (w == 1 && !r->vm.native)) {
                cz_tty_printf(tty, "FAIL %s: %s\n", parts[p].name, r ? "no machine code" : err.msg);
                failures++;
                if (r) tgl_run_close(r);
                break;
            }
            tgl_count_t best[2] = { 0 };
            for (int k = 0; k < RUNS * 2; k++) {
                tgl_count_t c = { 0 };
                int rc = 0;
                cz_yield();
                cz_gl_bind(r->gl);
                cz_gl_begin_frame(r->gl);
                r->call_start = r->polled = r->yielded = cz_time_us();
                tgl_count_begin(k & 1);
                if (!w) { result = 0; parts[p].native(); } else rc = tgl_vm_call(&r->vm, r->prog->draw, NULL, 0);
                tgl_count_end(&c);
                if (rc) { cz_tty_printf(tty, "FAIL %s: %s\n", parts[p].name, r->vm.err.msg); failures++; break; }
                keep(&best[k & 1], &c);
            }
            if (w) memcpy(&got[w], r->vm.mem + TGL_NULL, 4); else got[0] = result;
            tgl_run_close(r);
            tgl_count_line(tty, parts[p].name, who[w], best, TURNS);
        }
        /* gcc may fuse a multiplication and an addition */
        if (got[1] != got[2] || (!again && fabsf(got[0] - got[1]) > 1e-3f * (1 + fabsf(got[1])))) {
            cz_tty_printf(tty, "FAIL %s: results %d %d %d /1000\n", parts[p].name, (int)(got[0] * 1000), (int)(got[1] * 1000), (int)(got[2] * 1000));
            failures++;
        }
    }
    if (!only) memory(tty);
    again = true;
    tgl_count_close();
    cz_tty_printf(tty, "tgltest parts: %d checks, %d failures, 0 compared, 0 undefined\n", (int)CZ_ARRAY_SIZE(parts), failures);
    return failures != 0;
}
#endif
