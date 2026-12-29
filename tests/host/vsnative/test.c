/* Execute both native streams on the VC4 model, comparing all 16 lanes
 * and the exact VPM layout to the interpreter for the same linked IR. */
#include "shader_native.h"
#include "shader_eval.h"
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

static void exercise(const char *src)
{
    tgl_error_t err;
    sl_stage_t s = {.vertex = true};
    sl_prog_t *p = sl_compile_stage(src, strlen(src), &err, &s);
    if (!p) fprintf(stderr, "%s: %s\n", src, err.msg);
    assert(p);
    sl_native_t native = {0};
    assert(sl_native_vertex(p, &s, &native));
    assert(native.vary == s.vary_slots);
    assert(native.attribute_words == (s.attr_slots ? s.attr_slots : 1));
    float verts[16][8];
    u32 u[SL_VERTEX_UNIFORMS] = {0};
    for (int i = 0; i < 16; i++) u[i] = bits(i % 5 ? .0625f : 1.f);
    u[16] = bits(1.25f);
    if (p->uniforms > 64) {
        for (unsigned i = 0; i < p->uniforms; i++) u[i] = bits(i / 512.f);
        u[0] = bits(126.f);
    }
    if (s.integer_ops) u[0] = 0x80000001u;
    for (int l = 0; l < 16; l++)
        for (int j = 0; j < 8; j++) verts[l][j] = ((l + 3*j) % 16 - 8) / 16.f;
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
            for (int j = 0; j < 8; j++) q.vpm[j][l] = bits(verts[l][j]);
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
    assert(p && s.attr_slots == 9 && !sl_native_vertex(p, &s, &native));
    sl_free(p);

    /* The compiler can gather for both binner and renderer. */
    src = "attribute float i; uniform vec4 a[128];void main(){gl_Position=a[int(i)];}";
    p = sl_compile_stage(src, strlen(src), &err, &s);
    assert(p && p->uniforms == 512 && sl_native_vertex(p, &s, &native) &&
           sl_native_sprite(p, &s, &native));
    sl_free(p);

    /* A straight-line dependency chain whose code would overflow the
     * instruction budget must leave the CPU executable intact. */
    memset(&s, 0, sizeof s);
    s.vertex = true;
    char chain[16000] = "attribute float f;void main(){float a=f;";
    for (int k = 0; k < 320; k++) strcat(chain, "a=1.25*a+.05;");
    strcat(chain, "gl_Position=vec4(a,0.,0.,1.);}");
    p = sl_compile_stage(chain, strlen(chain), &err, &s);
    assert(p && !sl_native_vertex(p, &s, &native));
    sl_free(p);
}

int main(void)
{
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
    exercise("attribute vec2 p;attribute float idx;uniform vec4 a[128];varying vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);c=a[int(idx)];}");
    exercise("attribute vec2 p;attribute float idx;uniform vec4 a[127];varying vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);c=a[int(idx)];}");
    exercise("attribute vec2 pos;attribute vec2 tex;uniform vec4 bank[128];varying vec3 rgb;"
             "void main(){gl_Position=vec4(pos*.75,0.,1.);rgb=bank[int(tex.x*127.)].rgb;}");
    exercise("#version 300 es\nin vec2 p;uniform uint x;out vec4 c;"
             "void main(){gl_Position=vec4(p,0.,1.);"
             "c=vec4(uintBitsToFloat(x*3u),uintBitsToFloat(x/3u),uintBitsToFloat(x%3u),1.);}");
    sprites();
    rejected();
    puts("Linked QPU coordinate and vertex programs match the scalar IR in all 16 lanes");
}
