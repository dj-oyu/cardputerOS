/* Kernel calls used by lib/tgl and gui/tinygl; there is no V3D. */
#include "../../../lib/tgl/run_priv.h"
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <cz/v3d.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void cz_log(int level, const char *tag, const char *fmt, ...) { }
u64 cz_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000u + (u64)ts.tv_nsec / 1000u;
}
void cz_yield(void) { }
bool cz_should_yield(void) { return false; }
int cz_cpu_load(void) { return 0; }
long shim_blocks;                       /* live allocations                   */
long shim_fail = -1;                    /* fail the n-th allocation from now  */
static bool deny(void) { return shim_fail >= 0 && shim_fail-- == 0; }
void *cz_malloc(size_t n) { if (deny()) return NULL; void *p = malloc(n); shim_blocks += p != NULL; return p; }
void *cz_calloc(size_t n, size_t s) { if (deny()) return NULL; void *p = calloc(n, s); shim_blocks += p != NULL; return p; }
void *cz_realloc(void *p, size_t n) { if (deny()) return NULL; void *q = realloc(p, n); if (q && !p) shim_blocks++; return q; }
void cz_free(void *p) { if (p) shim_blocks--; free(p); }
void *cz_dma_alloc(size_t n, size_t a) { return cz_malloc(n); }
void cz_dma_free(void *p) { cz_free(p); }
void *cz_memalign(size_t a, size_t n) { return cz_malloc(n); }
int cz_mbox_get_clock_rate(u32 clk, u32 *hz) { return -CZ_ENODEV; }
int cz_mbox_get_temperature(u32 *t) { return -CZ_ENODEV; }
int cz_v3d_init(void) { return -CZ_ENODEV; }
__attribute__((weak)) void cz_v3d_lock(void) {}
__attribute__((weak)) void cz_v3d_unlock(void) {}
cz_v3d_nv_vertex_t *cz_v3d_vertex_buffer(u32 *n) { return NULL; }
cz_v3d_gl_vertex_t *cz_v3d_gl_vertex_buffer(u32 *n) { return NULL; }
int cz_v3d_submit_frame(cz_v3d_frame_t *f, cz_v3d_stats_t *s) { return -CZ_ENODEV; }
bool cz_v3d_last_stats(cz_v3d_stats_t *s) { return false; }
const char *cz_v3d_last_stage(void) { return ""; }
void cz_v3d_perf_enable(bool on) { }
int cz_v3d_perf_read(u32 e[CZ_V3D_PERF_MAX], u32 c[CZ_V3D_PERF_MAX]) { return 0; }
const cz_v3d_info_t *cz_v3d_get_info(void) { return NULL; }
void cz_sched_stats(cz_sched_stats_t *s) { memset(s, 0, sizeof(*s)); }
void cz_sleep_ms(u32 ms) { }
bool cz_display_is_on(void) { return true; }
void cz_display_wait_idle(void) {}
int cz_gfx_direct(const u16 *px) { return -CZ_ENOSYS; }
void cz_gfx_direct_end(void) {}
bool cz_gfx_direct_active(void) { return false; }
void cz_gfx_blit(int x, int y, int w, int h, const u16 *px) {}
void cz_gfx_present(void) {}
void cz_ui_request_redraw(void) {}
bool tgl_run_direct_active(const tgl_run_t *r) { return false; }
void tgl_run_direct(tgl_run_t *r, bool on) { }
void tgl_direct_pause(tgl_run_t *r) { }
int tgl_direct_frame(tgl_run_t *r, int tris) { return tris; }
int tgl_direct_plain(tgl_run_t *r, int tris) { return tris; }
/* report.c: only tgl_report() and the PNG writer are run here */
int cz_open(const char *path, int flags, cz_file_t **out) { FILE *f = fopen(path, "wb"); *out = (cz_file_t *)f; return f ? 0 : -CZ_ENOENT; }
ssize_t cz_write(cz_file_t *f, const void *p, size_t n) { return (ssize_t)fwrite(p, 1, n, (FILE *)f); }
ssize_t cz_read(cz_file_t *f, void *p, size_t n) { return 0; }
int cz_close(cz_file_t *f) { return fclose((FILE *)f); }
i64 cz_fsize(cz_file_t *f) { return 0; }
bool cz_shell_interrupted(cz_tty_t *t) { return false; }
int cz_shell_path(cz_tty_t *t, const char *p, char *o, size_t n) { return -1; }
int cz_shell_error(cz_tty_t *t, const char *c, const char *w, int e) { return 1; }
int cz_tty_printf(cz_tty_t *t, const char *f, ...) { return 0; }
int cz_tty_puts(cz_tty_t *t, const char *s) { return 0; }
#ifndef __APPLE__
size_t shim_strlcpy(char *d, const char *s, size_t n)
{
    const size_t l = strlen(s);
    if (n) { const size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; }
    return l;
}
#endif

/* no V3D: nobody uploads; the scheduler is tested with the shaders (test_shader.c) */
__attribute__((weak)) int cz_v3d_user_shader(const u64 *code, u32 words, u32 uniforms) { (void)code; (void)words; (void)uniforms; return -CZ_ENODEV; }
__attribute__((weak)) int cz_v3d_user_shader_tex(const u64 *code, u32 words, u32 uniforms, const u8 *units, u32 lookups) { return -CZ_ENODEV; }
__attribute__((weak)) int cz_v3d_user_pass(const cz_v3d_pass_t *p, cz_v3d_stats_t *s) { return -CZ_ENODEV; }
__attribute__((weak)) u32 cz_v3d_pack(u64 *code, u32 n) { (void)code; return n; }

/* Let tests hold the compiler until the sketch waits or closes. */
bool shim_defer_shader;
static cz_thread_fn pending;
__attribute__((weak)) cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio)
{
    if (shim_defer_shader && !strcmp(name, "shader")) pending = fn;
    else fn(arg);
    return (cz_thread_t *)arg;
}
__attribute__((weak)) void cz_thread_join(cz_thread_t *t)
{
    if (pending) {
        cz_thread_fn fn = pending;
        pending = NULL;
        fn(t);
    }
}
__attribute__((weak)) cz_thread_t *cz_proc_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio) { return cz_thread_create(name,fn,arg,stack,prio); }
__attribute__((weak)) cz_thread_t *cz_thread_self(void) { return NULL; }
__attribute__((weak)) int cz_thread_get_prio(cz_thread_t *t) { return CZ_PRIO_NORMAL; }
