/* The host owns all addresses, instruction words and DMA lengths. See the
 * AG100-R VPM DMA setup tables and the QPU Lab two-row FP32 probe. */
#include "compute.h"
#include "vadd_program.h"
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vc_vadd.h>
#include <math.h>
#include <string.h>

typedef struct {
    u32 control[16];
    u32 uniforms[2 * VADD_ROWS];
    float inputs[VADD_ROWS][2][VADD_LANES];
    u32 before[VADD_LANES];
    float outputs[VADD_ROWS][VADD_LANES];
    u32 after[VADD_LANES];
    u64 code[VADD_WORDS];
} vadd_job;

static bool vadd_disabled;
static u32 completed;
static vc_add_profile last_profile;
vc_add_profile cz_vc_vadd_profile(void) { return last_profile; }

typedef struct {
    u32 uniforms[SHARED_BLOCKS * 3];
    u64 code[SHARED_WORDS];
} shared_job;

/* A and B already occupy physically continuous ARM RAM. Only the control
 * record and code need a DMA-pool allocation. The output is private until
 * the whole command succeeds, so aliasing an input is safe. */
int cz_vc_vadd_shared(u8 **base, const float *a, const float *b, unsigned count)
{
    return cz_vc_vadd_run(base, a, b, count, 1, false);
}

int cz_vc_dispatch_ssbo(u8 **base, float *dst, const float *a, const float *b,
                        unsigned count, vc_vec_op op, float scale)
{
    if (!base || !dst || !a || !b || !count || count > 65536 ||
        (unsigned)op >= VC_VEC_COUNT || (op != VC_VEC_ADD && scale != 1.0f))
        return -CZ_EINVAL;
    *base = NULL;
    if (count >= 256 && !vadd_disabled && cz_platform() == CZ_PLATFORM_HW &&
        cz_v3d_available() && cz_v3d_get_info()->qpu_enable_err >= 0) {
        vc_add_profile profile;
        int rc = cz_vc_pingpong_ssbo(base, a, b, count, op, scale, &profile);
        if (!rc) {
            last_profile = profile;
            completed++;
            return 0;
        }
        if (rc == -CZ_EIO || rc == -CZ_EPROTO) vadd_disabled = true;
        if (rc != -CZ_ENOMEM && rc != -CZ_ENODEV && rc != -CZ_EBUSY && rc != -CZ_ENOSYS)
            return rc;
    }
    if (scale == 1.0f) vc_vec_neon(op, dst, a, b, count);
    else {
        unsigned i = 0;
#ifdef __ARM_NEON
        for (; i + 4 <= count; i += 4) {
            float32x4_t x = vmulq_n_f32(vld1q_f32(a+i), scale);
            vst1q_f32(dst+i, vaddq_f32(x, vld1q_f32(b+i)));
        }
#endif
        for (; i < count; ++i) dst[i] = a[i] * scale + b[i];
    }
    return 0;
}

int cz_vc_vadd_run(u8 **base, const float *a, const float *b, unsigned count,
                   unsigned workers, bool overlap)
{
    if (!workers || workers > VC_ADD_WORKERS) return -CZ_EINVAL;
    if (!base || !a || !b || !count || count > 65536 || count % VADD_LANES ||
        (((uintptr_t)a | (uintptr_t)b) & 15u)) return -CZ_EINVAL;
    if (vadd_disabled || cz_platform() != CZ_PLATFORM_HW || !cz_v3d_available() ||
        cz_v3d_get_info()->qpu_enable_err < 0 || !cz_vc_worker_limit(2))
        return -CZ_ENODEV;

    if (workers > cz_vc_worker_limit(2)) return -CZ_ENODEV;
    vc_add_profile profile = {0};
    u64 start = cz_time_us();
    size_t bytes = count * sizeof(float);
    /* One cache line on each side. Never invalidate the allocator header. */
    u8 *storage = cz_memalign(64, bytes + 128);
    if (!storage) return -CZ_ENOMEM;
    shared_job *job = cz_dma_alloc(sizeof(*job) * workers, 64);
    if (!job) { cz_free(storage); return -CZ_ENOMEM; }
    float *out = (float *)(storage + 64);
    memset(storage, 0xa5, 64);
    memset(storage + 64 + bytes, 0x5a, 64);
    cz_dcache_clean(a, bytes);
    if (b != a) cz_dcache_clean(b, bytes);
    cz_dcache_clean_invalidate(storage, bytes + 128);
    u32 control[2 * VC_ADD_WORKERS];
    for (unsigned w = 0; w < workers; ++w) {
        control[2*w] = CZ_DMA_BUS(job[w].uniforms);
        control[2*w+1] = CZ_DMA_BUS(job[w].code);
    }
    unsigned stripe = SHARED_ROWS;
    while (stripe > 1 && workers > cz_vc_worker_limit(2 * stripe)) stripe /= 2;
    profile.rows = stripe;
    unsigned prev_blocks = 0, prev_rows = 0, prev_active = 0;
    int rc = 0;
    for (unsigned pos = 0; pos < count;) {
        unsigned left = (count - pos) / VADD_LANES;
        unsigned rows = CZ_MIN(left, stripe);
        unsigned active = CZ_MIN(left / rows, workers);
        unsigned blocks = CZ_MIN(left / (rows * active), (unsigned)SHARED_BLOCKS);
        profile.workers = CZ_MAX(profile.workers, active);
        for (unsigned w = 0; w < active; w++) {
            if (prev_blocks != blocks || prev_rows != rows || prev_active != active) {
                if (!vadd_worker_build(job[w].code, blocks, rows, w * 2 * rows,
                                       active > 1, overlap)) { rc = -CZ_EINVAL; break; }
            }
            for (unsigned k = 0; k < blocks; ++k) {
                unsigned i = pos + (w * blocks + k) * rows * VADD_LANES;
                job[w].uniforms[3*k] = CZ_DMA_BUS(a + i);
                job[w].uniforms[3*k+1] = CZ_DMA_BUS(b + i);
                job[w].uniforms[3*k+2] = CZ_DMA_BUS(out + i);
            }
        }
        if (rc) break;
        prev_blocks = blocks;
        prev_rows = rows;
        prev_active = active;
        u64 t = cz_time_us();
        rc = cz_vc_submit_group(control, 3 * blocks, active, rows);
        profile.submit += cz_time_us() - t;
        profile.launches++;
        if (rc == -CZ_ETIMEDOUT) {
            /* The engine may still read the descriptors and both SSBOs. */
            vadd_disabled = true;
            return -CZ_EIO;
        }
        if (rc < 0) break;
        pos += active * blocks * rows * VADD_LANES;
    }
    u64 t = cz_time_us();
    profile.prepare = t - start - profile.submit;
    cz_dma_free(job);
    if (rc < 0) { cz_free(storage); return rc; }
    cz_dcache_invalidate(storage, bytes + 128);
    for (unsigned i = 0; i < 64; ++i)
        if (storage[i] != 0xa5 || storage[64 + bytes + i] != 0x5a) goto invalid;
    for (unsigned i = 0; i < count; i += VADD_LANES) {
        float expected = a[i] + b[i];
        if (isfinite(expected) && (!isfinite(out[i]) ||
            fabsf(out[i]-expected) > .00002f*(1+fabsf(expected)))) goto invalid;
    }
    *base = storage;
    profile.finish = cz_time_us() - t;
    last_profile = profile;
    completed++;
    return 0;

invalid:
    vadd_disabled = true;
    cz_free(storage);
    return -CZ_EPROTO;
}

u32 cz_vc_vadd_completions(void) { return completed; }

int cz_vc_vadd(float *out, const float *a, const float *b, unsigned count)
{
    if (!out || !a || !b || !count || count > 65536 || count % VADD_LANES)
        return -CZ_EINVAL;
    if (vadd_disabled || cz_platform() != CZ_PLATFORM_HW || !cz_v3d_available() ||
        cz_v3d_get_info()->qpu_enable_err < 0 || !cz_vc_worker_limit(2))
        return -CZ_ENODEV;

    u64 begin = cz_time_us();
    vc_add_profile profile = {0};
    /* Preserve the user's SSBO, including an aliased input, until all
     * chunks complete. No user pointer crosses the firmware boundary. */
    float *staged = cz_malloc(count * sizeof(float));
    if (!staged) return -CZ_ENOMEM;
    vadd_job *job = cz_dma_alloc(sizeof(*job), 64);
    if (!job) { cz_free(staged); return -CZ_ENOMEM; }
    memset(job, 0, sizeof(*job));
    job->control[0] = CZ_DMA_BUS(job->uniforms);
    job->control[1] = CZ_DMA_BUS(job->code);
    for (unsigned i = 0; i < VADD_ROWS; ++i) {
        job->uniforms[2*i] = CZ_DMA_BUS(job->inputs[i]);
        job->uniforms[2*i+1] = CZ_DMA_BUS(job->outputs[i]);
    }
    for (unsigned i = 0; i < VADD_LANES; ++i)
        job->before[i] = job->after[i] = 0xbde723a1u;

    int rc = 0;
    unsigned built = 0;
    for (unsigned start = 0; start < count;) {
        unsigned rows = CZ_MIN((count - start) / VADD_LANES, (unsigned)VADD_ROWS);
        if (built != rows && !vadd_build(job->code, rows)) { rc = -CZ_EIO; break; }
        /* Direct SRQ dispatch uses the completion counter, no host IRQ. */
        job->code[rows * VADD_BODY] = v3d_qpu_nop(QPU_SIG_NONE);
        built = rows;
        for (unsigned i = 0; i < rows; ++i) {
            unsigned pos = start + i * VADD_LANES;
            memcpy(job->inputs[i][0], a + pos, VADD_LANES * sizeof(float));
            memcpy(job->inputs[i][1], b + pos, VADD_LANES * sizeof(float));
        }
        memset(job->outputs, 0xff, sizeof(job->outputs));
        u64 t = cz_time_us();
        rc = cz_vc_submit_vadd(job->control, 2 * rows, false);
        profile.submit += cz_time_us() - t;
        profile.launches++;
        t = cz_time_us();
        if (rc < 0) {
            if (rc == -CZ_EBUSY || rc == -CZ_ENODEV || rc == -CZ_ENOSYS) break;
            goto quarantine;
        }
        for (unsigned i = 0; i < VADD_LANES; ++i)
            if (job->before[i] != 0xbde723a1u || job->after[i] != 0xbde723a1u)
                goto quarantine;
        /* Catch an unexecuted body or broken address sequence without
         * running the entire vector addition on the CPU. */
        for (unsigned i = 0; i < rows; ++i) {
            unsigned pos = start + i * VADD_LANES;
            float ref = a[pos] + b[pos], got = job->outputs[i][0];
            if (isfinite(ref) && (!isfinite(got) || fabsf(got-ref) > .00002f*(1+fabsf(ref))))
                goto quarantine;
        }
        memcpy(staged + start, job->outputs, rows * VADD_LANES * sizeof(float));
        profile.finish += cz_time_us() - t;
        start += rows * VADD_LANES;
        if (start < count) cz_yield();
    }
    if (!rc) {
        u64 t = cz_time_us();
        memcpy(out, staged, count * sizeof(float));
        profile.finish += cz_time_us() - t;
        profile.prepare = cz_time_us() - begin - profile.submit - profile.finish;
        profile.copied = 4 * count * sizeof(float);
        last_profile = profile;
        completed++;
    }
    cz_dma_free(job);
    cz_free(staged);
    return rc;

quarantine:
    /* As in cz_vc_launch_group, retain all DMA-visible storage on an
     * ambiguous completion. Never submit a second such job before reboot. */
    vadd_disabled = true;
    cz_free(staged);
    return -CZ_EIO;
}
