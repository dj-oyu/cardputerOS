/* Compile GLSL, run the generated VC4 words on sixteen simulated lanes. */
#include "shader_native.h"
#include "../v3d/qpu_sim.h"
#include <assert.h>
#include <stdlib.h>

static void sample(void *ctx, const float s[16], const float t[16], const uint32_t p[2], uint32_t out[16])
{
    assert(p[0] == 17 && p[1] == 42);
    for (int i = 0; i < 16; i++) {
        assert(s[i] == i / 16.f && t[i] == .25f);
        out[i] = 0xff00ff00;
    }
    (*(int *)ctx)++;
}

static sl_prog_t *compile(const char *src, sl_stage_t *s)
{
    tgl_error_t err;
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, s);
    if (!p) { fprintf(stderr, "%s\n", err.msg); abort(); }
    return p;
}

static void run(qsim_t *q, const sl_native_t *n)
{
    q->code = n->fs.code;
    q->words = n->fs.words;
    q->unif_words = n->fs.count;
    if (qsim_run(q, 1000000)) { fprintf(stderr, "%s\n", q->err); abort(); }
}

static void bench_cases(void)
{
    static const char *body[] = {
        "gl_FragColor=vec4(1.0,0.0,0.0,1.0);",
        "gl_FragColor=vec4(rgb*gain+vec3(uv.x,uv.y,0.0)*0.25,1.0);",
        "gl_FragColor=texture2D(atlas,uv);",
        "if(uv.x<gain) discard;gl_FragColor=vec4(0.0,1.0,0.0,1.0);"
    };
    for (int k = 0; k < 4; k++) {
        char src[384];
        snprintf(src, sizeof(src),
                 "precision mediump float;varying vec3 rgb;varying vec2 uv;"
                 "uniform float gain;uniform sampler2D atlas;void main(){%s}", body[k]);
        sl_stage_t s = {0};
        sl_prog_t *p = compile(src, &s);
        sl_native_t n = {.vary = 5};
        assert(sl_native_fragment(p, &s, (u8[]){2,3,4,0,1}, &n));
        u32 inputs[SL_NATIVE_INPUTS];
        for (u32 j = 0; j < n.fs.count; j++) {
            u16 id = n.fs.input[j];
            assert(!id || id == SL_NATIVE_TEX0 || id == SL_NATIVE_TEX1);
            inputs[j] = id == SL_NATIVE_TEX0 ? 17 : id == SL_NATIVE_TEX1 ? 42 : 0x3f000000u;
        }
        int calls = 0;
        qsim_t q = {.tmu = sample, .tmu_ctx = &calls, .unif = inputs};
        for (int i = 0; i < 16; i++) {
            q.vary[0][i] = i / 16.f;
            q.vary[1][i] = .25f;
            q.vary[2][i] = .125f;
            q.vary[3][i] = .375f;
            q.vary[4][i] = .5f;
        }
        run(&q, &n);
        assert(calls == (k == 2));
        assert(q.color_mask == (k == 3 ? 0xff00 : 0xffff) && q.depth_mask == q.color_mask);
        for (int i = k == 3 ? 8 : 0; i < 16; i++) {
            u32 expected = k == 0 ? 0xff0000ffu : k == 1 ? 0xff404010u + i * 4 : 0xff00ff00u;
            assert(q.color[i] == expected);
        }
        sl_free(p);
    }
}

int main(void)
{
    bench_cases();
    sl_native_t n = {.vary = 4};
    sl_stage_t s = {0};
    sl_prog_t *p = compile(
        "precision mediump float; varying float mask; varying vec2 uv;"
        "uniform sampler2D image; uniform float cutoff;"
        "void main(){if(mask<cutoff)discard; gl_FragColor=texture2D(image,uv)*vec4(1.,uv.y,1.,1.);}", &s);
    const u8 from[] = {3, 0, 2};  /* varying 1 is unused */
    assert(sl_native_fragment(p, &s, from, &n));
    assert(n.fs.count == 3 && n.fs.input[0] == 0 &&
           n.fs.input[1] == SL_NATIVE_TEX0 && n.fs.input[2] == SL_NATIVE_TEX1);
    int calls = 0;
    const u32 uniforms[] = {0x3f000000u, 17, 42};
    qsim_t q = {.tmu = sample, .tmu_ctx = &calls, .payload = 1, .unif = uniforms};
    for (int i = 0; i < 16; i++) {
        q.vary[0][i] = i / 32.f;
        q.vary[1][i] = 10.f;
        q.vary_c[2][i] = .25f;
        q.vary[3][i] = i / 32.f;
        q.w[i] = 2.f;
    }
    run(&q, &n);
    assert(calls == 1 && q.depth_mask == 0xff00 && q.color_mask == q.depth_mask);
    for (int i = 8; i < 16; i++) assert(q.color[i] == 0xff004000u);
    assert(!sl_native_fragment(p, &s, (u8[]){3,0,4}, &n) && !n.fs.words);
    sl_free(p);

    p = compile("precision mediump float; varying float v; void main(){"
                "float r=v; for(int i=0;i<6;i++){r=r*.5;}gl_FragColor=vec4(r,0.,0.,1.);}", &s);
    n.vary = 1;
    assert(sl_native_fragment(p, &s, (u8[]){0}, &n));
    q = (qsim_t){0};
    for (int i = 0; i < 16; i++) q.vary[0][i] = 32.f;
    run(&q, &n);
    assert(q.color_mask == 0xffff && q.depth_mask == 0xffff);
    for (int i = 0; i < 16; i++) assert(q.color[i] == 0xff00007fu);
    sl_free(p);
    puts("native FS: varying order, perspective, TMU, discard, depth, uniforms, loops OK");
}
