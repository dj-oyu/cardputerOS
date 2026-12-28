/* CPU producer and VC4 consumer. One in-flight group, two private input
 * slots, disjoint output slices. The caller never publishes an ARM pointer. */
#include "pingpong.h"
#include "compute.h"
#include "vector_ops.h"
#include "vadd_program.h"
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <string.h>
#include <math.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

enum { CAP = 4096, LINE = 64, LANES = 16 };

typedef struct {
    float a[CAP], b[CAP];
} input_slot;

typedef struct {
    u32 uniforms[2][SHARED_BLOCKS * 3];
    u64 code[2][SHARED_WORDS];  /* full batch and optional shorter drain */
} worker_program;

typedef struct {
    unsigned workers, rows, width, batch, count, padded;
    input_slot *slots;
    worker_program *program;
    i16 *raw;
    const float *left, *right;
    float scale;
    float *scaled;
    float *out, *reference;
    bool pinned;
} stream;

typedef struct { u64 total, prep, wait, submit, finish; unsigned checks_in_flight; } timings;
enum mode { CPU_ONLY, SERIAL, PING_PONG };

/* Example producer: expand packed sensor samples and apply a power-of-two
 * scale directly into the consumer's final layout. No intervening copy. */
static void expand_samples(float *dst, const i16 *src, unsigned n, float scale)
{
    unsigned i = 0;
#ifdef __aarch64__
    for (; i + 4 <= n; i += 4) {
        int32x4_t x = vmovl_s16(vld1_s16(src + i));
        vst1q_f32(dst + i, vmulq_n_f32(vcvtq_f32_s32(x), scale));
    }
#endif
    for (; i < n; i++) dst[i] = (float)src[i] * scale;
}

/* Exercise the actual AArch64 path even where no V3D is available. */
bool cz_vc_pingpong_cpu_check(void)
{
    enum { N = 19 };
    i16 raw[N];
    float a[N], b[N], out[N];
    for (int i = 0; i < N; i++) raw[i] = (i - 9) * 37;
    expand_samples(a, raw, N, 0.25f);
    for (int i = 0; i < N; i++) raw[i] = 13 - 3*i;
    expand_samples(b, raw, N, 0.5f);
    for (unsigned op = 0; op < VC_VEC_COUNT; op++) {
        vc_vec_neon(op, out, a, b, N);
        for (int i = 0; i < N; i++) {
            float expected = vc_vec_ref(op, (i-9)*9.25f, (13-3*i)*0.5f);
            if (memcmp(&out[i], &expected, sizeof(float))) return false;
        }
    }
    return true;
}

static int build_program(stream *s, vc_vec_op op)
{
    unsigned tail = s->padded % s->batch;
    for (unsigned w = 0; w < s->workers; w++) {
        for (unsigned t = 0; t < 2; t++) {
            unsigned n = t ? tail : s->batch;
            if (!n || n > s->padded) continue;
            if (!vadd_op_build(s->program[w].code[t], n / s->width, s->rows,
                    2 * w * s->rows, s->workers > 1, true, op))
                return -CZ_EINVAL;
        }
    }
    return 0;
}

static void prepare(stream *s, unsigned slot, unsigned pos, unsigned n, u32 *control)
{
    const float *a, *b;
    if (s->raw) {
        input_slot *in = &s->slots[slot];
        expand_samples(in->a, s->raw + pos, n, 0.25f);
        expand_samples(in->b, s->raw + s->padded + pos, n, 0.5f);
        a = in->a;
        b = in->b;
    } else {
        a = s->left + pos;
        b = s->right + pos;
        if (s->scaled) {
            float *dst = s->scaled + slot * s->batch;
            /* Every QPU prefix is a multiple of 16 lanes. */
#ifdef __ARM_NEON
            for (unsigned i = 0; i < n; i += 4)
                vst1q_f32(dst + i, vmulq_n_f32(vld1q_f32(a + i), s->scale));
#else
            for (unsigned i = 0; i < n; i++) dst[i] = a[i] * s->scale;
#endif
            a = dst;
        }
    }
    if (!control) return;
    cz_dcache_clean(a, n * sizeof(float));
    if (a != b) cz_dcache_clean(b, n * sizeof(float));
    unsigned blocks = n / s->width;
    for (unsigned w = 0; w < s->workers; w++) {
        u32 *u = s->program[w].uniforms[slot];
        control[2*w] = CZ_DMA_BUS(u);
        control[2*w+1] = CZ_DMA_BUS(s->program[w].code[n != s->batch]);
        for (unsigned k = 0; k < blocks; k++) {
            unsigned i = (w * blocks + k) * s->rows * LANES;
            *u++ = CZ_DMA_BUS(a + i);
            *u++ = CZ_DMA_BUS(b + i);
            *u++ = CZ_DMA_BUS(s->out + pos + i);
        }
    }
}

/* Only a successful finish transfers ownership back to the CPU. */
static int drain(stream *s, vc_srq_ticket *ticket, timings *t)
{
    u64 start = cz_time_us();
    int rc = cz_vc_group_finish(ticket);
    t->wait += cz_time_us() - start;
    if (rc) s->pinned = true;
    return rc;
}

/* Each completed slice owns whole cache lines. Never invalidate the
 * neighbouring slice until its ticket has returned successfully. */
static int check_slice(const stream *s, vc_vec_op op, unsigned pos, unsigned n, timings *t)
{
    u64 start = cz_time_us();
    cz_dcache_invalidate(s->out + pos, n * sizeof(float));
    for (unsigned i = pos; i < pos + n; i += LANES) {
        float a = s->left[i];
        float expected = vc_vec_ref(op, s->scale == 1.0f ? a : a * s->scale, s->right[i]);
        float actual = s->out[i];
        bool bad = op >= VC_VEC_AND ? memcmp(&expected, s->out+i, sizeof(float)) != 0 :
                   isfinite(expected) && (!isfinite(actual) ||
                   fabsf(actual-expected) > .00002f*(1+fabsf(expected)));
        if (bad) return -CZ_EPROTO;
    }
    t->finish += cz_time_us() - start;
    return 0;
}

static int run(stream *s, vc_vec_op op, enum mode mode, timings *t)
{
    vc_srq_ticket ticket;
    bool pending = false;
    size_t bytes = s->padded * sizeof(float) + 2 * LINE;
    u8 *storage = (u8 *)s->out - LINE;
    if (s->raw) memset(storage, 0xa5, bytes);
    else {
        memset(storage, 0xa5, LINE);
        memset(storage + bytes - LINE, 0xa5, LINE);
    }
    *t = (timings){0};
    u64 start = cz_time_us();
    if (!s->raw) {
        cz_dcache_clean_invalidate(storage, LINE);
        cz_dcache_clean_invalidate(storage + bytes - LINE, LINE);
    } else if (mode != CPU_ONLY) {
        cz_dcache_clean_invalidate(storage, bytes);
    }
    unsigned last = 0;
    for (unsigned pos = 0, slot = 0; pos < s->padded; pos += s->batch, slot ^= 1) {
        u32 control[2 * VC_ADD_WORKERS];
        unsigned n = CZ_MIN(s->batch, s->padded - pos);
        u64 before = cz_time_us();
        if (!s->raw) cz_dcache_clean_invalidate(s->out + pos, n * sizeof(float));
        prepare(s, slot, pos, n, mode == CPU_ONLY ? NULL : control);
        t->prep += cz_time_us() - before;
        if (mode == CPU_ONLY) {
            vc_vec_neon(op, s->out + pos, s->slots[slot].a, s->slots[slot].b, n);
            continue;
        }
        if (pending) {
            int rc = drain(s, &ticket, t);
            if (rc) return rc;
        }
        before = cz_time_us();
        int rc = cz_vc_group_begin(&ticket, control, 3 * (n / s->width), s->workers, s->rows);
        t->submit += cz_time_us() - before;
        if (rc) return rc;
        pending = mode == PING_PONG;
        if (!pending && (rc = drain(s, &ticket, t)) != 0) return rc;
        if (!s->raw && pos) {
            rc = check_slice(s, op, last, pos - last, t);
            if (rc) {
                /* The next launch already owns its buffers. */
                int status = pending ? drain(s, &ticket, t) : 0;
                return status ? status : rc;
            }
            if (pending) t->checks_in_flight++;
        }
        last = pos;
    }
    if (pending) {
        int rc = drain(s, &ticket, t);
        if (rc) return rc;
    }

    if (!s->raw) {
        int rc = check_slice(s, op, last, s->padded - last, t);
        if (rc) return rc;
    }
    u64 end = cz_time_us();
    if (!s->raw) {
        cz_dcache_invalidate(storage, LINE);
        cz_dcache_invalidate(storage + bytes - LINE, LINE);
    } else if (mode != CPU_ONLY) {
        cz_dcache_invalidate(storage, bytes);
    }
    t->total = cz_time_us() - start;
    for (unsigned i = 0; i < LINE; ++i)
        if (storage[i] != 0xa5 || storage[bytes - LINE + i] != 0xa5) return -CZ_EPROTO;
    if (!s->raw) {
        t->finish += cz_time_us() - end;
        return 0;
    }
    /* Bitwise operations compare as raw words, including NaN payloads. */
    if (op >= VC_VEC_AND)
        return memcmp(s->reference, s->out, s->padded * sizeof(float)) ? -CZ_EPROTO : 0;
    /* Arithmetic can return either sign of zero on VC4. */
    for (unsigned i = 0; i < s->padded; i++)
        if (s->reference[i] != s->out[i]) return -CZ_EPROTO;
    return 0;
}

/* GL storage is already planar. Ping-pong only the uniforms and any
 * actual preprocessing output. Never stage plain SSBO operands. */
int cz_vc_pingpong_ssbo(u8 **base, const float *a, const float *b, unsigned count,
                        vc_vec_op op, float scale, vc_add_profile *profile)
{
    if (!base || !a || !b || !profile || (unsigned)op >= VC_VEC_COUNT ||
        count < 256 || count > 65536 || (((uintptr_t)a | (uintptr_t)b) & 15u))
        return -CZ_EINVAL;
    u64 start = cz_time_us();
    stream s = {.workers = cz_vc_worker_limit(2) >= 2 ? 2u : 1u, .rows = SHARED_ROWS,
                .left = a, .right = b, .scale = scale};
    while (s.rows && s.workers > cz_vc_worker_limit(2 * s.rows)) s.rows /= 2;
    if (!s.rows) return -CZ_ENODEV;
    s.width = s.workers * s.rows * LANES;
    s.batch = CZ_MIN((unsigned)CAP, 32 * s.width);
    /* Only complete groups touch the input SSBOs. No read past count. */
    s.padded = count - count % s.width;
    size_t bytes = CZ_ALIGN_UP(count * sizeof(float), (size_t)LINE);
    u8 *storage = cz_memalign(LINE, bytes + 2 * LINE);
    s.program = cz_dma_alloc(s.workers * sizeof(worker_program), LINE);
    if (scale != 1.0f)
        s.scaled = cz_memalign(LINE, 2 * s.batch * sizeof(float));
    int rc = -CZ_ENOMEM;
    if (!storage || !s.program || (scale != 1.0f && !s.scaled)) goto done;
    s.out = (float *)(storage + LINE);
    rc = build_program(&s, op);
    if (rc) goto done;
    timings t;
    rc = run(&s, op, PING_PONG, &t);
    if (s.pinned) return -CZ_EIO;
    if (rc) goto done;
    u64 end = cz_time_us();
    /* Finish before replacing an aliased SSBO, including a partial group. */
    for (unsigned i = s.padded; i < count; i++)
        s.out[i] = vc_vec_ref(op, scale == 1.0f ? a[i] : a[i] * scale, b[i]);
    *base = storage;
    *profile = (vc_add_profile){
        .workers = s.workers, .rows = s.rows,
        .launches = (s.padded + s.batch - 1) / s.batch,
        .checks_in_flight = t.checks_in_flight,
        .submit = t.wait + t.submit,
        .prepare = end - start - t.wait - t.submit - t.finish,
        .finish = t.finish + (cz_time_us() - end)
    };
done:
    if (rc) cz_free(storage);
    cz_free(s.scaled);
    cz_dma_free(s.program);
    return rc;
}

static int measure(cz_tty_t *tty, stream *s, vc_vec_op op)
{
    int rc = build_program(s, op);
    if (rc) return rc;
    for (unsigned i = 0; i < s->padded; ++i)
        s->reference[i] = vc_vec_ref(op, s->raw[i] * 0.25f, s->raw[s->padded+i] * 0.5f);
    timings t[3];
    for (unsigned mode = CPU_ONLY; mode <= PING_PONG; ++mode) {
        cz_yield();
        rc = run(s, op, mode, &t[mode]);
        if (rc) {
            cz_tty_printf(tty, "pingpong failed op=%s mode=%u rc=%d\n", vc_vec_name(op), mode, rc);
            return rc;
        }
    }
    cz_tty_printf(tty, "op=%s n=%u workers=%u batches=%u neon_us=%llu serial_us=%llu "
                  "ping_us=%llu prep_us=%llu wait_us=%llu checked=%u\n",
                  vc_vec_name(op), s->count, s->workers, (s->padded + s->batch - 1) / s->batch,
                  (unsigned long long)t[0].total, (unsigned long long)t[1].total,
                  (unsigned long long)t[2].total, (unsigned long long)t[2].prep,
                  (unsigned long long)t[2].wait, s->count);
    return 0;
}

int cz_vc_pingpong(cz_tty_t *tty, unsigned workers, unsigned count)
{
    if ((workers != 1 && workers != 2 && workers != 4) || !count || count > 65536)
        return -CZ_EINVAL;
    stream s = {.workers = workers, .rows = SHARED_ROWS, .count = count};
    while (s.rows && workers > cz_vc_worker_limit(2 * s.rows)) s.rows /= 2;
    if (!s.rows) return -CZ_ENODEV;
    s.width = workers * s.rows * LANES;
    s.batch = CZ_MIN((unsigned)CAP, 32 * s.width);
    s.padded = CZ_ALIGN_UP(count, s.width);
    size_t bytes = s.padded * sizeof(float);
    s.slots = cz_memalign(LINE, 2 * sizeof(input_slot));
    s.program = cz_dma_alloc(workers * sizeof(worker_program), LINE);
    s.raw = cz_memalign(LINE, 2 * s.padded * sizeof(i16));
    s.reference = cz_memalign(LINE, bytes);
    u8 *storage = cz_memalign(LINE, bytes + 2 * LINE);
    int rc = -CZ_ENOMEM;
    if (s.slots && s.program && s.raw && s.reference && storage) {
        s.out = (float *)(storage + LINE);
        for (unsigned i = 0; i < s.padded; i++) {
            s.raw[i] = i < count ? (int)((i * 37u + 17u) % 2047u) - 1023 : 0;
            s.raw[s.padded+i] = i < count ? (int)((i * 59u + 7u) % 1019u) - 509 : 0;
        }
        for (unsigned op = 0; op < VC_VEC_COUNT; op++) {
            rc = measure(tty, &s, (vc_vec_op)op);
            if (rc) break;
        }
    }
    if (!s.pinned) {
        cz_free(storage);
        cz_dma_free(s.program);
        cz_free(s.slots);
    }
    cz_free(s.raw);
    cz_free(s.reference);
    return rc;
}
