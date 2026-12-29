/* Compile GLSL, run the generated VC4 words on sixteen simulated lanes. */
#include "shader_native.h"
#include "../v3d/qpu_sim.h"
#include "v3d_qpu_sched.h"
#include <assert.h>
#include <stdlib.h>

static bool pack = true;
u32 cz_v3d_pack(u64 *code, u32 n) { return pack ? v3d_qpu_pack_program(code, n) : n; }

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
        if (!k) {
            assert(n.fs.words >= 6);
            assert(n.fs.code[n.fs.words-4] == v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT));
            assert(n.fs.code[n.fs.words-3] == v3d_qpu_write_tlb_color(QPU_SIG_PROG_END));
        }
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

static void material_sample(void *ctx, const float s[16], const float t[16],
                            const u32 params[2], u32 out[16])
{
    unsigned j = (*(unsigned *)ctx)++;
    assert(params[0] == 2*j && params[1] == 2*j+1);
    for (int i = 0; i < 16; ++i) {
        assert(s[i] == (j & 1 ? .75f : .25f) && t[i] == .5f);
        out[i] = 0xff00001c;
    }
}

static void cube_sample(void *ctx, const float s[16], const float t[16], const float r[16],
                        const uint32_t params[3], uint32_t out[16])
{
    assert(params[0] == 8 && params[1] == 9 && params[2] == 10);
    for (int i = 0; i < 16; ++i) {
        assert(s[i] == i / 16.f && t[i] == -.5f && r[i] == 1.f);
        out[i] = 0xff123456;
    }
    ++*(int *)ctx;
}

static void cube_lookup(void)
{
    sl_native_t n = {.vary=1};
    sl_stage_t stage = {0};
    sl_prog_t *p = compile("uniform samplerCube sky; varying float u;"
        "void main(){gl_FragColor=textureCube(sky, vec3(u,-2.,4.));}", &stage);
    assert(sl_native_fragment(p, &stage, (u8[]){0}, &n));
    assert(n.fs.count == 3 && n.fs.input[0] == SL_NATIVE_TEX0 &&
           n.fs.input[1] == SL_NATIVE_TEX1 && n.fs.input[2] == SL_NATIVE_CUBE_STRIDE);
    int calls = 0;
    qsim_t q = {.cube=cube_sample, .tmu_ctx=&calls, .unif=(u32[]){8,9,10}};
    for (int i = 0; i < 16; ++i) q.vary[0][i] = i / 4.f;
    run(&q, &n);
    assert(calls == 1 && q.color_mask == 0xffff);
    for (int i = 0; i < 16; ++i) assert(q.color[i] == 0xff123456);
    sl_free(p);
}

static void materials(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {.vary=2, .sprites=true};
    sl_prog_t *p = compile(
        "uniform sampler2D m0,m1,m2,m3,m4,m5,m6,m7;"
        "void main(){vec2 uv=gl_PointCoord; vec2 d=uv-0.5;"
        "if(dot(d,d)>0.25)discard; vec2 flip=vec2(1.0-uv.x,uv.y);"
        "float light=texture2D(m0,uv).r+texture2D(m1,flip).r+"
        "texture2D(m2,uv).r+texture2D(m3,flip).r+"
        "texture2D(m4,uv).r+texture2D(m5,flip).r+"
        "texture2D(m6,uv).r+texture2D(m7,flip).r;"
        "gl_FragColor=vec4(uv,light,1.0);}", &s);
    assert(sl_native_fragment(p, &s, NULL, &n) && n.fs.count == 16);
    u32 stream[16];
    unsigned calls = 0;
    qsim_t q = {.tmu=material_sample, .tmu_ctx=&calls, .unif=stream};
    for (int i = 0; i < 16; i++) {
        assert(n.fs.input[i] == SL_NATIVE_TEX0 + i);
        stream[i] = i;
        q.vary[0][i] = .25f;
        q.vary[1][i] = .5f;
    }
    run(&q, &n);
    assert(calls == 8 && q.color_mask == 0xffff);
    for (int i = 0; i < 16; ++i) assert(q.color[i] == 0xffe08040u || q.color[i] == 0xffe07f40u);
    sl_free(p);
}

/* Same dependent vector chain as webgltest sweep. Compare the complete
 * fragment program with and without scheduling on identical lane inputs. */
static void arithmetic(void)
{
    for (int count = 1; count <= 16; count *= 2) {
        char src[1024] = "precision mediump float; varying vec2 uv; uniform float gain;"
                         "void main(){vec3 a=vec3(uv,0.5);";
        for (int i = 0; i < count; ++i) strcat(src, "a=a*gain+vec3(.03125);");
        strcat(src, "gl_FragColor=vec4(a,1.);}");
        sl_stage_t s = {0};
        sl_prog_t *p = compile(src, &s);
        sl_native_t n = {.vary=2};
        u32 expected[16], original = 0;
        const u32 gain = 0x3f700000; /* .9375 */
        for (int pass = 0; pass < 2; ++pass) {
            pack = pass != 0;
            assert(sl_native_fragment(p, &s, (u8[]){0,1}, &n));
            assert(n.fs.count == 1 && n.fs.input[0] == 0);
            qsim_t q = {.unif=&gain};
            for (int i = 0; i < 16; ++i) {
                q.vary[0][i] = i / 16.f;
                q.vary[1][i] = (15-i) / 16.f;
            }
            run(&q, &n);
            assert(q.color_mask == 0xffff && q.depth_mask == 0xffff);
            if (!pass) {
                memcpy(expected, q.color, sizeof(expected));
                original = n.fs.words;
            } else {
                assert(!memcmp(expected, q.color, sizeof(expected)));
                printf("vec3 x%d: %u -> %u words\n", count, original, n.fs.words);
                assert(n.fs.words < original);
            }
        }
        sl_free(p);
    }
}

static void derivatives(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {.vary = 1};
    sl_prog_t *p = compile(
        "#extension GL_OES_standard_derivatives : enable\n"
        "precision mediump float; varying float v; void main() {"
        "float live=v*0.5; gl_FragColor=vec4(dFdx(v),dFdy(v),fwidth(v),live);}", &s);
    assert(sl_native_fragment(p, &s, (u8[]){0}, &n));
    qsim_t q = {0};
    for (int i = 0; i < 16; ++i)
        q.vary[0][i] = (i / 4 + 2 + (i & 1) * 2 - ((i & 2) >> 1)) / 8.f;
    run(&q, &n);
    for (int i = 0; i < 16; ++i) {
        assert((q.color[i] & 0xffffff) == 0x602040);
        assert((q.color[i] >> 24) == (u32)(q.vary[0][i] * 128.f + .5f));
    }
    sl_free(p);
}

static void unsigned_words(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {0};
    sl_prog_t *p = compile(
        "#version 300 es\nprecision highp float;precision highp int;uniform uint seed;out vec4 color;"
        "void main(){uint k=((seed>>31u)<<23u);"
        "color=vec4(uintBitsToFloat(0x3f000000u|k),uintBitsToFloat((seed+1u)^0x3f800000u),"
        "uintBitsToFloat((seed-0xc07fffffu)&0x7fffffffu),1.);}", &s);
    assert(sl_native_fragment(p, &s, NULL, &n) && n.fs.count == 1);
    const u32 seed = 0xffffffffu;
    qsim_t q = {.unif = &seed};
    run(&q, &n);
    for (int i = 0; i < 16; ++i) assert(q.color[i] == 0xffffffffu);
    sl_free(p);

    s = (sl_stage_t){0};
    p = compile("#version 300 es\nprecision highp float;uniform uint x,y;out vec4 color;"
                "void main(){color=vec4(uintBitsToFloat(x/y));}", &s);
    assert(!sl_native_fragment(p, &s, NULL, &n));
    sl_free(p);
}

static void unsigned_math(void)
{
    sl_stage_t stage = {0};
    sl_native_t native = {0};
    sl_prog_t *probe = compile(
        "#version 300 es\nprecision highp float;precision highp int;uniform uint seed;out vec4 color;"
        "void main(){uint q=seed/3u;uint r=seed%7u;uint p=seed*seed;"
        "color=vec4(float(q==0x55555555u),float(r==3u),float(p==1u && q<seed),1.);}", &stage);
    assert(sl_native_fragment(probe, &stage, NULL, &native) && native.fs.count == 1);
    const u32 seed = 0xffffffffu;
    qsim_t sim = {.unif=&seed};
    run(&sim, &native);
    for (int i=0; i<16; ++i) assert(sim.color[i] == 0xffffffffu);
    printf("uint arithmetic: %u words\n", native.fs.words);
    sl_free(probe);

    static const u32 divisors[] = {1, 2, 3, 7, 13, 65535, 65536, 0x80000001u, 0xffffffffu};
    u32 x = 0xffffffffu;
    for (u32 i = 0; i < sizeof(divisors)/sizeof(*divisors); ++i) {
        u32 d = divisors[i];
        char src[512];
        snprintf(src, sizeof(src),
            "#version 300 es\nprecision highp float;precision highp int;"
            "uniform uint x,y,product,quotient,rest;out vec4 color;"
            "void main(){color=vec4(float(x*y==product),float(x/%uu==quotient),"
            "float(x%%%uu==rest),float(x<y));}", d, d);
        sl_stage_t s = {0};
        sl_native_t n = {0};
        sl_prog_t *p = compile(src, &s);
        assert(sl_native_fragment(p,&s,NULL,&n) && n.fs.count == 5);
        for (int j=0; j<128; ++j) {
            u32 y = x * 1664525u + 1013904223u;
            u32 v[] = {x,y,x*y,x/d,x%d}, words[5];
            for (int k=0; k<5; ++k) words[k] = v[n.fs.input[k]];
            qsim_t q = {.unif=words};
            run(&q, &n);
            for (int l=0; l<16; ++l) assert(q.color[l] == (x<y ? 0xffffffffu : 0xffffffu));
            x = y;
        }
        sl_free(p);
    }
}

#include "volume.inc"

int main(void)
{
    volume();
    arithmetic();
    cube_lookup();
    materials();
    bench_cases();
    derivatives();
    unsigned_words();
    unsigned_math();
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
