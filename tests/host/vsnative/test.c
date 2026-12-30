/* Execute both native streams on the VC4 model, comparing all 16 lanes
 * and the exact VPM layout to the interpreter for the same linked IR. */
#include "shader_native.h"
#include "shader_eval.h"
#include <cz/gl.h>
#include "v3d_vs_shader.h"
#include "v3d_feedback.h"
#include "../v3d/qpu_sim.h"
#include "v3d_qpu_sched.h"
#include <assert.h>
#include <stdlib.h>

/* Replace the weak no-op in the host shim with the actual VC4 scheduler. */
u32 cz_v3d_pack(u64 *code, u32 n) { return v3d_qpu_pack_program(code, n); }

static u32 bits(float f)
{
    u32 b;
    memcpy(&b, &f, sizeof b);
    return b;
}

static void exercise_layout(const char *src, bool full)
{
    tgl_error_t err;
    sl_stage_t s = {.vertex = true};
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, &s);
    if (!p) fprintf(stderr, "%s: %s\n", src, err.msg);
    assert(p);
    sl_native_t native = {0};
    assert(full ? sl_native_vertex_vpm(p, &s, &native, false) : sl_native_vertex(p, &s, &native));
    assert(native.vary == s.vary_slots);
    unsigned packed = s.attr_slots - __builtin_popcount(native.instance_mask);
    assert(native.attribute_words == (packed ? packed : 1));
    float verts[16][32] = {{0}};
    u32 u[SL_VERTEX_UNIFORMS] = {0};
    for (int i = 0; i < 16; i++) u[i] = bits(i % 5 ? .0625f : 1.f);
    u[16] = bits(1.25f);
    if (p->uniforms == 48) {
        if (strstr(src, "A*(B*(C*")) {
            /* Every coefficient is consumed just once. The direct FIFO
             * path must keep its ordering and avoid an explicit MOV. */
            assert(native.cs.count == 50 && native.vs.count == 50);
            assert(native.cs.words < 190 && native.vs.words < 190);
        }
        printf("Three matrices: %u CS and %u VS words\n", native.cs.words, native.vs.words);
        for (int i = 16; i < 48; ++i)
            u[i] = bits((i % 16) % 5 ? (i % 7 - 3) / 64.f : 1.f);
    }
    if (p->uniforms > 64) {
        for (unsigned i = 0; i < p->uniforms; i++) u[i] = bits(i / 512.f);
        u[0] = bits(126.f);
    }
    if (strstr(src, "uniform mat3 normals;")) {
        assert(native.cs.count == 34 && native.vs.count == 43);
        for (int i = 16; i < 32; ++i) u[i] = bits(i % 5 ? (i % 7 - 3)/64.f : 1.f);
        for (int i = 0; i < 9; ++i) u[32+i] = bits((i-4)/8.f);
    }
    if (s.integer_ops) u[0] = 0x80000001u;
    for (int l = 0; l < 16; l++)
        for (int j = 0; j < 32; j++) verts[l][j] = ((l + 3*j) % 16 - 8) / 16.f;
    if (strstr(src, "attribute mat4")) {
        unsigned m = strstr(src, "attribute mat4") == src ? 0 : 2;
        if (full) assert(!native.instance_mask && packed == 18);
        else assert(native.instance_mask == (0xffffu << m) && packed == 2);
        for (int l = 0; l < 16; ++l) {
            for (int i = 0; i < 16; ++i) verts[l][m+i] = i % 5 ? 0 : 1;
            verts[l][m+12] = full ? l/32.f : .125f;
            verts[l][m ? 0 : 16] = (l-8)/16.f;
        }
    }
    if (strstr(src, "int(idx)")) {
        static const float indices[] = {-1, 0, 1, 2, 127, 126, 128, 129, 511, 512, 513, -64, 64, 4, 63, 85};
        for (int l = 0; l < 16; ++l) verts[l][2] = indices[l];
    }
    sl_eval_t arg = {.uniforms = u, .scratch = calloc(p->nv + 1, sizeof(u32))};
    for (int cs = 0; cs <= 1; cs++) {
        sl_native_code_t *stage = cs ? &native.cs : &native.vs;
        if (strstr(src, "uniform vec2 scale;")) {
            u32 dual = 0;
            for (u32 j = 0; j < stage->words; ++j) {
                u64 w = stage->code[j];
                if ((w >> 60) < 14 && ((w >> 24) & 31) && ((w >> 29) & 7) &&
                    ((w >> 49) & 7) && ((w >> 46) & 7)) ++dual;
            }
            printf("cat %s: %u words, %u dual issues\n", cs ? "CS" : "VS", stage->words, dual);
            assert(dual && stage->words < (cs ? 50u : 51u));
        }
        u32 stream[SL_NATIVE_INPUTS] = {0};
        for (u32 i = 0; i < stage->count; i++) {
            u32 t = stage->input[i];
            if (t >= SL_NATIVE_INSTANCE) {
                assert(t < SL_NATIVE_INSTANCE + 32);
                stream[i] = bits(verts[0][t - SL_NATIVE_INSTANCE]);
                continue;
            }
            if (t >= SL_NATIVE_GATHER) {
                assert(t < SL_NATIVE_GATHER + SL_NATIVE_PICKS);
                stream[i] = 0x100000u + 4 * stage->pick[t - SL_NATIVE_GATHER].base;
                continue;
            }
            if (t >= SL_NATIVE_INDEXED) {
                assert(t < SL_NATIVE_INDEXED + SL_NATIVE_PICKS);
                const sl_native_pick_t *pick = &stage->pick[t - SL_NATIVE_INDEXED];
                assert(!cz_v3d_linked_pick(pick, u, 64, &stream[i]));
                assert(cz_v3d_linked_pick(pick, u, p->uniforms, &stream[i]));
                continue;
            }
            assert(t < p->uniforms || t == SL_NATIVE_WIDTH || t == SL_NATIVE_HEIGHT);
            stream[i] = t == SL_NATIVE_WIDTH ? bits(320) : t == SL_NATIVE_HEIGHT ? bits(170) : u[t];
        }
        qsim_t q = {.gather=u, .gather_bus=0x100000, .gather_words=p->uniforms, .code = stage->code, .words = stage->words, .unif = stream, .unif_words = stage->count};
        for (int l = 0; l < 16; l++)
            for (unsigned j = 0, row = 0; j < s.attr_slots; ++j)
                if (!(native.instance_mask & (1u << j))) q.vpm[row++][l] = bits(verts[l][j]);
        int result = qsim_run(&q, 2000);
        if (result) fprintf(stderr, "%s: %s\n", src, q.err);
        assert(!result && !q.vpm_early && q.vpm_writes == (cs ? 7 : 3 + (int)s.vary_slots));
        for (int l = 0; l < 16; l++) {
            arg.input = verts[l];
            float pos[4], var[8];
            bool dead;
            assert(sl_eval_stage(p, &s, &arg, pos, var, &dead) && !dead);
            int base = cs ? 4 : 0;
            float iw = 1.f / pos[3];
            u32 x = (u16)(int)(pos[0] * iw * 320.f * 8.f);
            u32 y = (u16)(int)(pos[1] * iw * -170.f * 8.f);
            assert(q.vpm[base][l] == (x | (y << 16)));
            assert(q.vpm[base+1][l] == bits(.5f + .5f * (pos[2] * iw)));
            assert(q.vpm[base+2][l] == bits(iw));
            if (cs) {
                for (int j = 0; j < 4; j++) assert(q.vpm[j][l] == bits(pos[j]));
            } else {
                for (u32 j = 0; j < s.vary_slots; j++) assert(q.vpm[j+3][l] == bits(var[j]));
            }
        }
    }
    free(arg.scratch);
    sl_free(p);
}

static void exercise(const char *src)
{
    exercise_layout(src, false);
    if (strstr(src, "attribute mat4")) exercise_layout(src, true);
}

/* Model the VPM boundary directly. The simulator has no DMA engine,
 * so check each DMA wrapper and execute the unmodified body between them. */
static void feedback(const char *src)
{
    tgl_error_t err;
    sl_stage_t s = {.vertex = true};
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, &s);
    sl_native_code_t code = {0};
    assert(p && sl_native_feedback(p, &s, &code));
    u64 io[16];
    qpu_asm_t a = {io, 0, 16, -1, -1, 0};
    v3d_tf_load(&a, CZ_MAX(1u,s.attr_slots));
    unsigned start = a.n;
    assert(!memcmp(io, code.code, start * sizeof(u64)));
    a.n = 0;
    v3d_tf_store(&a, 5 + s.vary_slots);
    assert(code.words > start + a.n + 3);
    unsigned end = code.words - a.n - 3;
    assert(!memcmp(io, code.code + end, a.n * sizeof(u64)));
    memmove(code.code + end, code.code + code.words - 3, 3 * sizeof(u64));
    u32 fifo[SL_NATIVE_INPUTS], u[SL_VERTEX_UNIFORMS] = {bits(.25f)};
    for (unsigned i = 0; i < code.count; ++i) {
        assert(code.input[i] < p->uniforms);
        fifo[i] = u[code.input[i]];
    }
    qsim_t q = {.code=code.code+start, .words=end+3-start, .unif=fifo, .unif_words=code.count};
    float verts[16][32] = {{0}};
    for (unsigned i = 0; i < s.attr_slots; ++i)
        for (int j = 0; j < 16; ++j) {
            verts[j][i] = (j+(int)i-10)/8.f;
            q.vpm[i][j] = bits(verts[j][i]);
        }
    int status = qsim_run(&q, 20000);
    if (status) fprintf(stderr, "%s: %s\n", src, q.err);
    assert(!status && !q.vpm_early && q.vpm_writes == 5 + (int)s.vary_slots);
    float size;
    sl_eval_t arg = {.uniforms=u,.point_size=&size,.scratch=calloc(p->nv+1,sizeof(u32))};
    for (int j = 0; j < 16; ++j) {
        float pos[4], vary[32];
        arg.input = verts[j];
        assert(sl_eval_stage(p, &s, &arg, pos, vary, NULL));
        for (int i = 0; i < 4; ++i) assert(q.vpm[i][j] == bits(pos[i]));
        assert(q.vpm[4][j] == bits(size));
        for (unsigned i = 0; i < s.vary_slots; ++i) assert(q.vpm[5+i][j] == bits(vary[i]));
    }
    free(arg.scratch);
    sl_free(p);
}

static void sprites(void)
{
    sl_stage_t s = {.vertex = true};
    const char *src = "attribute vec3 p;void main(){gl_Position=vec4(p.xy*p.z,0.,p.z);gl_PointSize=24./p.z;}";
    tgl_error_t err;
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, &s);
    sl_native_t n = {0};
    assert(p && sl_native_sprite(p, &s, &n) && n.vary == 2);
    assert(n.attribute_words == 8);
    for (int cs = 0; cs < 2; ++cs) {
        sl_native_code_t *stage = cs ? &n.cs : &n.vs;
        u32 stream[] = {bits(1.f/64), bits(1.f/64), bits(64), bits(64)};
        assert(stage->count == 4 && stage->input[0] == SL_NATIVE_INV_W &&
               stage->input[1] == SL_NATIVE_INV_H && stage->input[2] == SL_NATIVE_WIDTH &&
               stage->input[3] == SL_NATIVE_HEIGHT);
        qsim_t q = {.code=stage->code, .words=stage->words, .unif=stream, .unif_words=4};
        for (int i = 0; i < 16; ++i) {
            q.vpm[0][i] = bits(i & 8 ? 2 : 0);
            q.vpm[2][i] = bits(i & 4 ? 2 : 1);
            q.vpm[6][i] = bits(i & 1 ? 1 : -1);
            q.vpm[7][i] = bits(i & 2 ? 1 : -1);
        }
        assert(!qsim_run(&q, 2000) && q.vpm_writes == (cs ? 7 : 5));
        for (int i = 0; i < 16; ++i) {
            int r = i & 8 ? 0 : i & 4 ? 96 : 192;
            u32 x = (u16)((i & 8 ? 1024 : 0) + (i & 1 ? r : -r));
            u32 y = (u16)(i & 2 ? -r : r);
            assert(q.vpm[cs ? 4 : 0][i] == (x | y << 16));
            if (!cs) {
                assert(q.vpm[3][i] == bits(i & 1 ? 1 : 0));
                assert(q.vpm[4][i] == bits(i & 2 ? 0 : 1));
            }
        }
    }
    sl_free(p);
}

static void rejected(void)
{
    tgl_error_t err;
    sl_stage_t s = {.vertex = true};
    const char *src = "attribute vec4 a, b; attribute float c;"
                      "void main(){gl_Position=a+b*c;}";
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, &s);
    sl_native_t native = {0};
    assert(p && s.attr_slots == 9 && sl_native_vertex(p, &s, &native));
    assert(native.instance_mask == 256 && native.attribute_words == 8);
    sl_free(p);

    /* The compiler can gather for both binner and renderer. */
    src = "attribute float i; uniform vec4 a[128];void main(){gl_Position=a[int(i)];}";
    p = sl_compile_stage(src, strlen(src), &err, &s);
    assert(p && p->uniforms == 512 && sl_native_vertex(p, &s, &native) &&
           sl_native_sprite(p, &s, &native));
    sl_free(p);

    /* Both programs previously fell back at 512 instructions. */
    memset(&s, 0, sizeof s);
    s.vertex = true;
    char chain[16000] = "attribute float f;void main(){float a=f;";
    for (int k = 0; k < 320; k++) strcat(chain, "a=1.25*a+.05;");
    strcat(chain, "gl_Position=vec4(a,0.,0.,1.);}");
    p = sl_compile_stage(chain, strlen(chain), &err, &s);
    assert(p && sl_native_vertex(p, &s, &native));
    assert(native.cs.words > 512 && native.vs.words > 512);
    printf("Long vertex: %u CS and %u VS words\n", native.cs.words, native.vs.words);
    sl_free(p);

    /* An expansion beyond the actual scheduler capacity stays scalar. */
    memset(&s, 0, sizeof s);
    s.vertex = true;
    strcpy(chain, "#version 300 es\nin vec2 p;uniform uint x,d;out vec4 c;void main(){uint a=x;");
    for (int k=0; k<20; ++k) strcat(chain, "a=a/d;");
    strcat(chain, "gl_Position=vec4(p,0.,1.);c=vec4(float(a));}");
    p = sl_compile_stage(chain, strlen(chain), &err, &s);
    assert(p && !sl_native_vertex(p, &s, &native));
    sl_free(p);
}

static void prevertex(void)
{
    sl_native_t n = {.sprites = true, .fs.words = 1, .fs.code[0] = 42};
    assert(!sl_native_prevertex(&n, false));
    n.sprites = false;
    n.vary = 9;
    assert(!sl_native_prevertex(&n, false));
    u32 fifo[] = {bits(512), bits(255)};
    for (int grid = 0; grid <= 1; ++grid) {
        /* With fewer than two varyings, VPM reads cannot cover both
         * reciprocal delay slots. The model checks the SFU hazard. */
        for (unsigned v = 0; v <= 8; ++v) {
            n.vary = v;
            n.instance_mask = 0xff;
            assert(sl_native_prevertex(&n, grid));
            assert(n.attribute_words == 4+v && !n.instance_mask && n.vary == v);
            assert(n.fs.words == 1 && n.fs.code[0] == 42);
            for (int cs = 0; cs <= 1; ++cs) {
                sl_native_code_t *s = cs ? &n.cs : &n.vs;
                assert(s->count == 2 && s->input[0] == SL_NATIVE_WIDTH &&
                       s->input[1] == SL_NATIVE_HEIGHT);
                qsim_t q = {.code=s->code, .words=s->words, .unif=fifo, .unif_words=2};
                float clip[16][4];
                for (int l = 0; l < 16; ++l) {
                    clip[l][0] = (l-8)/16.f + 3.f/16384.f;
                    clip[l][1] = (7-l)/16.f;
                    clip[l][2] = (l-4)/16.f;
                    clip[l][3] = 1 << (l%3);
                    for (int j = 0; j < 4; ++j) q.vpm[j][l] = bits(clip[l][j]);
                    for (unsigned j = 0; j < v; ++j) q.vpm[j+4][l] = bits(16*j + l);
                }
                assert(qsim_run(&q, 100) == 0);
                assert(!q.vpm_early && q.vpm_writes == (cs ? 7 : 3 + (int)v));
                for (int l = 0; l < 16; ++l) {
                    int base = cs ? 4 : 0;
                    float iw = 1.f/clip[l][3];
                    float x = clip[l][0]*iw*512.f*8.f, y = clip[l][1]*iw*-255.f*8.f;
                    u32 xi = (u16)(int)(grid ? roundf(x) : x);
                    u32 yi = (u16)(int)(grid ? roundf(y) : y);
                    assert(q.vpm[base][l] == (xi | yi << 16));
                    assert(q.vpm[base+1][l] == bits(.5f + .5f*clip[l][2]*iw));
                    assert(q.vpm[base+2][l] == bits(iw));
                    if (cs) {
                        for (int j = 0; j < 4; ++j) assert(q.vpm[j][l] == bits(clip[l][j]));
                    } else {
                        for (unsigned j = 0; j < v; ++j) assert(q.vpm[j+3][l] == bits(16*j + l));
                    }
                }
            }
        }
    }
}

/* Minimal linker state for exercising the shared-vertex producer. */
typedef struct { sl_prog_t *program; sl_stage_t layout; } pre_stage;
typedef struct {
    unsigned pos, normal, model, projection, rotation, ambient, colour, direction, lights;
} pre_layout;
typedef struct {
    struct { pre_stage *stage; } vs;
    pre_layout pre;
    bool pre_checked, pre_match;
} sg_binary;
#include "../../../gui/webgl/gl_pretransform.inc"

void cz_parallel_for(int n, cz_par_fn fn, void *arg)
{
    while (n--) fn(arg, n, n);
}

static float test_value(u32 *seed)
{
    *seed = *seed * 1664525u + 1013904223u;
    return ((int)(*seed >> 8) - 8388608) / 8388608.f;
}

static void pretransform(void)
{
    const char *src =
        "uniform mat4 unused,A,B,unused2; uniform mat3 C; uniform vec3 unused3;"
        "attribute vec3 x,n; attribute vec2 uv; varying vec3 v;"
        "uniform vec3 env,colour[2],dir[2];"
        "void main(){vec3 m=C*n; vec4 t=A*vec4(x,1.); gl_Position=B*t;"
        "v=vec3(0.); vec3 h=normalize(m);"
        "for(int i=0;i<2;i++){v+=colour[i]*clamp(dot(h,dir[i]),0.,1.);}v+=env;}";
    tgl_error_t err;
    pre_stage s = {.layout = {.vertex = true}};
    sg_binary b = {.vs = {&s}};
    sl_prog_t *p = s.program = sl_compile_stage(src, strlen(src), &err, &s.layout);
    assert(p && p->uniforms <= SL_VERTEX_UNIFORMS);
    u32 seed = 123, u[2][SL_VERTEX_UNIFORMS];
    float in[9][8], out[9][8];
    sl_native_t program = {.vary = 3};
    cz_v3d_linked_range_t runs[] = {
        {.vertex_uniforms = u[0], .count = 3}, {.vertex_uniforms = u[1], .count = 6}
    };
    cz_v3d_linked_draw_t d = {
        .program = &program, .vertices = in[0], .count = 9,
        .ranges = runs, .range_count = 2, .vertex_uniform_count = p->uniforms
    };
    sl_eval_t ev = {.scratch = calloc(p->nv, sizeof(u32))};
    assert(ev.scratch);
    for (int sample = 0; sample < 300; ++sample) {
        for (int r = 0; r < 2; ++r)
            for (unsigned j = 0; j < p->uniforms; ++j) u[r][j] = bits(test_value(&seed));
        for (int i = 0; i < 9; ++i)
            for (int j = 0; j < 8; ++j) in[i][j] = test_value(&seed);
        /* Reuse within a face, then across a change of uniforms. */
        memcpy(in[1]+3, in[0]+3, 3*sizeof(float));
        memcpy(in[3]+3, in[2]+3, 3*sizeof(float));
        assert(gl_pretransform(&b, &d, out[0]));
        for (int i = 0; i < 9; ++i) {
            float expected[7];
            ev.input = in[i];
            ev.uniforms = u[i >= 3];
            assert(sl_eval_stage(p, &s.layout, &ev, expected, expected+4, NULL));
            assert(!memcmp(expected, out[i], sizeof(expected)));
        }
    }
    /* Exercise uneven partitions, including boundaries inside a pair of
     * uniform runs. The host shim executes the partitions in reverse. */
    static float stream[2700][8], shared[2700][8];
    cz_v3d_linked_range_t batch[600];
    for (int j = 0; j < 300; ++j) {
        memcpy(stream + 9*j, in, sizeof(in));
        memcpy(batch + 2*j, runs, sizeof(runs));
    }
    cz_v3d_linked_draw_t multi = d;
    multi.vertices = stream[0];
    multi.count = 2700;
    multi.ranges = batch;
    multi.range_count = 600;
    assert(gl_pretransform(&b, &multi, shared[0]));
    for (int j = 0; j < 300; ++j)
        assert(!memcmp(shared + 9*j, out, sizeof(out)));
    --multi.count;
    assert(!gl_pretransform(&b, &multi, shared[0]));
    /* A different varying expression with the same declarations must miss. */
    s.layout.outputs[0] = s.layout.outputs[1];
    b.pre_checked = false;
    assert(!gl_pretransform(&b, &d, out[0]));
    assert(b.pre_checked && !b.pre_match);
    free(ev.scratch);
    sl_free(p);
}

int main(void)
{
    pretransform();
    prevertex();
    exercise("attribute vec3 p,n;uniform mat4 view,projection;uniform mat3 normals;"
             "varying vec3 light;void main(){vec4 eye=view*vec4(p,1.);"
             "gl_Position=projection*eye;light=normals*n;}");
    exercise("attribute vec3 p;uniform mat4 A,B,C;"
             "void main(){gl_Position=A*(B*(C*vec4(p,1.)));}");
    exercise("attribute vec3 p;uniform vec4 u;uniform float e;"
             "void main(){gl_Position=vec4(p.x-u.x,u.y-p.y,u.z*e+p.z,u.w);}");
    exercise("attribute vec3 p;uniform float k;"
             "void main(){gl_Position=vec4(p,k*k);}");
    exercise("attribute vec3 p;uniform mat4 A,B,C;"
             "void main(){gl_Position=A*B*C*vec4(p,1.);}");
    exercise("attribute vec3 p,n;uniform mat4 A,B,C;varying vec3 normal;"
             "void main(){gl_Position=A*B*C*vec4(p,1.);normal=mat3(C)*n;}");
    exercise("attribute vec3 p,n;uniform mat4 A,B,C;varying vec3 normal,world;"
             "void main(){world=(C*vec4(p,1.)).xyz;normal=mat3(C)*n;gl_Position=A*B*C*vec4(p,1.);}");
    exercise("attribute vec3 pos;attribute vec2 uv;uniform mat4 mvp;uniform float gain;"
             "varying vec2 v;void main(){gl_Position=mvp*vec4(pos,1.);v=uv*gain;}");
    exercise("attribute vec4 a,b;varying vec4 v,w;void main(){gl_Position=vec4(a.xyz,1.);"
             "v=clamp(b+.25,0.,.5);w=vec4(a.x<0.?a.y:a.z,b.xy,1.);}");
    exercise("attribute vec2 a;void main(){gl_Position=vec4(a,0.,1.);}");
    exercise("void main(){gl_Position=vec4(0.,0.,0.,1.);}");
    exercise("attribute vec2 a;varying vec2 v;void main(){gl_Position=vec4(a,0.,1.);"
             "v=vec2(1./(2.+a.x),inversesqrt(2.+a.y));}");
    exercise("attribute vec3 p;attribute vec3 color;uniform vec2 scale;varying vec3 rgb;"
             "void main(){gl_Position=vec4(p.x*scale.x-1.,1.-p.y*scale.y,-0.125*p.z,1.);rgb=color;}");
    exercise("attribute vec2 p;uniform vec4 a[128];varying vec4 c;"
             "void main(){gl_Position=vec4(p+a[64].xy,0.,1.);c=a[127];}");
    exercise("attribute vec2 p;uniform int i;uniform vec4 a[127];varying vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);c=a[i];}");
    exercise("#version 300 es\nin vec2 p;uniform uint x;out vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);"
             "c=vec4(uintBitsToFloat(((x>>31u)<<23u)+0x3f000000u),"
             "uintBitsToFloat(((x-1u)&0x80000000u)^0xbf800000u),0.,1.);}");
    exercise("#version 300 es\nin vec2 p;uniform uint x,y;out vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);uint q=x/y;uint r=x%y;"
             "c=vec4(float(q==0u),float(r==x),1.,1.);}");
    exercise("#version 300 es\nin vec2 p;uniform uint x;out vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);uint y=floatBitsToUint(p.x);"
             "uint q=x/y;uint r=x%y;c=vec4(uintBitsToFloat(q),uintBitsToFloat(r),0.,1.);}");
    exercise("attribute vec2 p;attribute float idx;uniform vec4 a[128];varying vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);c=a[int(idx)];}");
    exercise("attribute vec2 p;attribute float idx;uniform vec4 a[127];varying vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);c=a[int(idx)];}");
    exercise("attribute vec2 pos;attribute vec2 tex;uniform vec4 bank[128];varying vec3 rgb;"
             "void main(){gl_Position=vec4(pos*.75,0.,1.);rgb=bank[int(tex.x*127.)].rgb;}");
    exercise("#version 300 es\nin vec2 p;uniform uint x;out vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);"
             "c=vec4(uintBitsToFloat(x*3u),uintBitsToFloat(x/3u),uintBitsToFloat(x%3u),1.);}");
    exercise("#version 300 es\nin vec2 p;uniform uint x;out vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);uint y=floatBitsToUint(p.x);"
             "c=vec4(float(x),float(y),float(x+y),float(x-y));}");
    sprites();
    exercise("attribute mat4 m;attribute vec2 pos;void main(){gl_Position=m*vec4(pos,0.,1.);}");
    exercise("attribute vec2 pos;attribute mat4 m;void main(){gl_Position=m*vec4(pos,0.,1.);}");
    feedback("attribute mat4 model;attribute vec2 pos;uniform float shift;varying vec2 uv;"
             "void main(){uv=pos+vec2(shift,0.);gl_Position=model*vec4(uv,0.,1.);gl_PointSize=pos.x;}");
    feedback("attribute vec4 a,b,c,d,e,f,g,h;varying vec4 v[8];void main(){"
             "v[0]=a;v[1]=b;v[2]=c;v[3]=d;v[4]=e;v[5]=f;v[6]=g;v[7]=h;gl_Position=h;}");
    feedback("void main(){gl_Position=vec4(0.,1.,0.,1.);}");
    exercise_layout("attribute vec4 a,b,c,d,e,f,g,h;varying vec4 v;void main(){"
                    "v=a+b+c+d+e+f+g+h;gl_Position=vec4(h.xyz,1.);}", true);
    rejected();
    puts("Linked QPU coordinate and vertex programs match the scalar IR in all 16 lanes");
}
