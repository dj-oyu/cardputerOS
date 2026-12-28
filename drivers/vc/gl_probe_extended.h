/* Shared device and host checks. Run each drawing probe on a fresh context. */
#pragma once
#include <cz/webgl.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vc_vadd.h>
#include "compute.h"
#include "gl_probe.h"
#include "gl_probe_geometry.h"
#include "gl_probe_surface.h"
#include "gl_probe_state.h"
#ifdef __aarch64__
#include <arm_neon.h>
#endif

static unsigned probe_isolated(unsigned (*fn)(cz_gl_ctx_t *))
{
    cz_gl_ctx_t *ctx = cz_gl_create(64, 64);
    if (!ctx) return 255;
    unsigned stage = fn(ctx);
    cz_gl_destroy(ctx);
    return stage;
}

typedef struct {
    u64 cpu_us, dispatch_us;
    unsigned qpu;
    u64 staged_us;
    vc_add_profile shared, staged;
} probe_times;

/* Use the same exact, signed FP32 inputs for both paths. The small vectors
 * need repeated runs to resolve sub-microsecond times on the system timer. */
static void probe_cpu_add(float *out, const float *a, const float *b, unsigned n)
{
    unsigned i = 0;
#ifdef __aarch64__
    for (; i + 4 <= n; i += 4)
        vst1q_f32(out + i, vaddq_f32(vld1q_f32(a + i), vld1q_f32(b + i)));
#endif
    for (; i < n; ++i) out[i] = a[i] + b[i];
}

static unsigned probe_vector(unsigned n, probe_times *times, bool compare, bool scaled)
{
    *times = (probe_times){0};
    if (!n || n > 65536) return 1;
    size_t bytes = n * sizeof(float);
    cz_gl_ctx_t *ctx = cz_gl_create(64, 64);
    if (!ctx) return 2;
    unsigned stage = 3;
    float *a = cz_malloc(bytes * 4);
    if (!a) goto end;
    float *b = a + n, *cpu = b + n, *gpu = cpu + n;
    for (unsigned i = 0; i < n; ++i) {
        a[i] = (float)((int)i - 31017) * 0.25f;
        b[i] = (float)((int)(i % 983) - 111) * 0.5f;
    }
    unsigned p = glCreateProgram();
    stage = 4;
    if (!probe_stage(p, GL_COMPUTE_SHADER, scaled ?
        "#version 310 es\nlayout(local_size_x=1) in;"
        "layout(std430,binding=2) writeonly buffer C{float sums[];};"
        "layout(std430,binding=0) readonly buffer A{float left[];};"
        "layout(std430,binding=1) readonly buffer B{float right[];};"
        "void main(){uint k=gl_GlobalInvocationID.x;sums[k]=left[k]*0.25+right[k];}" :
        "#version 310 es\nlayout(local_size_x=1) in;"
        "layout(std430,binding=2) writeonly buffer C{float sums[];};"
        "layout(std430,binding=0) readonly buffer A{float left[];};"
        "layout(std430,binding=1) readonly buffer B{float right[];};"
        "void main(){uint k=gl_GlobalInvocationID.x;sums[k]=left[k]+right[k];}") ||
        !probe_link(p)) goto end;
    GLuint names[3] = {0};
    glGenBuffers(3, names);
    for (int j = 0; j < 3; ++j) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, names[j]);
        glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, j == 0 ? a : j == 1 ? b : NULL, GL_DYNAMIC_DRAW);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, j, names[j]);
    }
    stage = 5;
    if (glGetError()) goto end;
    /* glBufferData already captured the unscaled inputs. */
    if (scaled)
        for (unsigned i = 0; i < n; ++i) a[i] *= 0.25f;
    u64 start = cz_time_us();
    for (int k = 0; k < 16; ++k) {
        probe_cpu_add(cpu, a, b, n);
        /* Prevent dead store elimination across timed repetitions. */
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
    }
    times->cpu_us = cz_time_us() - start;
    cz_yield();
    u32 before = cz_vc_vadd_completions();
    start = cz_time_us();
    glDispatchCompute(n, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    times->dispatch_us = cz_time_us() - start;
    times->qpu = cz_vc_vadd_completions() - before;
    if (times->qpu) times->shared = cz_vc_vadd_profile();
    stage = 6;
    if (glGetError()) goto end;
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, gpu);
    stage = 7;
    if (glGetError()) goto end;
    for (unsigned i = 0; i < n; ++i) {
        if (gpu[i] != cpu[i] || cpu[i] != a[i] + b[i]) {
            stage = 100 + i;
            goto end;
        }
    }
    if (compare) {
        /* Reuse the output as the next input and destination. This also
         * tests the scalar tail, partial writes and an untouched suffix. */
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, names[2]);
        glDispatchCompute(n, 1, 1);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, gpu);
        stage = 9;
        if (glGetError()) goto end;
        for (unsigned i = 0; i < n; ++i)
            if (gpu[i] != cpu[i] + b[i]) goto end;
        float changed = 11;
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(float), &changed);
        glDispatchCompute(n - 1, 1, 1);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, gpu);
        stage = 10;
        if (glGetError()) goto end;
        for (unsigned i = 0; i < n; ++i) {
            float old = i ? cpu[i] + b[i] : changed;
            if (gpu[i] != (i+1 == n ? old : old + b[i])) goto end;
        }
        if (times->qpu && n % 16 == 0) {
            /* Staged diagnostic only. No GL workload takes this path. */
            start = cz_time_us();
            int rc = cz_vc_vadd(gpu, a, b, n);
            times->staged_us = cz_time_us() - start;
            stage = 11;
            if (rc) goto end;
            times->staged = cz_vc_vadd_profile();
            for (unsigned i = 0; i < n; ++i)
                if (gpu[i] != cpu[i]) goto end;
        }
    }
    stage = 0;
end:
    if (a) cz_free(a);
    cz_gl_destroy(ctx);
    return stage;
}

static unsigned probe_run(unsigned n, probe_times *times, bool compare)
{
    return probe_vector(n, times, compare, false);
}

static unsigned probe_batch(unsigned n, probe_times *times)
{
    return probe_run(n, times, false);
}
