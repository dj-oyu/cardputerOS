/* Heavy CPU workloads: the units, their dependencies and the schedule bounds.
 * Pure computation, no kernel calls: see the contract in include/cz/heavy.h. */
#include <cz/heavy.h>
#include <cz/crypto.h>
#include <string.h>
#include "compile.h"

/* Unit sizes aim at 0.5-3 ms on a 1 GHz Cortex-A53: below the 5 ms yield rule
 * and long enough that handing a unit to another core is cheap next to it. */
#define MANDEL_COLS     20              /* 320x170 in tiles of 16x10 */
#define MANDEL_ROWS     17
#define MANDEL_FRAMES   4
#define MANDEL_ITER     512
#define HASH_BUF        (1024u * 1024u)
#define HASH_BLOCK      (64u * 1024u)
#define HASH_UNITS      512
#define MEM_BUF         (8u * 1024u * 1024u)    /* 16x the shared 512 KiB L2 */
#define MEM_BLOCK       (512u * 1024u)
#define MEM_UNITS       512
#define WAVE_COLS       24
#define WAVE_TILE       256

/* CZ_HEAVY_WAVE memory: only the edges between tiles are kept.  A tile owns
 * its column's `top` and its row's `left` segment while it runs, and passes
 * them on to the tile below / to the right. */
typedef struct {
    u8  *a, *b;       /* the sequences: rows, columns                        */
    u16 *top;         /* WAVE_COLS segments of WAVE_TILE                     */
    u16 *left;        /* one segment of WAVE_TILE per tile row               */
    u16 *corner;      /* (rows + 1) x (WAVE_COLS + 1) tile corners           */
} wave_t;

static int wave_rows(int scale) { return WAVE_COLS * scale; }

static int units(cz_heavy_kind_t kind, int scale)
{
    switch (kind) {
    case CZ_HEAVY_MANDEL: return MANDEL_COLS * MANDEL_ROWS * MANDEL_FRAMES * scale;
    case CZ_HEAVY_HASH:   return HASH_UNITS * scale;
    case CZ_HEAVY_MEM:    return MEM_UNITS * scale;
    case CZ_HEAVY_WAVE:   return wave_rows(scale) * WAVE_COLS;
    case CZ_HEAVY_COMPILE: return compile_units(COMPILE_PKGS * scale);
    default:              return 0;
    }
}

static size_t align16(size_t n) { return (n + 15u) & ~(size_t)15u; }

/* Lay the sequences and edges out from base; returns the bytes used. */
static size_t wave_layout(int scale, u8 *base, wave_t *w)
{
    size_t rows = (size_t)wave_rows(scale), off = 0;
    size_t o_a = off;       off += align16(rows * WAVE_TILE);
    size_t o_b = off;       off += align16(WAVE_COLS * WAVE_TILE);
    size_t o_top = off;     off += align16(WAVE_COLS * WAVE_TILE * sizeof(u16));
    size_t o_left = off;    off += align16(rows * WAVE_TILE * sizeof(u16));
    size_t o_corner = off;  off += align16((rows + 1) * (WAVE_COLS + 1) * sizeof(u16));
    if (w) {
        w->a = base + o_a;
        w->b = base + o_b;
        w->top = (u16 *)(void *)(base + o_top);
        w->left = (u16 *)(void *)(base + o_left);
        w->corner = (u16 *)(void *)(base + o_corner);
    }
    return off;
}

const char *cz_heavy_name(cz_heavy_kind_t kind)
{
    static const char *const names[CZ_HEAVY_KINDS] = { "mandel", "hash", "mem", "wave", "compile" };
    return (unsigned)kind < CZ_HEAVY_KINDS ? names[kind] : NULL;
}

static size_t data_size(cz_heavy_kind_t kind, int scale)
{
    switch (kind) {
    case CZ_HEAVY_HASH: return HASH_BUF;
    case CZ_HEAVY_MEM:  return MEM_BUF;
    case CZ_HEAVY_WAVE: return wave_layout(scale, NULL, NULL);
    case CZ_HEAVY_COMPILE: return align16(compile_mem_size(COMPILE_PKGS * scale));
    default:            return 0;
    }
}

size_t cz_heavy_mem_size(cz_heavy_kind_t kind, int scale)
{
    if ((unsigned)kind >= CZ_HEAVY_KINDS || scale < 1 || scale > CZ_HEAVY_SCALE_MAX)
        return 0;
    return data_size(kind, scale) + (size_t)units(kind, scale) * sizeof(u32);
}

static u64 rng_next(u64 *s)          /* xorshift64* */
{
    *s ^= *s >> 12;
    *s ^= *s << 25;
    *s ^= *s >> 27;
    return *s * 0x2545F4914F6CDD1Dull;
}

int cz_heavy_init(cz_heavy_t *h, cz_heavy_kind_t kind, int scale, void *mem)
{
    if (!cz_heavy_mem_size(kind, scale) || !mem)
        return -CZ_EINVAL;
    size_t data = data_size(kind, scale);
    h->kind = kind;
    h->scale = scale;
    h->n = units(kind, scale);
    h->mem = mem;
    h->result = (u32 *)(void *)((u8 *)mem + data);

    u64 seed = 0x43415244505554ull + (u64)kind;
    if (kind == CZ_HEAVY_HASH || kind == CZ_HEAVY_MEM) {
        u64 *p = mem;
        for (size_t i = 0; i < data / sizeof(u64); i++)
            p[i] = rng_next(&seed);
    } else if (kind == CZ_HEAVY_WAVE) {
        wave_t w;
        wave_layout(scale, mem, &w);
        for (int i = 0; i < WAVE_COLS * WAVE_TILE; i++)
            w.b[i] = (u8)(rng_next(&seed) >> 62);
        /* a is b with about one symbol in eight replaced */
        for (int i = 0; i < wave_rows(scale) * WAVE_TILE; i++) {
            u64 r = rng_next(&seed);
            w.a[i] = (r >> 61) ? w.b[i % (WAVE_COLS * WAVE_TILE)] : (u8)((r >> 32) & 3);
        }
    } else if (kind == CZ_HEAVY_COMPILE) {
        compile_init(mem, COMPILE_PKGS * scale);
    }
    cz_heavy_reset(h);
    return 0;
}

void cz_heavy_reset(cz_heavy_t *h)
{
    memset(h->result, 0, (size_t)h->n * sizeof(u32));
    if (h->kind != CZ_HEAVY_WAVE)
        return;
    wave_t w;
    wave_layout(h->scale, h->mem, &w);
    int rows = wave_rows(h->scale);
    for (int i = 0; i < WAVE_COLS * WAVE_TILE; i++)
        w.top[i] = (u16)(i + 1);
    for (int i = 0; i < rows * WAVE_TILE; i++)
        w.left[i] = (u16)(i + 1);
    for (int c = 0; c <= WAVE_COLS; c++)
        w.corner[c] = (u16)(c * WAVE_TILE);
    for (int r = 0; r <= rows; r++)
        w.corner[r * (WAVE_COLS + 1)] = (u16)(r * WAVE_TILE);
}

/* ---- units -------------------------------------------------------------- */
static u32 mix(u32 h, u32 v) { return (h ^ v) * 16777619u; }     /* FNV-1a */
#define MIX_INIT 2166136261u

static u32 mandel_unit(int i)
{
    int tiles = MANDEL_COLS * MANDEL_ROWS;
    int frame = i / tiles, tx = i % tiles % MANDEL_COLS, ty = i % tiles / MANDEL_COLS;
    double step = 3.2 / 320.0;       /* each frame zooms in by 3/4 */
    for (int f = 0; f < frame; f++)
        step *= 0.75;
    u32 h = MIX_INIT;
    for (int y = ty * 10; y < ty * 10 + 10; y++) {
        for (int x = tx * 16; x < tx * 16 + 16; x++) {
            double cr = -0.7436 + (x - 160) * step, ci = 0.1318 + (y - 85) * step;
            double zr = 0.0, zi = 0.0, r2 = 0.0, i2 = 0.0;
            u32 k = 0;
            while (k < MANDEL_ITER && r2 + i2 <= 4.0) {
                zi = 2.0 * zr * zi + ci;
                zr = r2 - i2 + cr;
                r2 = zr * zr;
                i2 = zi * zi;
                k++;
            }
            h = mix(h, k);
        }
    }
    return h;
}

static u32 hash_unit(const u8 *buf, int i)
{
    cz_sha256_ctx c;
    u8 idx[4] = { (u8)i, (u8)(i >> 8), (u8)(i >> 16), (u8)(i >> 24) }, out[32];
    cz_sha256_init(&c);
    cz_sha256_update(&c, idx, sizeof idx);
    cz_sha256_update(&c, buf + (u32)i % (HASH_BUF / HASH_BLOCK) * HASH_BLOCK, HASH_BLOCK);
    cz_sha256_final(&c, out);
    return (u32)out[0] | (u32)out[1] << 8 | (u32)out[2] << 16 | (u32)out[3] << 24;
}

static u32 mem_unit(const u8 *buf, int i)
{
    const u64 *p = (const u64 *)(const void *)(buf + (u32)i % (MEM_BUF / MEM_BLOCK) * MEM_BLOCK);
    u64 s0 = (u64)i, s1 = 0, s2 = 0, s3 = 0;
    for (size_t k = 0; k < MEM_BLOCK / sizeof(u64); k += 4) {
        s0 += p[k];
        s1 ^= p[k + 1];
        s2 += p[k + 2];
        s3 ^= p[k + 3];
    }
    u64 s = s0 ^ (s1 << 1) ^ (s2 << 2) ^ (s3 << 3);
    return (u32)(s ^ s >> 32);
}

static u32 wave_unit(const cz_heavy_t *h, int i)
{
    wave_t w;
    wave_layout(h->scale, h->mem, &w);
    int r = i / WAVE_COLS, c = i % WAVE_COLS;
    const u8 *a = w.a + r * WAVE_TILE, *b = w.b + c * WAVE_TILE;
    u16 *top = w.top + c * WAVE_TILE, *left = w.left + r * WAVE_TILE;
    u32 diag0 = w.corner[r * (WAVE_COLS + 1) + c];
    for (int y = 0; y < WAVE_TILE; y++) {
        u32 diag = diag0, l = left[y];
        diag0 = l;
        for (int x = 0; x < WAVE_TILE; x++) {
            u32 up = top[x], best = diag + (a[y] != b[x]);
            if (up + 1 < best)
                best = up + 1;
            if (l + 1 < best)
                best = l + 1;
            diag = up;
            l = best;
            top[x] = (u16)best;
        }
        left[y] = (u16)l;
    }
    u32 last = top[WAVE_TILE - 1];
    w.corner[(r + 1) * (WAVE_COLS + 1) + c + 1] = (u16)last;
    u32 d = mix(MIX_INIT, last);
    for (int k = 0; k < WAVE_TILE; k += 16)
        d = mix(mix(d, top[k]), left[k]);
    return d;
}

void cz_heavy_unit(const cz_heavy_t *h, int i, int core)
{
    u32 r = 0;
    switch (h->kind) {
    case CZ_HEAVY_MANDEL: r = mandel_unit(i); break;
    case CZ_HEAVY_HASH:   r = hash_unit(h->mem, i); break;
    case CZ_HEAVY_MEM:    r = mem_unit(h->mem, i); break;
    case CZ_HEAVY_WAVE:   r = wave_unit(h, i); break;
    case CZ_HEAVY_COMPILE: r = compile_unit(h->mem, COMPILE_PKGS * h->scale, i, core); break;
    default:              break;
    }
    h->result[i] += r;           /* += : a unit that ran twice shows up */
}

int cz_heavy_ndeps(const cz_heavy_t *h, int i)
{
    if (h->kind == CZ_HEAVY_COMPILE)
        return compile_ndeps(COMPILE_PKGS * h->scale, i);
    if (h->kind != CZ_HEAVY_WAVE)
        return 0;
    return (i >= WAVE_COLS) + (i % WAVE_COLS != 0);
}

int cz_heavy_succs(const cz_heavy_t *h, int i, int out[2])
{
    int k = 0;
    if (h->kind == CZ_HEAVY_COMPILE)
        return compile_succs(COMPILE_PKGS * h->scale, i, out);
    if (h->kind != CZ_HEAVY_WAVE)
        return 0;
    if (i % WAVE_COLS != WAVE_COLS - 1)
        out[k++] = i + 1;
    if (i + WAVE_COLS < h->n)
        out[k++] = i + WAVE_COLS;
    return k;
}

u32 cz_heavy_digest(const cz_heavy_t *h)
{
    u32 d = MIX_INIT;
    for (int i = 0; i < h->n; i++)
        d = mix(d, h->result[i]);
    return d;
}

u32 cz_heavy_golden(cz_heavy_kind_t kind)
{
    static const u32 golden[CZ_HEAVY_KINDS] = { 0x5c684d9b, 0x5527eedc, 0x53ec2445, 0x2ff2b67f, 0xea73d330 };
    return (unsigned)kind < CZ_HEAVY_KINDS ? golden[kind] : 0;
}

/* ---- schedule bounds ------------------------------------------------------ */
/* Every core runs its units in index order; ncores = n gives the span. */
static u64 plan_in_order(const cz_heavy_t *h, const u32 *t, int cores, u64 *ready)
{
    u64 end = 0, free_at = 0;
    int core = -1;
    memset(ready, 0, (size_t)h->n * sizeof(u64));
    for (int i = 0; i < h->n; i++) {
        int c = (int)((i64)i * cores / h->n);
        if (c != core) {
            core = c;
            free_at = 0;
        }
        u64 done = CZ_MAX(free_at, ready[i]) + t[i];
        free_at = done;
        end = CZ_MAX(end, done);
        int s[2], ns = cz_heavy_succs(h, i, s);
        for (int k = 0; k < ns; k++)
            ready[s[k]] = CZ_MAX(ready[s[k]], done);
    }
    return end;
}

static u64 plan_queue(const cz_heavy_t *h, const u32 *t, int cores, int *fifo, u8 *pending)
{
    int head = 0, tail = 0, unit[CZ_HEAVY_PLAN_CORES], busy = 0;
    u64 end[CZ_HEAVY_PLAN_CORES], now = 0;
    for (int c = 0; c < cores; c++)
        unit[c] = -1;
    for (int i = 0; i < h->n; i++) {
        pending[i] = (u8)cz_heavy_ndeps(h, i);
        if (!pending[i])
            fifo[tail++] = i;
    }
    for (;;) {
        for (int c = 0; c < cores && head < tail; c++) {
            if (unit[c] >= 0)
                continue;
            unit[c] = fifo[head++];
            end[c] = now + t[unit[c]];
            busy++;
        }
        if (!busy)
            return now;
        int first = -1;
        for (int c = 0; c < cores; c++)
            if (unit[c] >= 0 && (first < 0 || end[c] < end[first]))
                first = c;
        now = end[first];
        int s[2], ns = cz_heavy_succs(h, unit[first], s);
        for (int k = 0; k < ns; k++)
            if (--pending[s[k]] == 0)
                fifo[tail++] = s[k];
        unit[first] = -1;
        busy--;
    }
}

void cz_heavy_plan(const cz_heavy_t *h, const u32 *t_us, int cores, u64 *scratch, cz_heavy_plan_t *out)
{
    cores = CZ_CLAMP(cores, 1, CZ_HEAVY_PLAN_CORES);
    out->work_us = 0;
    for (int i = 0; i < h->n; i++)
        out->work_us += t_us[i];
    out->span_us = plan_in_order(h, t_us, h->n, scratch);
    out->split_us = plan_in_order(h, t_us, cores, scratch);
    out->queue_us = plan_queue(h, t_us, cores, (int *)(void *)scratch, (u8 *)(scratch + h->n));
}
