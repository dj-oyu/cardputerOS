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
    memcpy(rgba, (float[]){-2,.25f,3,1.f/1024}, 4 * sizeof(float));
}

static void lod_sample(void *ctx, unsigned sampler, float x, float y, float z, float lod, float out[4])
{
    assert(sampler < 2 && x == .5f && y == .5f && z == (sampler ? 1.f : 0.f));
    assert(lod == 1.5f);
    ++*(int *)ctx;
    memcpy(out, (float[]){1,2,3,4}, sizeof(float)*4);
}

static void volume_gradient(void *ctx, unsigned unit, float x, float y, float z, float lod, float out[4])
{
    assert(unit < 2 && lod == (unit ? 1.f : 3.f));
    ++*(int *)ctx;
    memcpy(out, (float[]){0,0,0,1}, 4*sizeof(float));
}

static void texture_lod_test(void)
{
    sl_stage_t fs = {0};
    sl_prog_t *p = compile("#version 300 es\nprecision highp float; uniform sampler3D vol;"
        "uniform sampler2DArray layers; uniform float lod; out vec4 color;"
        "void main(){color=textureLod(vol,vec3(.5,.5,0.),lod)+"
        "textureLod(layers,vec3(.5,.5,1.),lod);}", &fs);
    int n = 0;
    u32 uniform;
    memcpy(&uniform, (float[]){1.5f}, 4);
    sl_eval_t a = {.scratch=calloc(p->nv,4), .uniforms=&uniform, .ctx=&n, .sample_lod=lod_sample};
    float out[4];
    assert(sl_eval_stage(p, &fs, &a, out, NULL, NULL) && n == 2 && out[3] == 8);
    free(a.scratch);
    sl_free(p);

    fs = (sl_stage_t){0};
    p = compile("#version 300 es\nprecision highp float; uniform sampler3D vol;"
        "uniform sampler2DArray layers;out vec4 color;void main(){"
        "vec3 xyz=vec3(gl_FragCoord.xy,gl_FragCoord.x);"
        "color=texture(vol,xyz)+texture(layers,xyz);}", &fs);
    n = 0;
    sl_eval_t lanes[3] = {0};
    for (int j = 0; j < 3; ++j)
        lanes[j] = (sl_eval_t){.scratch=calloc(p->nv,4), .ctx=&n, .sample_lod=volume_gradient,
                               .size={{0,2},{2,2}}, .depth={8,0}, .x=j==1, .y=j==2};
    lanes[0].neighbors = lanes + 1;
    assert(fs.derivatives && sl_eval_stage(p, &fs, lanes, out, NULL, NULL) && n == 6);
    for (int j = 0; j < 3; ++j) free(lanes[j].scratch);
    sl_free(p);
}

static void es300(void)
{
    sl_stage_t vs = {.vertex=true}, fs = {0};
    sl_prog_t *p = compile("#version 300 es\n"
        "layout(location=2) in mat4 model; in vec4 p; out vec2 uv;"
        "layout(std140) uniform Camera { mat3 rotation; float scale; vec2 offset[2]; } cam;"
        "uniform uint bias; void main(){ uv=cam.offset[1];"
        "gl_Position=model*vec4(cam.rotation*p.xyz*cam.scale,p.w+float(bias+1u)); }", &vs);
    assert(vs.attr_slots == 20 && vs.attr[0].location_plus_one == 3 && vs.attr[1].offset == 16);
    assert(vs.nblock == 1 && vs.block[0].words == 24 && vs.uniform[1].block_word == 12 &&
           vs.uniform[2].block_word == 16 && vs.uniform[3].type == 0x1405);
    u32 u[SL_MAX_UNIFORMS] = {0};
    memcpy(u, (float[]){1,0,0,0,1,0,0,0,1,2,0,0,3,4,5}, 15 * sizeof(float));
    u[14] = 5; /* uint slot */
    sl_eval_t args = {.uniforms=u, .scratch=malloc(p->nv*sizeof(u32)),
        .input=(float[]){1,0,0,0, 0,1,0,0, 0,0,1,0, 1,2,3,1, 1,2,3,1}};
    float pos[4], vary[32];
    assert(sl_eval_stage(p, &vs, &args, pos, vary, NULL));
    assert(!memcmp(pos, (float[]){9,18,27,7}, sizeof(pos)) && vary[0] == 3 && vary[1] == 4);
    free(args.scratch);
    sl_free(p);
    p = compile("#version 300 es\nprecision highp float; in vec2 uv; layout(location=0) out vec4 color;"
                "uniform sampler3D tex; uniform sampler2DArray stack;"
                "layout(std140) uniform Params { float depth; };"
                "void main(){color=texture(tex,vec3(uv,depth))+texture(stack,vec3(uv,0.));}", &fs);
    assert(fs.volume_mask == 1 && fs.array_mask == 2 && fs.block[0].words == 4);
    sl_free(p);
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
    assert(n == 1 && out[0] == -.5f && out[1] == .125f &&
           out[2] == .75f && out[3] == .75f/1024);
    vary[2] = -1;
    assert(sl_eval_stage(f, &fs, &args, out, NULL, &dead) && dead);
    vary[2] = 1;
    assert(sl_eval_stage(f, &fs, &args, out, NULL, &dead) && !dead);
    free(args.scratch);
    sl_free(f);
}

static void reject(const char *src, bool vertex, const char *reason)
{
    sl_stage_t stage = {.vertex = vertex};
    tgl_error_t err;
    assert(!sl_compile_stage(src, strlen(src), &err, &stage));
    assert(strstr(err.msg, reason));
}

static void unsigned_words(void)
{
    sl_stage_t fs = {0};
    sl_prog_t *f = compile("#version 300 es\nprecision highp float;"
        "uniform uvec2 inputWords;layout(std140) uniform Extra{uint shift;};out vec4 color;"
        "void main(){uint x=inputWords.x;uint y=inputWords.y;"
        "uint a=((x*y)+0xffffffffu)^(~x>>shift);"
        "uint b=(x/y)+(x%y)+(x<<int(shift));"
        "uint c=(x<y?1u:0u)|(x>=y?2u:0u)|(x==y?4u:0u)|(x!=y?8u:0u);"
        "uint d=clamp(x,1u,4294967294u)-max(7u,y);"
        "color=uintBitsToFloat(uvec4(a,b,c,d));}", &fs);
    assert(fs.integer_ops && fs.uniform[0].type == 0x8dc6 && fs.uniform[1].type == 0x1405);
    u32 u[3] = {0};
    sl_eval_t a = {.uniforms=u, .scratch=malloc(f->nv*sizeof(u32))};
    for (unsigned i = 0; i < 512; ++i) {
        u32 x = u[0] = i == 0 ? ~0u : i == 1 ? 0 : i * 0x9e3779b9u;
        u32 y = u[1] = i % 8 == 0 ? x : (i * 0x7fee1221u) | 1u;
        u32 shift = u[2] = i & 31;
        u32 expected[] = {(x*y-1)^(~x>>shift), x/y+x%y+(x<<shift),
            (x<y ? 1u : 2u) | (x==y ? 4u : 8u),
            (x == 0 ? 1 : x == ~0u ? x-1 : x) - (y > 7 ? y : 7)};
        float result[4];
        assert(sl_eval_stage(f, &fs, &a, result, NULL, NULL));
        assert(!memcmp(result, expected, sizeof expected));
    }
    free(a.scratch);
    sl_free(f);
    reject("uniform uint x;void main(){gl_FragColor=vec4(x+1.);}", false, "incompatible uint");
    reject("void main(){gl_FragColor=vec4(4294967296u);}", false, "invalid uint");
}

static void wide_uniforms(void)
{
    sl_stage_t vs = {.vertex=true};
    sl_prog_t *v = compile("uniform vec4 bank[128]; attribute float idx;"
                           "void main(){gl_Position=bank[int(idx)];}", &vs);
    assert(v->uniforms == 512 && v->inputs == 0 && vs.uniform[0].count == 128);
    u32 u[SL_VERTEX_UNIFORMS];
    for (int i = 0; i < 512; ++i) {
        float f = (float)i;
        memcpy(u + i, &f, sizeof f);
    }
    float idx = 0, pos[4];
    sl_eval_t args = {.uniforms=u, .input=&idx, .scratch=malloc(v->nv*sizeof(u32))};
    for (int i = 0; i < 128; ++i) {
        idx = (float)i;
        assert(sl_eval_stage(v, &vs, &args, pos, NULL, NULL));
        for (int j = 0; j < 4; ++j) assert(pos[j] == 4*i+j);
    }
    free(args.scratch);
    sl_free(v);
    v = compile("uniform float a[512];void main(){gl_Position=vec4(a[511]);}", &vs);
    assert(v->uniforms == 512);
    sl_free(v);
    reject("uniform vec4 a[129];", true, "512 floats");
    reject("uniform vec4 a[17];", false, "64 floats");
    reject("uniform mat4 a[32];uniform float b;", true, "512 floats");
}

static void arrays(void)
{
    sl_stage_t vs = {.vertex = true}, fs = {0};
    sl_prog_t *v = compile(
        "uniform vec2 uv[2]; uniform float bias[1], tail; varying vec2 pair[2];"
        "varying float one[1], k; void main(){"
        "for(int i=0;i<2;i++){pair[i]=uv[i];} one[0]=bias[0]; k=tail;"
        "gl_Position=vec4(0.,0.,0.,1.);}", &vs);
    sl_prog_t *f = compile(
        "varying vec2 pair[2]; varying float one[1], k;"
        "void main(){gl_FragColor=vec4(pair[1].yx,pair[0].y+one[0],k);}", &fs);
    assert(vs.nuniform == 3 && vs.uniform[0].is_array && vs.uniform[0].count == 2);
    assert(vs.uniform[1].is_array && vs.uniform[1].count == 1 && vs.uniform[1].offset == 4);
    assert(!vs.uniform[2].is_array && vs.uniform[2].count == 1 && vs.uniform[2].offset == 5);
    assert(vs.nvary == 3 && vs.vary_slots == 6 && fs.vary_slots == 6);
    assert(vs.vary[0].count == 2 && fs.vary[0].count == 2);
    assert(vs.vary[1].is_array && fs.vary[1].is_array && !fs.vary[2].is_array);
    const float values[] = {1, 2, 3, 4, 5, 6};
    u32 u[SL_MAX_UNIFORMS] = {0};
    memcpy(u, values, sizeof(values));
    float out[4], vary[6];
    sl_eval_t args = {.uniforms = u, .scratch = malloc((v->nv + f->nv) * sizeof(u32))};
    assert(sl_eval_stage(v, &vs, &args, out, vary, NULL));
    assert(!memcmp(vary, values, sizeof(values)));
    args.input = vary;
    assert(sl_eval_stage(f, &fs, &args, out, NULL, NULL));
    assert(!memcmp(out, (float[]){4,3,7,6}, sizeof(out)));
    free(args.scratch);
    sl_free(v);
    sl_free(f);

    v = compile("varying vec4 a[8]; void main(){a[7]=vec4(1.); gl_Position=a[7];}", &vs);
    assert(vs.vary_slots == 32);
    sl_free(v);
    v = compile("attribute mat2 a; attribute mat3 b;"
                "void main(){gl_Position=vec4(b*vec3(a*vec2(1.),1.),1.);}", &vs);
    assert(vs.attr_slots == 13 && vs.attr[1].offset == 4 && vs.attr[1].type == 0x8b5b);
    sl_free(v);
    reject("layout(location=6) in mat3 a;", true, "location");
    reject("layout(location=4) out vec4 color;", false, "fragment output");
    reject("layout(location=1) out vec4 a; layout(location=1) out vec4 b;", false, "duplicate");
    reject("out vec4 a;out vec4 b;out vec4 c;out vec4 d;out vec4 e;", false, "fragment output");
    reject("uniform Block{float x;float x;};", false, "duplicate uniform block member");
    reject("attribute vec4 a[1];", true, "attribute cannot");
    reject("varying vec4 a[];", true, "needs a size");
    reject("varying vec4 a[0];", true, "elements");
    reject("varying vec4 a[8], b;", false, "too many");
    reject("varying vec4 a[2];void main(){gl_FragColor=a[2];}", false, "outside");
    reject("varying vec4 a[1];void main(){a[0]=vec4(0.);gl_FragColor=a[0];}", false, "cannot be changed");
}

static void sample_array(void *ctx, unsigned slot, float s, float t, float rgba[4])
{
    assert(slot >= 1 && slot <= 3 && s == .25f && t == .75f);
    *(unsigned *)ctx |= 1u << slot;
    memcpy(rgba, (float[]){slot,0,0,1}, 4*sizeof(float));
}

static void sampler_arrays(void)
{
    sl_stage_t fs = {0};
    sl_prog_t *p = compile("uniform sampler2D atlas, images[3]; uniform samplerCube sky[2];"
        "void main(){vec4 v=texture2D(images[2],vec2(.25,.75));"
        "for(int i=0;i<3;i++){v+=texture2D(images[i],vec2(.25,.75));}gl_FragColor=v;}", &fs);
    assert(fs.nsampler == 6 && fs.cube_mask == 48 && fs.uniform[1].is_array &&
           fs.uniform[1].offset == 1 && fs.uniform[1].count == 3);
    unsigned mask = 0;
    sl_eval_t a = {.scratch=malloc(p->nv*sizeof(u32)), .ctx=&mask, .sample=sample_array};
    float out[4];
    assert(sl_eval_stage(p, &fs, &a, out, NULL, NULL));
    assert(mask == 14 && out[0] == 9 && out[3] == 4);
    free(a.scratch);
    sl_free(p);
    reject("uniform sampler2D a,b[8];", false, "at most 8");
    reject("uniform sampler2D a[2];void main(){gl_FragColor=texture2D(a[2],vec2(0.));}", false, "outside");
    reject("uniform sampler2D a[2];uniform int i;void main(){gl_FragColor=texture2D(a[i],vec2(0.));}",
           false, "which texture");
}

static void mrt(void)
{
    sl_stage_t fs = {0};
    sl_prog_t *p = compile("#version 300 es\nprecision highp float;in vec2 uv;"
        "layout(location=3) out vec4 b;layout(location=0) out vec4 a;layout(location=2) out vec4 c;"
        "void main(){a=vec4(uv,0.,1.);b=vec4(uv+vec2(1.),1.,1.);c=vec4(uv*2.,1.,.5);}", &fs);
    assert(fs.color_mask == 13);
    sl_eval_t args = {.input=(float[]){.25f,.75f}, .scratch=malloc(p->nv*sizeof(u32))};
    float out[4], colors[16] = {0};
    assert(sl_eval_stage(p, &fs, &args, out, colors, NULL));
    assert(out[1] == .75f && colors[8] == .5f && colors[11] == .5f && colors[13] == 1.75f);
    free(args.scratch);
    sl_free(p);
}

static void sprites(void)
{
    sl_stage_t vs = {.vertex = true}, fs = {0};
    sl_prog_t *v = compile("attribute float w; void main(){gl_Position=vec4(1.);"
                           "gl_PointSize=24./w;}", &vs);
    float size = 0, out[4];
    sl_eval_t a = {.scratch = malloc(v->nv * sizeof(u32)), .input = (float[]){2},
                   .point_size = &size};
    assert(sl_eval_stage(v, &vs, &a, out, NULL, NULL) && fabsf(size-12) < .01f);
    free(a.scratch);
    sl_free(v);

    sl_prog_t *f = compile("varying vec4 x[8]; uniform sampler2D a,b,c,d,e,f,g,h;"
                           "void main(){gl_FragColor=vec4(gl_PointCoord,x[7].w,"
                           "float(textureSize(h,0).x));}", &fs);
    assert(fs.point_coord && fs.nsampler == 8 && fs.vary_slots == 32);
    a = (sl_eval_t){.scratch = malloc(f->nv * sizeof(u32)), .point_coord = {.25f,.75f},
                    .input = (float[32]){[31]=.5f}, .size = {[7]={16,4}}};
    assert(sl_eval_stage(f, &fs, &a, out, NULL, NULL));
    assert(!memcmp(out, (float[]){.25f,.75f,.5f,16}, sizeof(out)));
    free(a.scratch);
    sl_free(f);
    reject("uniform sampler2D a,b,c,d,e,f,g,h,i;", false, "at most 8");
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

static void cache_test(void)
{
    const char *src = "void main(){gl_FragColor=vec4(.5);}";
    sl_cache_reset();
    tgl_error_t err;
    sl_stage_t fs = {0}, copy = {0}, vs = {.vertex=true};
    assert(!sl_cached_stage(src, strlen(src), &fs));
    sl_prog_t *a = compile(src, &fs);
    assert(!sl_cached_stage(src, strlen(src), &vs));
    assert(!sl_cached_stage(src, strlen(src)-1, &copy));
    sl_prog_t *b = sl_cached_stage(src, strlen(src), &copy);
    assert(b);
    assert(!memcmp(&fs, &copy, sizeof(fs)) && a->raw != b->raw);
    sl_free(a);
    sl_free(b);
    assert(!sl_compile_stage(src, strlen(src), &err, &vs));
    assert(!sl_compile_stage(src, strlen(src), &err, &vs));
    a = sl_compile_qpu(src, strlen(src), &err, false);
    b = sl_compile_qpu(src, strlen(src), &err, true);
    assert(a && b && a->words && a->words == b->words && a->code != b->code);
    assert(!memcmp(a->code, b->code, a->words * sizeof(u64)));
    u32 h, m, bytes;
    sl_cache_stats(&h, &m, &bytes);
    assert(h == 2 && m == 4 && bytes > 0);
    for (int i = 0; i < 40; ++i) {
        char text[96];
        snprintf(text, sizeof(text), "void main(){gl_FragColor=vec4(.%02d);}", i);
        sl_free(compile(text, &fs));
    }
    sl_free(compile(src, &fs));
    sl_cache_stats(&h, &m, &bytes);
    assert(h == 2 && m == 45 && bytes <= 4 * 1024 * 1024);
    sl_cache_reset();
    sl_cache_stats(&h, &m, &bytes);
    assert(!h && !m && !bytes && !memcmp(a->code, b->code, a->words * sizeof(u64)));
    sl_free(a);
    sl_free(b);

    /* A failed clone must free partial arrays and fall back to compilation. */
    extern long shim_fail, shim_blocks;
    long baseline = shim_blocks;
    sl_free(compile(src, &fs));
    long live = shim_blocks;
    for (int i = 0; i < 4; ++i) {
        shim_fail = i;
        sl_free(compile(src, &fs));
        assert(shim_fail == -1 && shim_blocks == live);
    }
    sl_cache_reset();
    assert(shim_blocks == baseline);
}

/* Use the actual linked scalar IR and padded attribute records. */
typedef struct { sl_stage_t layout; sl_prog_t *program; } test_stage;
typedef struct {
    struct { test_stage *stage; } vs;
    u32 values[2][SL_MAX_UNIFORMS];
} sg_binary;
typedef struct {
    bool bounded, layer, batch_pixels;
    int w, h, x, y, left, top, right, bottom, layer_top;
    float layer_center[2], *layer_stream;
} test_target;
#define cz_gl_ctx_t test_target
static void damage_full(test_target *c) { c->bounded = false; }
static void damage_point(test_target *c, int x, int y)
{
    c->x = CZ_MAX(c->x, x);
    c->y = CZ_MAX(c->y, y);
}
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include "../../../gui/webgl/gl_envelope.inc"
#undef cz_gl_ctx_t

static void bounds(void)
{
    test_stage v = {.layout.vertex = true};
    sg_binary b = {.vs.stage = &v};
    v.program = compile("attribute vec2 a; uniform vec2 u;"
                        "void main(){gl_Position=vec4(a.x*u.x,-a.y*u.y,0.,1.);}", &v.layout);
    float scale[] = {0.25f, 0.5f};
    memcpy(b.values[0], scale, sizeof(scale));
    float data[] = {1,0,0,0,0, -2,1,0,0,0, 0,-1};
    test_target c = {.bounded=true,.w=320,.h=100};
    damage_stream(&c,&b,data,3,20);
    assert(c.bounded && c.x == 200 && c.y == 75);
    data[5] = NAN;
    damage_stream(&c,&b,data,3,20);
    assert(!c.bounded);
    sl_free(v.program);
    v.layout = (sl_stage_t){.vertex = true};
    v.program = compile("attribute vec2 a; void main(){gl_Position=vec4(a,0.,a.x);}", &v.layout);
    c.bounded = true;
    damage_stream(&c,&b,data,1,20);
    assert(!c.bounded);
    sl_free(v.program);
}

/* A layer in pixels: x to the right, y down from `top`. */
static void layer_matrix(void)
{
    test_stage v = {.layout.vertex = true};
    sg_binary b = {.vs.stage = &v};
    v.program = compile("attribute vec2 a; attribute vec4 k; uniform mat4 u; varying vec4 c;"
                        "void main(){c=k; gl_Position=u*vec4(a,0.,1.);}", &v.layout);
    test_target c = {.bounded=true,.layer=true,.w=320,.h=100};
    const float top = 12;
    float m[16] = {2.f/c.w,0,0,0, 0,-2.f/c.h,0,0, 0,0,1,0, -1,(2*top+c.h)/c.h,0,1};
    memcpy(b.values[0], m, sizeof(m));
    assert(layer_pixel_matrix(&c, &b));
    assert(c.layer_top == 12 && c.layer_center[0] == 2560 && c.layer_center[1] == 992);
    const struct { int at; float v; } other[] = {{0,1.f/c.w}, {1,.1f}, {5,2.f/c.h}, {12,0}, {13,1.105f}, {15,2}};
    for (unsigned i = 0; i < sizeof(other)/sizeof(*other); ++i) {
        memcpy(b.values[0], m, sizeof(m));
        memcpy(b.values[0] + other[i].at, &other[i].v, sizeof(float));
        assert(!layer_pixel_matrix(&c, &b));
    }
    memcpy(b.values[0], m, sizeof(m));
    c.layer = false;
    assert(!layer_pixel_matrix(&c, &b));
    /* What the layer has snapped is in sixteenths of a pixel from its middle; other streams of this matrix are not known. */
    float data[] = {800,200,0,0,0, -800,-200,0,0,0};
    c.batch_pixels = true;
    c.layer_stream = data;
    damage_stream(&c, &b, data, 2, 20);
    assert(c.bounded && c.x == 210 && c.y == 62);
    c.layer_stream = NULL;
    damage_stream(&c, &b, data, 2, 20);
    assert(!c.bounded);
    sl_free(v.program);
}

int main(void)
{
    bounds();
    layer_matrix();
    sl_cache_reset();
    cache_test();
    unsigned_words();
    wide_uniforms();
    texture_lod_test();
    es300();
    stages();
    arrays();
    mrt();
    sampler_arrays();
    sprites();
    loops();
    sl_cache_reset();
    puts("WebGL stages: cache, arithmetic, uniform and varying arrays, sprites, eight samplers, discard and loop OK");
}
