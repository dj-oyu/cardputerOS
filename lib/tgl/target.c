/* Pictures that a sketch's shader draws into and later ones read: tglTarget,
 * tglTexture, tglPass, tglTargetPixel.
 *
 * A sketch knows a target by a number of its own (1..TGL_TARGETS); the
 * driver's id stays here, and where the picture is in memory stays in the
 * driver.  A pass is over when tglPass() returns, also when the V3D hung and
 * was reset, so tgl_run_close() can free the targets. */
#include "natives.h"
#include <cz/kernel.h>
#include <cz/proc.h>
#include <string.h>

enum { NEAREST = 0x2600, LINEAR = 0x2601 };         /* GL_NEAREST, GL_LINEAR in glconst.h */

/* The driver keeps the programs it had last and knows them again: asking
 * each time costs a hash of the words, and nobody else's program is run by
 * mistake. */
int tgl_load_shader(const sl_prog_t *p, bool target)
{
    u32 words;
    const u64 *code = sl_code(p, target, &words);
    return cz_v3d_user_shader_tex(code, words, p->inputs, p->lookup, p->lookups);
}

static int sketch_pass(tgl_run_t *r, const sl_prog_t *p, const u32 *u, const sl_bind_t *bind, int target)
{
    cz_v3d_pass_t pass = { .target = target, .out_rgb565 = target ? NULL : (u16 *)(uintptr_t)cz_gl_output(r->gl), .w = r->w, .h = r->h };
    u32 w = (u32)r->w, h = (u32)r->h, in[SL_MAX_INPUTS];
    if (target) cz_v3d_tex_size(target, 0, &w, &h);
    sl_inputs(p, u, r->t, r->m.frames, bind, (int)w, (int)h, in);
    pass.uniforms = in;
    pass.num_uniforms = p->inputs;
    memcpy(pass.tex, bind->tex, sizeof(pass.tex));
    memcpy(pass.linear, bind->linear, sizeof(pass.linear));
    cz_v3d_lock();              /* an app may use the V3D too: this program with this pass */
    int rc = tgl_load_shader(p, target != 0);
    if (!rc) rc = cz_v3d_user_pass(&pass, NULL);
    cz_v3d_unlock();
    return rc;
}

int tgl_shader_pass(tgl_run_t *r, const sl_prog_t *p, const u32 *u, const sl_bind_t *bind, int target)
{
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
    if (!r->fox_trace && r->fox_gl) {
        int rc = tgl_fox_gl_pass(r, p, u, bind, target);
        cz_gl_bind(r->gl);
        return rc;
    }
    if (r->fox_trace) {
        if (r->fox_count >= FOX_PASSES) return -CZ_EINVAL;
        tgl_fox_pass_t *q = &r->fox_pass[r->fox_count++];
        *q = (tgl_fox_pass_t){0};
        for (int i = 0; i < TGL_SHADERS; ++i)
            if (r->shaders[i] == p) q->shader = i + 1;
        if (target) for (int i = 0; i < TGL_TARGETS; ++i)
            if (r->target[i] == target) q->target = i + 1;
        u64 start = cz_time_us();
        int rc = r->fox_gl ? tgl_fox_gl_pass(r, p, u, bind, target)
                           : sketch_pass(r, p, u, bind, target);
        q->us = (u32)(cz_time_us() - start);
        cz_v3d_stats_t st;
        if (!rc && cz_v3d_last_stats(&st)) {
            q->bin = st.bin_us;
            q->render = st.render_us;
        }
        cz_gl_bind(r->gl);
        return rc;
    }
#endif
    return sketch_pass(r, p, u, bind, target);
}

bool tgl_textures_there(tgl_vm_t *vm, const char *name, const sl_prog_t *p, int target)
{
    for (u32 i = 0; i < p->lookups; i++) {
        const int tex = RUN->bind.tex[p->lookup[i]];
        if (tex && tex != target) continue;
        tgl_trap(vm, tex ? "%s: the shader reads the target it draws into; use two and swap them" : "%s: the shader reads texture %d: tglTexture(%d, target, GL_NEAREST) is missing", name, p->lookup[i], p->lookup[i]);
        return false;
    }
    return true;
}

/* The driver's id, or 0 and an error. */
static int id_of(tgl_vm_t *vm, const char *name, i32 target)
{
    if (target >= 1 && target <= TGL_TARGETS && RUN->target[target - 1]) return RUN->target[target - 1];
    tgl_trap(vm, "%s: there is no target %d; tglTarget() makes one", name, (int)target);
    return 0;
}

N(tglTarget)
{
    int n = 0;
    while (n < TGL_TARGETS && RUN->target[n]) n++;
    if (n == TGL_TARGETS) { tgl_trap(vm, "tglTarget: at most %d targets; make them once, in setup()", TGL_TARGETS); return; }
    const int id = a[0].i > 0 && a[1].i > 0 ? cz_v3d_target_create(a[0].u, a[1].u) : -CZ_EINVAL;
    if (id == -CZ_EINVAL) tgl_trap(vm, "tglTarget: %d x %d is not possible: multiples of %d up to %d x %d", a[0].i, a[1].i, (int)CZ_V3D_TARGET_STEP, (int)CZ_V3D_TARGET_MAX_W, (int)CZ_V3D_TARGET_MAX_H);
    else if (id < 0) tgl_trap(vm, "tglTarget: out of memory");
    else { RUN->target[n] = id; ret->i = n + 1; }
}

N(tglTexture)
{
    if (a[0].u >= SL_UNITS) { tgl_trap(vm, "tglTexture: the units are 0 to %d", SL_UNITS - 1); return; }
    if (a[2].i != NEAREST && a[2].i != LINEAR) { tgl_trap(vm, "tglTexture: the filter is GL_NEAREST or GL_LINEAR"); return; }
    const int id = a[1].i ? id_of(vm, "tglTexture", a[1].i) : 0;
    if (a[1].i && !id) return;
    RUN->bind.tex[a[0].u] = id;
    RUN->bind.linear[a[0].u] = a[2].i == LINEAR;
}

N(tglPass)
{
    tgl_run_t *r = RUN;
    const u32 own = a[1].u - CZ_V3D_FS_USER;
    const sl_prog_t *p = own < TGL_SHADERS ? r->shaders[own] : NULL;
    if (r->in_begin) { tgl_trap(vm, "not allowed between glBegin and glEnd"); return; }
    const int target = id_of(vm, "tglPass", a[0].i);
    if (!target) return;
    if (!p) { tgl_trap(vm, "tglPass: there is no shader %d; tglFragmentShader() makes one", a[1].i); return; }
    if (a[3].u != p->uniforms) { tgl_trap(vm, "tglPass: shader %d declares %d floats of uniforms, count is %d", a[1].i, (int)p->uniforms, a[3].i); return; }
    tgl_cell_t u[SL_MAX_UNIFORMS];
    if (p->uniforms) {
        const void *q = tgl_mem(vm, a[2].u, p->uniforms * 4u);
        if (!q) return;
        memcpy(u, q, p->uniforms * 4u);
    }
    if (!tgl_finite(vm, u, (int)p->uniforms) || !tgl_textures_there(vm, "tglPass", p, target)) return;
    if (r->direct) tgl_direct_pause(r);         /* the DMA chain has the V3D  */
    const u64 start = cz_time_us();
    int rc = 0;
    if (r->gpu) {
        rc = tgl_shader_pass(r, p, &u[0].u, &r->bind, target);
        cz_v3d_stats_t st;
        if (!rc && cz_v3d_last_stats(&st)) { r->pass_bin += st.bin_us; r->pass_render += st.render_us; }
    } else if (!sl_draw_target(p, &u[0].u, r->t, r->m.frames, &r->bind, target)) rc = -CZ_ENOMEM;
    r->passes++;
    r->pass_us += (u32)(cz_time_us() - start);
    cz_gl_bind(r->gl);                          /* another thread may have used TinyGL */
    if (rc) tgl_trap(vm, "tglPass: the V3D did not finish (%s, error %d)", cz_v3d_last_stage(), rc);
}

N(tglTargetPixel)
{
    const int id = id_of(vm, "tglTargetPixel", a[0].i);
    u32 w, h;
    cz_v3d_tex_size(id, 0, &w, &h);
    if (!id) return;
    if (a[1].u >= w || a[2].u >= h) { tgl_trap(vm, "tglTargetPixel: %d, %d is outside of %d x %d", a[1].i, a[2].i, (int)w, (int)h); return; }
    ret->u = cz_v3d_tex_pixel(id, 0, a[1].u, a[2].u);
}

void tgl_targets_close(tgl_run_t *r)
{
    for (int i = 0; i < TGL_TARGETS; i++) if (r->target[i]) cz_v3d_tex_free(r->target[i]);
    memset(r->target, 0, sizeof(r->target));
}

/* A native layer can feed its rendered texture into the same compiler and
 * reference interpreter as tglPass, without a second GL context or VM. */
#include <cz/mem.h>
struct tgl_filter {
    void *preview;
    sl_prog_t *program;
    const char *source;
    size_t length;
    tgl_error_t *error;
    u32 frame;
};

static void compile_filter(void *arg)
{
    tgl_filter_t *f=arg;
    sl_prog_t *p=sl_compile(f->source,f->length,f->error);
    if(p && !sl_qpu(p,f->error)){sl_free(p);p=NULL;}
    f->program=p;
}

tgl_filter_t *tgl_filter_open(const char *source,size_t length,tgl_error_t *err)
{
    tgl_filter_t *f=cz_calloc(1,sizeof(*f));
    if(!f)return NULL;
    f->source=source;
    f->length=length;
    f->error=err;
    cz_thread_t *th=cz_proc_thread_create("filter",compile_filter,f,SL_STACK,cz_thread_get_prio(cz_thread_self()));
    if(th)cz_thread_join(th);
    if(!f->program){cz_free(f);return NULL;}
    f->source=NULL;
    f->error=NULL;
    return f;
}

void tgl_filter_close(tgl_filter_t *f)
{
    if(!f)return;
    cz_free(f->preview);
    sl_free(f->program);
    cz_free(f);
}

bool tgl_filter_draw(tgl_filter_t *f,bool gpu,int texture,int second,int target,const float *values,
                     u32 count,float time,u16 *pixels,int width,int height)
{
    const sl_prog_t *p=f->program;
    if(count!=p->uniforms || count>SL_MAX_UNIFORMS)return false;
    const sl_bind_t bind={.tex={texture,second},.linear={true,true}};
    for(u32 i=0;i<p->lookups;i++){
        int id=bind.tex[p->lookup[i]];
        if(id<=0 || id==target)return false;
    }
    if(target){
        u32 w=0,h=0;
        cz_v3d_tex_size(target,0,&w,&h);
        width=(int)w;height=(int)h;
    }else if(!pixels)return false;
    if(width<=0 || height<=0)return false;
    u32 u[SL_MAX_UNIFORMS],in[SL_MAX_INPUTS];
    memcpy(u,values,count*sizeof(float));
    const u32 frame=f->frame++;
    if(!gpu)return sl_filter_preview(p,u,time,frame,&bind,target,pixels,width,height,&f->preview);
    if(tgl_load_shader(p,target!=0))return false;
    sl_inputs(p,u,time,frame,&bind,width,height,in);
    cz_v3d_pass_t pass={.target=target,.out_rgb565=pixels,.w=width,.h=height,.uniforms=in,
                        .num_uniforms=p->inputs};
    memcpy(pass.tex,bind.tex,sizeof(pass.tex));
    memcpy(pass.linear,bind.linear,sizeof(pass.linear));
    return cz_v3d_user_pass(&pass,NULL)>=0;
}
