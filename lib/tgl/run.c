/* One running sketch: program, GL context, frame timing and metrics. */
#include "run_priv.h"
#if defined(__CARDPUTER_OS__) && !defined(CZ_USER_LIB)
#include "../../gui/tinygl/gl_context.h"
#endif
#include <cz/board.h>
#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <stdio.h>
#include <string.h>

/* There is one V3D and one TinyGL vertex buffer: one sketch at a time. */
static bool in_use;

static const char stopped[] = "stopped";
static const char ended[] = "the sketch called exit()";
void tgl_exit(tgl_vm_t *vm) { tgl_trap(vm, ended); }
bool tgl_ended(const tgl_error_t *err) { return !strcmp(err->msg, ended); }
bool tgl_stopped(const tgl_error_t *err) { return !strcmp(err->msg, stopped); }

static int poll(tgl_vm_t *vm)
{
    tgl_run_t *r = vm->user;
    const u64 now = cz_time_us();
    if (now - r->polled < 1000) return 0;
    r->polled = now;
    if (now - r->call_start > (r->host.frame_limit_ms ? r->host.frame_limit_ms : 2000u) * 1000ull) {
        tgl_trap(vm, "this takes too long (endless loop?)");
        return 1;
    }
    if (r->host.poll && r->host.poll(r->host.user)) { tgl_trap(vm, stopped); return 1; }
    if (now - r->yielded > 5000 || cz_should_yield()) {
        cz_yield();
        r->yielded = cz_time_us();
        cz_gl_bind(r->gl);              /* another thread may have used TinyGL */
    }
    return 0;
}

static int call(tgl_run_t *r, int func, const tgl_cell_t *args, u32 n, tgl_error_t *err)
{
    r->call_start = r->polled = r->yielded = cz_time_us();
    r->in_begin = false;
    int rc = tgl_vm_call(&r->vm, func, args, n);
    if (!rc && r->in_begin) {
        r->vm.pc = r->prog->funcs[func].entry;
        tgl_trap(&r->vm, "glEnd is missing at the end of the frame");
        rc = -1;
    }
    if (rc) *err = r->vm.err;
    return rc;
}

tgl_run_t *tgl_run_open(const char *src, size_t len, int w, int h, const tgl_host_t *host, tgl_error_t *err)
{
    memset(err, 0, sizeof(*err));
    if (in_use) { strlcpy(err->msg, "another sketch is running", sizeof(err->msg)); return NULL; }
    in_use = true;
    tgl_run_t *r = cz_calloc(1, sizeof(*r));
    if (!r) goto memory;
    r->host = *host;
    r->opened = cz_time_us();
    r->w = w;
    r->h = h;
    r->seed = 1;
    r->m.qpu_permille = r->m.temp_mc = -1;
    r->prog = tgl_compile(src, len, err);
    if (!r->prog) { tgl_run_close(r); return NULL; }
    r->pixels = cz_calloc((size_t)w * (size_t)h, 2);
    r->vm.interpret = host->interpret;
    if (!r->pixels || tgl_vm_init(&r->vm, r->prog)) goto memory;
    r->vm.user = r;
    r->vm.poll = poll;
    r->gpu = cz_v3d_init() == 0;
#ifdef CZ_GL_KERNEL
    r->gl = r->gpu ? cz__gl_create_sketch(w, h) : cz_gl_create_recorder(w, h);
#else
    r->gl = r->gpu ? cz_gl_create(w, h) : cz_gl_create_recorder(w, h);
#endif
    if (!r->gl) goto memory;
    if (r->gpu) {
        cz_v3d_perf_enable(true);
        r->perf = true;
        if (cz_mbox_get_clock_rate(CZ_CLK_V3D, &r->v3d_hz)) r->v3d_hz = 0;
    }
    r->shown = r->pixels;
    r->m.gpu = r->gpu;
    r->m.native = r->vm.native;
    r->m.mem_bytes = r->vm.size;
    r->m.code_bytes = TGL_CODE_BYTES(r->prog) + r->vm.jit_bytes;
    if (!gl1_open(r)) goto memory;
    cz_gl_begin_frame(r->gl);
    gl1_begin_frame(r);
    if (r->prog->setup >= 0 && call(r, r->prog->setup, NULL, 0, err)) { tgl_run_close(r); return NULL; }
    gl1_drawn(r);
    r->second = cz_time_us();
    return r;
memory:
    strlcpy(err->msg, "out of memory", sizeof(err->msg));
    if (r) tgl_run_close(r); else in_use = false;
    return NULL;
}

void tgl_run_close(tgl_run_t *r)
{
    if (!r) return;
    tgl_compiler_close(r);
    tgl_run_direct(r, false);
    if (r->spare) {
        cz_gfx_direct_end();
        cz_display_wait_idle();
        cz_dma_free(r->spare);
    }
    if (r->perf) cz_v3d_perf_enable(false);
    gl1_close(r);
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
    if (r->fox_state) tgl_fox_gl_close(r);
#endif
    tgl_targets_close(r);
    tgl_glut_close(r);
    for (int i = 0; i < TGL_SHADERS; i++) sl_free(r->shaders[i]);
    cz_gl_destroy(r->gl);
    tgl_vm_free(&r->vm);
    tgl_prog_free(r->prog);
    cz_free(r->pixels);
    cz_free(r);
    in_use = false;
}

static void fill(tgl_run_t *r)
{
    const u16 c = tgl_clear565(r);
    for (int i = 0; i < r->w * r->h; i++) r->pixels[i] = c;
    r->shown = r->pixels;
}

static const sl_prog_t *own_shader(const tgl_run_t *r) { return r->shader >= CZ_V3D_FS_USER ? r->shaders[r->shader - CZ_V3D_FS_USER] : NULL; }

/* The picture of the sketch's shader without a V3D: coarser when it is long. */
static void shade_cpu(tgl_run_t *r, const sl_prog_t *p)
{
    int step = 1;
    while (step < 8 && (u64)p->cost * (u32)(r->w * r->h) > 60000000ull * (u32)(step * step)) step *= 2;
    if (!sl_draw(p, &r->uniforms[0].u, r->t, r->m.frames, &r->shown_bind, r->pixels, r->w, r->h, step)) fill(r);
    r->shown = r->pixels;
}

/* The whole picture through a shader: one of the driver's, as v3dbench draws
 * it, or the sketch's own. */
static int shade(tgl_run_t *r)
{
    const sl_prog_t *p = own_shader(r);
    u32 in[SL_MAX_INPUTS];
    if (p && p->lookups) {
        const int rc = tgl_shader_pass(r, p, &r->uniforms[0].u, &r->shown_bind, 0);
        return rc < 0 ? rc : 2;
    }
    if (p) {
        sl_inputs(p, &r->uniforms[0].u, r->t, r->m.frames, &r->shown_bind, r->w, r->h, in);
    }
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (!vb || cap < 6) return -CZ_ENOMEM;
    const float asp = (float)r->w / (float)r->h;
    for (int i = 0; i < 6; i++) {
        const bool right = i == 1 || i == 2 || i == 4, low = i == 2 || i >= 4;
        vb[i] = (cz_v3d_nv_vertex_t){ .xs = (i16)(right ? r->w * 16 : 0), .ys = (i16)(low ? r->h * 16 : 0),
                                      .zs = .5f, .rhw = 1, .r = right ? asp : -asp, .g = low ? -1.f : 1.f };
        if (p) { vb[i].r = right ? (float)r->w : 0; vb[i].g = low ? 0 : (float)r->h; }     /* gl_FragCoord */
    }
    cz_v3d_frame_t f = {
        .verts = vb, .count = 6, .mode = CZ_V3D_PRIM_TRIANGLES, .w = r->w, .h = r->h,
        .out_rgb565 = (u16 *)(uintptr_t)cz_gl_output(r->gl), .clear_rgb565 = tgl_clear565(r), .store_ms = true,
        .fs_id = p ? CZ_V3D_FS_USER : r->shader,
        .uniforms = p ? in : &r->uniforms[0].u,
        .num_uniforms = p ? p->inputs : r->shader == CZ_V3D_FS_RAYTRACE ? CZ_V3D_RT_UNIF_COUNT : CZ_V3D_RTH_UNIF_COUNT,
    };
    cz_v3d_lock();              /* the sketch's program with its frame, whoever else draws */
    int rc = p ? tgl_load_shader(p, false) : 0;
    if (!rc) rc = cz_v3d_submit_frame(&f, NULL);
    cz_v3d_unlock();
    return rc < 0 ? rc : 2;
}

static void measure(tgl_run_t *r, u64 now)
{
    tgl_metrics_t *m = &r->m;
    cz_v3d_stats_t st;
    if (r->gpu && m->bin_us && cz_v3d_last_stats(&st)) {        /* of the last pass */
        u32 ev[CZ_V3D_PERF_MAX], n[CZ_V3D_PERF_MAX];
        const int k = cz_v3d_perf_read(ev, n);
        /* event 13: idle cycles, summed over all QPUs */
        const cz_v3d_info_t *info = cz_v3d_get_info();
        const u64 all = (u64)st.render_us * (r->v3d_hz / 1000000u) * (info ? info->qpus_total : 0);
        for (int i = 0; i < k; i++)
            if (ev[i] == 13 && all) m->qpu_permille = n[i] >= all ? 0 : (i32)(1000 - (u64)n[i] * 1000 / all);
    }
    r->second_frames++;
    r->second_gpu += m->bin_us + m->render_us;
    const u64 dt = now - r->second;
    if (dt >= 1000000 || m->frames < 5) {       /* the first frames: a value soon */
        if (dt) {
            m->fps_x10 = (u32)(r->second_frames * 10000000ull / dt);
            m->v3d_permille = (u32)CZ_MIN(r->second_gpu * 1000ull / dt, 1000ull);
        }
        m->cpu_permille = (u32)CZ_MAX(cz_cpu_load(), 0);
    }
    if (dt >= 1000000) {
        r->second = now;
        r->second_frames = r->second_gpu = 0;
    }
    if (r->gpu && now >= r->temp_at) {          /* a mailbox call: rarely     */
        u32 t;
        m->temp_mc = cz_mbox_get_temperature(&t) ? -1 : (i32)t;
        r->temp_at = now + 2000000;
        /* the firmware moves this clock (250 to 300 MHz) with the load */
        if (cz_mbox_get_clock_rate(CZ_CLK_V3D, &r->v3d_hz)) r->v3d_hz = 0;
    }
}

int tgl_run_frame(tgl_run_t *r, float t, u32 keys, tgl_error_t *err)
{
    const u64 start = cz_time_us();
    if (r->frame_start) r->m.period_us = (u32)(start - r->frame_start);
    r->frame_start = start;
    r->dt = r->m.frames ? t - r->t : 0;
    r->t = t;
    r->keys = keys;
    r->shader = 0;
    r->passes = r->pass_us = r->pass_bin = r->pass_render = 0;
    cz_gl_begin_frame(r->gl);
    gl1_begin_frame(r);
    tgl_glut_frame(r);
    const tgl_cell_t arg = { .f = t };
    if (call(r, r->prog->draw, &arg, r->prog->draw_t, err)) return -1;
    const u64 drawn = cz_time_us();
    if (r->prog->glut && r->m.frames && !r->shader && !r->gl1.cleared && cz_gl_empty(r->gl)) {
        r->m.frames++;                  /* no callback drew: the picture stays */
        r->m.script_us = (u32)(drawn - start) - r->pass_us;
        r->m.bin_us = r->pass_bin;
        r->m.render_us = r->pass_render;
        r->m.gpu_us = r->pass_us;
        gl1_drawn(r);
        measure(r, drawn);
        return 0;
    }
    gl1_end_frame(r);
    int tris = cz_gl_end_frame(r->gl, NULL);
    if (r->direct && r->passes && !r->shader && tris > 0) tris = tgl_direct_plain(r, tris);     /* the next frame wants the V3D too */
    else if (r->direct && (r->shader || tris <= 0)) tgl_direct_pause(r);
    else if (r->direct) tris = tgl_direct_frame(r, tris);
    if (r->shader && r->gpu && tris >= 0) tris = shade(r);
    gl1_drawn(r);
    const bool chained = tgl_run_direct_active(r);
    const u64 done = cz_time_us();
    if (tris < 0) {
        err->line = err->col = 0;
        snprintf(err->msg, sizeof(err->msg), "the V3D did not finish the frame (%s, error %d)", cz_v3d_last_stage(), tris);
        return -1;
    }
    tgl_metrics_t *m = &r->m;
    cz_gl_frame_info_t f;
    cz_gl_frame_info(r->gl, &f);
    m->frames++;
    m->drawn++;
    m->script_us = (u32)(drawn - start) - r->pass_us;
    m->triangles = (u32)tris;
    m->vertices = f.num_verts;
    m->draws = f.num_draws;
    m->dropped = f.dropped;
    m->bin_us = r->pass_bin;
    m->render_us = r->pass_render;
    m->gpu_us = r->pass_us;
    cz_v3d_stats_t st;
    if (r->gpu && tris && !chained && cz_v3d_last_stats(&st)) {
        m->bin_us += st.bin_us;
        m->render_us += st.render_us;
        m->gpu_us += (u32)(done - drawn);
    }
    if (r->gpu && tris) {
        cz_gl_ctx_t *out = r->gl;
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
        if (r->fox_gl && r->fox_output) out = r->fox_output;
#endif
        if (!chained) r->shown = cz_gl_output(out);
    }
    else {
        const sl_prog_t *own = r->gpu ? NULL : own_shader(r);
        if (own) shade_cpu(r, own);
        else fill(r);                   /* nothing drawn: only the clear colour */
        if (!r->gpu && !own) tgl_wireframe(&f, r->pixels, r->w, r->h);
    }
    measure(r, done);
    return 0;
}

const u16 *tgl_run_pixels(tgl_run_t *r) { return r->shown; }

/* Two buffers: one goes to the panel (14 ms) while the V3D draws the other. */
bool tgl_run_show(tgl_run_t *r)
{
    const bool again = r->sent && r->shown == r->spare, chained = tgl_run_direct_active(r);
    if (again && r->sent == r->m.drawn && cz_gfx_direct_active()) return true;
    if (r->gpu && !chained && !r->no_spare && r->w == CZ_LCD_WIDTH && r->h == CZ_LCD_HEIGHT && (again || r->shown == cz_gl_output(r->gl))) {
        if (!r->spare) r->no_spare = !(r->spare = cz_dma_alloc((size_t)r->w * (size_t)r->h * 2, 64));
        if (r->spare && !cz_gfx_direct(r->shown)) {
            if (!again) r->spare = cz_gl_swap_output(r->gl, r->spare);
            r->sent = r->m.drawn;
            return true;
        }
    }
    cz_gfx_direct_end();
    return false;
}
void tgl_run_metrics(tgl_run_t *r, tgl_metrics_t *m) { *m = r->m; }
int tgl_run_fps(tgl_run_t *r) { return r->fps ? r->fps : r->glut.idle || r->glut.quick ? 60 : 30; }
