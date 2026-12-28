/* Test the real stage compiler, scalar IR and interpolant layout without
 * requiring a GL context. No GPU or display driver is active here. */
#include "shader_eval.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static sl_prog_t *compile(const char *src, sl_stage_t *stage)
{
    tgl_error_t err;
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, stage);
    if (!p) {
        fprintf(stderr, "%d:%d %s\n%s\n", err.line, err.col, err.msg, src);
        abort();
    }
    return p;
}

static void sample(void *ctx, unsigned unit, float s, float t, float rgba[4])
{
    assert(unit == 0 && s == .25f && t == .75f);
    (*(int *)ctx)++;
    memcpy(rgba, (float[]){1,.25f,0,1}, 4 * sizeof(float));
}

static void stages(void)
{
    sl_stage_t vs = {.vertex = true}, fs = {0};
    sl_prog_t *v = compile(
        "attribute vec3 a; uniform vec2 offset; varying vec2 uv; varying float z;"
        "void main(){uv=a.xy; z=a.z; gl_Position=vec4(a.xy+offset,a.z,1.);}", &vs);
    sl_prog_t *f = compile(
        "precision highp float; varying vec2 uv; varying float z; uniform sampler2D t;"
        "void main(){if(z<0.)discard; gl_FragColor=texture2D(t,uv)*gl_FragCoord;}", &fs);
    assert(vs.attr_slots == 3 && vs.vary_slots == 3 && fs.vary_slots == 3 && fs.nsampler == 1);
    u32 u[SL_MAX_UNIFORMS] = {0};
    memcpy(u, (float[]){1,2}, 2 * sizeof(float));
    sl_eval_t args = {.uniforms = u, .scratch = malloc(v->nv * sizeof(u32)),
                      .input = (float[]){.25f,.75f,.125f}};
    float out[4], vary[32];
    bool dead = true;
    assert(sl_eval_stage(v, &vs, &args, out, vary, &dead) && !dead);
    assert(!memcmp(out, (float[]){1.25f,2.75f,.125f,1}, sizeof(out)));
    assert(!memcmp(vary, args.input, 3 * sizeof(float)));
    free(args.scratch);
    sl_free(v);

    int n = 0;
    args = (sl_eval_t){.scratch = malloc(f->nv * sizeof(u32)), .input = vary,
                       .ctx = &n, .x = .25f, .y = .5f, .z = .25f, .w = .75f};
    assert(!sl_eval_stage(f, &fs, &args, out, NULL, &dead)); /* missing sampler */
    args.sample = sample;
    assert(sl_eval_stage(f, &fs, &args, out, NULL, &dead) && !dead);
    assert(n == 1 && out[0] == .25f && fabsf(out[1] - .125f) < .002f &&
           out[2] == 0 && out[3] == .75f);
    vary[2] = -1;
    assert(sl_eval_stage(f, &fs, &args, out, NULL, &dead) && dead);
    vary[2] = 1;
    assert(sl_eval_stage(f, &fs, &args, out, NULL, &dead) && !dead);
    free(args.scratch);
    sl_free(f);
}

static void loops(void)
{
    sl_stage_t fs = {0};
    sl_prog_t *p = compile(
        "precision mediump float; varying float x; void main(){float r=x;"
        "for(int i=0;i<200;i++){r=r*.5+x;} gl_FragColor=vec4(r);}", &fs);
    sl_eval_t args = {.scratch = malloc(p->nv * sizeof(u32)), .input = (float[]){.25f}};
    float out[4];
    assert(sl_eval_stage(p, &fs, &args, out, NULL, NULL));
    assert(fabsf(out[0] - .5f) < .001f);
    free(args.scratch);
    sl_free(p);
}

int main(void)
{
    stages();
    loops();
    puts("WebGL stages: arithmetic, uniforms, varyings, sample, discard and loop OK");
}
