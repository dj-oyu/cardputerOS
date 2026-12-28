/* Controlled replay of ZClaw's Spring River. This diagnostic build never
 * edits the SD sketch. Both backends execute the same sketch in fresh VMs. */
#ifdef CZ_FOX_BENCH
#include "run_priv.h"
#include "fox_gl.h"
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#ifdef CZ_V3D_STALL_BENCH
#include <cz/v3d_stall.h>
#include <cz/v3d_stall_log.h>
#define FOX_STALL_ARG " [stalls]"
#else
#define FOX_STALL_ARG ""
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FOX_W = 304, FOX_H = 108, FOX_N = FOX_W * FOX_H, FOX_FRAMES = 6 };

typedef struct {
    u32 count, draw, copy, hash;
    tgl_fox_pass_t pass[FOX_PASSES];
#ifdef CZ_V3D_STALL_BENCH
    cz_v3d_stall_t *stalls;
#endif
    u16 pixels[FOX_N];
} fox_frame;

static bool fox_define(char *src, const char *key, int value)
{
    char *line = strstr(src, key);
    if (!line || (line != src && line[-1] != '\n')) return false;
    char *number = line + strlen(key), *end = strchr(number, '\n');
    if (!end) return false;
    char text[16];
    int n = snprintf(text, sizeof(text), "%d", value);
    if (n <= 0 || n >= (int)sizeof(text)) return false;
    memmove(number+n, end, strlen(end)+1);
    memcpy(number, text, n);
    return true;
}

static int fox_replay(cz_tty_t *tty, const char *source, bool gl, fox_frame *frames)
{
    const tgl_host_t host = { .frame_limit_ms = 8000 };
    tgl_error_t err;
    tgl_run_t *r = tgl_run_open(source, strlen(source), FOX_W, FOX_H, &host, &err);
    if (!r) {
        cz_tty_printf(tty, "fox open gl=%d line=%d %s\n", gl, err.line, err.msg);
        return 2;
    }
    int rc = 0;
    r->fox_trace = true;
    if (gl) tgl_fox_enable(r);
    if (gl && !r->fox_gl) { tgl_run_close(r); return 9; }
    for (int i = 0; i < FOX_FRAMES; ++i) {
        fox_frame *f = frames+i;
        r->fox_count = 0;
#ifdef CZ_V3D_STALL_BENCH
        if (f->stalls) cz_v3d_stall_begin(f->stalls, FOX_PASSES, NULL);
#endif
        u64 start = cz_time_us();
        int failed = tgl_run_frame(r, i/30.f, 0, &err);
        u64 done = cz_time_us();
        f->draw = (u32)(done-start);
#ifdef CZ_V3D_STALL_BENCH
        if (f->stalls) {
            int count = cz_v3d_stall_end();
            if (!failed && count != (int)r->fox_count) {
                cz_tty_printf(tty, "stall mismatch gl=%d j=%d submits=%d passes=%u\n",
                              gl, i, count, r->fox_count);
                rc = 10;
                break;
            }
            done = cz_time_us();
        }
#endif
        if (failed) {
            cz_tty_printf(tty, "fox frame gl=%d j=%d passes=%u line=%d %s\n",
                          gl, i, r->fox_count, err.line, err.msg);
            cz_tty_printf(tty,"fox shader: %s\n", r->fox_error);
            rc = 3;
            break;
        }
        const u16 *out = tgl_run_pixels(r);
        if (!out || !r->fox_count || r->fox_pass[r->fox_count-1].target) {
            rc = 4;
            break;
        }
        /* Simulate the copy into the chat layer. No hash, serial or disk
         * traffic inside either timer. */
        memcpy(f->pixels, out, sizeof(f->pixels));
        f->copy = (u32)(cz_time_us()-done);
        f->count = r->fox_count;
        memcpy(f->pass, r->fox_pass, f->count*sizeof(f->pass[0]));
        f->hash = 2166136261u;
        for (int k = 0; k < FOX_N; ++k) f->hash = (f->hash ^ f->pixels[k])*16777619u;
        cz_yield();
    }
    tgl_run_close(r);
    return cz_heap_check() ? 5 : rc;
}

static int fox_compare(cz_tty_t *tty, int start, fox_frame *ref, fox_frame *gl)
{
    int rc = 0;
    for (int j = 0; j < FOX_FRAMES; ++j) {
        fox_frame *a = ref+j, *b = gl+j;
        unsigned diff = 0, bad = 0;
        for (int i = 0; i < FOX_N; ++i) {
            int x = a->pixels[i], y = b->pixels[i];
            if (x == y) continue;
            ++diff;
            int dr = (x>>11)-(y>>11), dg = ((x>>5)&63)-((y>>5)&63), db = (x&31)-(y&31);
            if (dr > 1 || dr < -1 || dg > 1 || dg < -1 || db > 1 || db < -1) ++bad;
        }
        cz_tty_printf(tty, "fox s=%d j=%d draw=%u/%u copy=%u/%u hash=%08x/%08x diff=%u bad=%u passes=%u/%u\n",
                      start, j, a->draw, b->draw, a->copy, b->copy, a->hash, b->hash, diff, bad, a->count, b->count);
        if (bad) rc = 6;
        if (a->count != b->count) return 7;
        for (u32 i = 0; i < a->count; ++i) {
            tgl_fox_pass_t *p = a->pass+i, *q = b->pass+i;
            if (p->shader != q->shader || p->target != q->target) return 7;
            cz_tty_printf(tty, "foxpass s=%d j=%d i=%u shader=%u dst=%u us=%u/%u bin=%u/%u render=%u/%u\n",
                          start, j, i, p->shader, p->target, p->us, q->us, p->bin, q->bin, p->render, q->render);
#ifdef CZ_V3D_STALL_BENCH
            if (a->stalls) {
                cz_v3d_stall_log(tty, "fox", start, j, 0, i, p->shader, p->target, a->stalls+i);
                cz_v3d_stall_log(tty, "fox", start, j, 1, i, q->shader, q->target, b->stalls+i);
            }
#endif
        }
    }
    return rc;
}

static int fox_case(cz_tty_t *tty, int start, bool reverse, bool save, bool stalls)
{
    char *original = NULL;
    size_t len;
    if (cz_read_file("/sd/zclaw/spring.c", &original, &len)) return 1;
    char *src = len <= TGL_SOURCE_MAX ? cz_malloc(len+32) : NULL;
    if (src) {
        memcpy(src, original, len);
        src[len] = 0;
    }
    cz_free(original);
    if (!src || strlen(src) != len || !fox_define(src, "#define START ", start) ||
        !fox_define(src, "#define SEED ", 314159)) {
        cz_free(src);
        return 1;
    }
    size_t bytes = 2*FOX_FRAMES*sizeof(fox_frame);
#ifdef CZ_V3D_STALL_BENCH
    if (stalls) bytes += 2*FOX_FRAMES*FOX_PASSES*sizeof(cz_v3d_stall_t);
#else
    (void)stalls;
#endif
    fox_frame *frames = cz_malloc(bytes);
#ifdef CZ_V3D_STALL_BENCH
    if (frames) {
        cz_v3d_stall_t *records = (cz_v3d_stall_t *)(frames + 2*FOX_FRAMES);
        for (int i = 0; i < 2*FOX_FRAMES; ++i)
            frames[i].stalls = stalls ? records + i*FOX_PASSES : NULL;
    }
#endif
    int rc = frames ? 0 : 1;
    for (int k = 0; !rc && k < 2; ++k) {
        int path = k ^ (int)reverse;
        rc = fox_replay(tty, src, path, frames+path*FOX_FRAMES);
    }
    cz_free(src);
    if (!rc) {
        rc = fox_compare(tty, start, frames, frames+FOX_FRAMES);
        if (save && (cz_write_file("/tmp/fox-ref.565", frames[FOX_FRAMES-1].pixels, 2*FOX_N) ||
                     cz_write_file("/tmp/fox-gl.565", frames[2*FOX_FRAMES-1].pixels, 2*FOX_N))) rc = 8;
    }
    cz_free(frames);
    return rc;
}

static int foxbench(cz_tty_t *tty, int argc, char **argv)
{
    /* The nine samples from spring.c plus the wet, dark, wake and
     * cross-fade phases. Frame zero includes lazy compilation. */
    static const int times[] = {167,302,603,845,1122,1240,1264,1320,1375,1389,1410,1566,1717};
    static bool busy;
    if (busy || cz_is_emulated()) return 1;
    if (argc == 2 && !strcmp(argv[1], "clear")) {
        sl_cache_reset();
        cz_tty_printf(tty, "foxbench cache cleared\n");
        return 0;
    }
    bool stalls = false;
#ifdef CZ_V3D_STALL_BENCH
    stalls = argc > 1 && !strcmp(argv[argc-1], "stalls");
    if (stalls) --argc;
#endif
    if (argc > 3 || (argc == 3 && strcmp(argv[2], "reverse"))) return 1;
    long value = -1;
    if (argc > 1 && strcmp(argv[1], "all")) {
        char *end;
        value = strtol(argv[1], &end, 10);
        if (end == argv[1] || *end || value < 0 || value > 1799) return 1;
    }
    busy = true;
    int failed = 0;
    for (unsigned i = 0; i < (value >= 0 ? 1u : CZ_ARRAY_SIZE(times)); ++i) {
        int start = value >= 0 ? (int)value : times[i];
        int rc = fox_case(tty, start, argc == 3, value >= 0 || start == 1240, stalls);
        cz_tty_printf(tty, "foxbench start=%d stage=%d\n", start, rc);
        if (rc) ++failed;
        if (rc && rc != 6) break;
    }
    u32 hits, misses, bytes;
    sl_cache_stats(&hits, &misses, &bytes);
    cz_tty_printf(tty, "shader cache hits=%u misses=%u bytes=%u\n", hits, misses, bytes);
    busy = false;
    cz_tty_printf(tty, "foxbench failed=%d\n", failed);
    return !!failed;
}
CZ_SHELL_CMD(foxbench, "foxbench [all|second|clear] [reverse]" FOX_STALL_ARG " - compare Spring River passes", foxbench);
#endif
