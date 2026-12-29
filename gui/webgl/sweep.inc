/* Offscreen crossover sweep. Each row varies a single parameter or a
 * documented pair. All paths share the same context and RGB565 target. */
#include <arm_neon.h>
#include <stdio.h>

enum { SW_RUNS = 9, SW_STRIPS = 32 };
typedef struct {
    int w, h, side, strips, calls, alu, tex, dirty;
} sweep_case;

static int sweep_program(cz_tty_t *tty, const sweep_case *s)
{
    unsigned v = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 p;attribute vec2 t;varying vec2 uv;"
        "void main(){gl_Position=vec4(p,0.,1.);uv=t;}");
    char fs[2048] = "precision mediump float;varying vec2 uv;uniform float gain;";
    for (int j = 0; j < s->tex; ++j) {
        char decl[] = "uniform sampler2D m0;";
        decl[sizeof(decl)-3] += j;
        strcat(fs, decl);
    }
    strcat(fs, "void main(){");
    if (s->tex) {
        strcat(fs, "vec3 a=vec3(0.);");
        for (int j = 0; j < s->tex; ++j) {
            char line[] = "a+=texture2D(m0,uv).rgb;";
            line[14] += j;
            strcat(fs, line);
        }
        strcat(fs, "gl_FragColor=vec4(a*gain,1.);}");
    } else if (s->alu) {
        strcat(fs, "vec3 a=vec3(uv,0.5);");
        for (int j = 0; j < s->alu; ++j) strcat(fs, "a=a*gain+vec3(.03125);");
        strcat(fs, "gl_FragColor=vec4(a,1.);}");
    } else strcat(fs, "gl_FragColor=vec4(1.,0.,0.,1.);}");
    unsigned f = array_shader(tty, GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 1;
    unsigned p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "p");
    glBindAttribLocation(p, 1, "t");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) return 2;
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p,"gain"), s->tex ? 1.f/s->tex : .9375f);
    if (s->tex) {
        u8 *pixels = cz_malloc(64*64*4);
        if (!pixels) return 3;
        unsigned ids[8];
        glGenTextures(s->tex, ids);
        for (int j = 0; j < s->tex; ++j) {
            char name[] = "m0";
            name[1] += j;
            glUniform1i(glGetUniformLocation(p,name), j);
            glActiveTexture(GL_TEXTURE0+j);
            glBindTexture(GL_TEXTURE_2D, ids[j]);
            for (int k = 0; k < 4096; ++k) {
                pixels[k*4] = 32 + j*24;
                pixels[k*4+1] = (k & 8) ? 255 : 0;
                pixels[k*4+2] = (k & 512) ? 255 : 0;
                pixels[k*4+3] = 255;
            }
            glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,64,64,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        }
        cz_free(pixels);
    }
    float (*data)[8] = cz_calloc(s->strips*6, sizeof(*data));
    if (!data) return 4;
    for (int i = 0; i < s->strips*6; ++i) {
        unsigned corner = (unsigned[]){0,1,3,0,3,2}[i%6];
        float u = (i/6 + (int)(corner & 1))/(float)s->strips, v = corner>>1;
        data[i][0] = (2*u-1)*(s->side ? (float)s->side/s->w : 1.f);
        data[i][1] = (2*v-1)*(s->side ? (float)s->side/s->h : 1.f);
        data[i][2] = u;
        data[i][3] = v;
    }
    unsigned id;
    glGenBuffers(1, &id);
    glBindBuffer(GL_ARRAY_BUFFER, id);
    glBufferData(GL_ARRAY_BUFFER, s->strips*6*sizeof(*data), data, GL_STATIC_DRAW);
    cz_free(data);
    for (int i = 0; i < 2; ++i) {
        glVertexAttribPointer(i,2,GL_FLOAT,false,32,(void *)(uintptr_t)(8*i));
        glEnableVertexAttribArray(i);
    }
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,1);
    return glGetError() ? 5 : 0;
}

/* Specialized solid fill, same uncached output. No triangle processing. */
static void sweep_fill(u16 *out, const sweep_case *s)
{
    int w = s->side ? s->side : s->w, h = s->side ? s->side : s->h;
    uint16x8_t red = vdupq_n_u16(0xf800);
    for (int y = 0; y < h; ++y) {
        u16 *p = out + (y+(s->h-h)/2)*s->w + (s->w-w)/2;
        int x = 0;
        while (x < w && ((uintptr_t)(p+x) & 15)) p[x++] = 0xf800;
        for (; x+8 <= w; x+=8) vst1q_u16(p+x, red);
        for (; x < w; x++) p[x] = 0xf800;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static int sweep_run(cz_tty_t *tty, cz_gl_ctx_t *c, const sweep_case *s, u16 *ref)
{
    cz_webgl_probe_force_qpu(c, true);
    int err = sweep_program(tty,s);
    if (err) return err;
    unsigned times[4][SW_RUNS] = {{0}}, total[4][SW_RUNS] = {{0}};
    unsigned paths = s->alu || s->tex || s->strips > 1 ? 3 : 4;
    unsigned pixels = s->w*s->h, count = 6*s->strips/s->calls;
    gl_native_stats stat = {0};
    unsigned bad = 0;
    for (int run = -1; run < SW_RUNS; ++run) {
        for (unsigned step = 0; step < paths; ++step) {
            unsigned path = (step + run + 1) % paths;
            cz_gl_begin_frame(c);
            cz_webgl_probe_cpu_coverage(c, path == 0);
            stat = cz_webgl_probe_native(c, path != 2);
            unsigned prev = stat.draws;
            /* Invalidate the tiled copy before timing, without including
             * client upload time. Image contents remain identical. */
            if (s->dirty) for (int j = 0; j < s->tex; ++j) {
                glActiveTexture(GL_TEXTURE0+j);
                glTexSubImage2D(GL_TEXTURE_2D,0,0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,
                                (u8[]){32+j*24,0,0,255});
            }
            u64 start = cz_time_us();
            glClear(GL_COLOR_BUFFER_BIT);
            /* The direct fill bypasses GL. Resolve its deferred clear before
             * writing pixels or end_frame will replace the entire rectangle.
             * Keep this cost in total time and out of the fill-only timing. */
            const u16 *out = path == 3 ? cz_gl_output(c) : NULL;
            u64 draw = cz_time_us();
            if (path == 3 && !out) return 6;
            if (path == 3) sweep_fill((u16 *)out,s);
            else for (int j = 0; j < s->calls; ++j)
                glDrawArrays(GL_TRIANGLES, j*count, count);
            int n = cz_gl_end_frame(c, NULL);
            u64 end = cz_time_us();
            out = cz_gl_output(c);
            if (!out) return 6;
            stat = cz_webgl_probe_native(c, false);
            if (n != (path == 3 ? 0 : s->strips*2) || glGetError()) return 6;
            if (stat.draws-prev != (path == 2 && !cz_is_emulated() ? (unsigned)s->calls : 0u))
                return 7;
            if (run < 0 && !step) {
                if (!out[(s->h/2)*s->w+s->w/2]) return 8;
                memcpy(ref, out, 2*pixels);
            }
            for (unsigned i = 0; i < pixels; ++i) {
                if (ref[i] == out[i]) continue;
                int r=(ref[i]>>11)-(out[i]>>11), g=((ref[i]>>5)&63)-((out[i]>>5)&63);
                int b=(ref[i]&31)-(out[i]&31);
                if ((!s->alu && !s->tex) || r < -1 || r > 1 || g < -1 || g > 1 || b < -1 || b > 1)
                    ++bad;
            }
            if (run >= 0) {
                times[path][run] = (unsigned)(end-draw);
                total[path][run] = (unsigned)(end-start);
            }
            cz_yield();
        }
    }
    cz_tty_printf(tty,"sweep w=%d h=%d side=%d strips=%d calls=%d alu=%d tex=%d dirty=%d fs=%u draws=%u bad=%u submits=%u\n",
                  s->w,s->h,s->side,s->strips,s->calls,s->alu,s->tex,s->dirty,stat.fs,stat.draws,bad,stat.submits);
    for (unsigned p = 0; p < paths; ++p) {
        const char *path = (const char *[]){"cpu","hybrid","native","fill"}[p];
        for (int k = 0; k < 2; ++k) {
            unsigned *t = k ? total[p] : times[p];
            cz_tty_printf(tty,"samples %s %s %u %u %u %u %u %u %u %u %u\n",path,k?"total":"draw",
                          t[0],t[1],t[2],t[3],t[4],t[5],t[6],t[7],t[8]);
        }
    }
    return bad ? 9 : 0;
}

/* Automatic routing is measured separately from the forced QPU series.
 * Compare against the direct CPU fill, including all untouched pixels. */
static int sweep_auto(cz_tty_t *tty, cz_gl_ctx_t *c, const sweep_case *s, u16 *ref)
{
    if (sweep_program(tty, s)) return 1;
    memset(ref, 0, 2*s->w*s->h);
    sweep_fill(ref, s);
    unsigned t[SW_RUNS], total[SW_RUNS];
    for (int j = -1; j < SW_RUNS; ++j) {
        cz_gl_begin_frame(c);
        u64 start = cz_time_us();
        glClear(GL_COLOR_BUFFER_BIT);
        u64 draw = cz_time_us();
        glDrawArrays(GL_TRIANGLES, 0, 6);
        int n = cz_gl_end_frame(c, NULL);
        u64 end = cz_time_us();
        if (n != 2 || glGetError() || memcmp(ref, cz_gl_output(c), 2*s->w*s->h)) return 2;
        if (j >= 0) {
            t[j] = end - draw;
            total[j] = end - start;
        }
    }
    gl_native_stats st = cz_webgl_probe_native(c, false);
    cz_tty_printf(tty,"auto w=%d h=%d side=%d rect=%u draw",s->w,s->h,s->side,st.rectangles);
    for (int j = 0; j < SW_RUNS; ++j) cz_tty_printf(tty," %u",t[j]);
    cz_tty_printf(tty," total");
    for (int j = 0; j < SW_RUNS; ++j) cz_tty_printf(tty," %u",total[j]);
    cz_tty_printf(tty,"\n");
    return !cz_is_emulated() && st.rectangles != SW_RUNS + 1 ? 3 : 0;
}

/* Change real texels straddling a microtile boundary, then restore them.
 * A stale tiled copy would pass the unchanged-data timing sweep. */
static int sweep_patch(cz_tty_t *tty, cz_gl_ctx_t *c, u16 *ref)
{
    sweep_case s = {64,64,64,1,1,0,1,0};
    if (sweep_program(tty, &s)) return 1;
    for (int j = 0; j < 3; ++j) {
        cz_gl_begin_frame(c);
        glClear(GL_COLOR_BUFFER_BIT);
        if (j) for (int x = 3; x <= 4; ++x)
            glTexSubImage2D(GL_TEXTURE_2D,0,x,3,1,1,GL_RGBA,GL_UNSIGNED_BYTE,
                            (u8[]){j == 1 ? 255 : 32,0,0,255});
        glDrawArrays(GL_TRIANGLES,0,6);
        if (cz_gl_end_frame(c,NULL) != 2 || glGetError()) return 2;
        const u16 *out = cz_gl_output(c);
        if (!j) memcpy(ref, out, 8192);
        unsigned changed = 0;
        for (int i = 0; i < 4096; ++i) {
            if (out[i] == ref[i]) continue;
            if (out[i] != 0xf800 || (i%64 != 3 && i%64 != 4)) return 3;
            ++changed;
        }
        if (changed != (j == 1 ? 2u : 0u)) return 4;
    }
    return !cz_is_emulated() && cz_webgl_probe_native(c,false).submits != 3 ? 5 : 0;
}

/* A VBO mutation between draws must never change the first draw. */
static int sweep_barrier(cz_tty_t *tty, cz_gl_ctx_t *c)
{
    sweep_case s = {64,64,64,2,2,0,0,0};
    if (sweep_program(tty, &s)) return 1;
    cz_webgl_probe_force_qpu(c,true);
    cz_gl_begin_frame(c);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES,0,6);
    glBufferSubData(GL_ARRAY_BUFFER,0,6*32,(float[48]){0});
    glDrawArrays(GL_TRIANGLES,6,6);
    if (cz_gl_end_frame(c,NULL) != 4 || glGetError()) return 2;
    const u16 *out = cz_gl_output(c);
    for (int i = 0; i < 4096; ++i) if (out[i] != 0xf800) return 3;
    gl_native_stats base = cz_webgl_probe_native(c,false);
    if (!cz_is_emulated() && base.submits != 2) return 4;
    /* Reuse only the right half of the VBO. Mixing index widths, changing
     * a client array and failing a final range check must preserve order. */
    cz_gl_begin_frame(c);
    glClear(GL_COLOR_BUFFER_BIT);
    u16 idx[] = {6,7,8};
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,idx);
    idx[0] = idx[1] = idx[2] = 0;
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_BYTE,(u8[]){9,10,11});
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_INT,(u32[]){6,7,12});
    if (glGetError() != GL_INVALID_OPERATION) return 5;
    if (cz_gl_end_frame(c,NULL) != 2 || glGetError()) return 6;
    out = cz_gl_output(c);
    for (int i = 0; i < 4096; ++i) if (out[i] != (i%64 < 32 ? 0 : 0xf800)) return 7;
    gl_native_stats st = cz_webgl_probe_native(c,false);
    cz_tty_printf(tty,"indexed C41 draws=%u submits=%u\n",st.draws-base.draws,st.submits-base.submits);
    return !cz_is_emulated() && (st.submits-base.submits != 1 || st.draws-base.draws != 2) ? 8 : 0;
}

static int sweep_test(cz_tty_t *tty, bool fast)
{
    static const sweep_case cases[] = {
#define AREA(n) {64,64,n,1,1,0,0,0}
        AREA(2),AREA(4),AREA(8),AREA(16),AREA(32),AREA(64),
#undef AREA
#define FULL(w,h) {w,h,0,1,1,0,0,0}
        FULL(8,8),FULL(16,16),FULL(24,24),FULL(32,32),FULL(48,48),
        FULL(96,96),FULL(128,128),FULL(320,170),
#undef FULL
#define STRIPS(n,k) {64,64,64,n,k,0,0,0}
        STRIPS(2,1),STRIPS(4,1),STRIPS(8,1),STRIPS(16,1),STRIPS(32,1),
        STRIPS(32,2),STRIPS(32,4),STRIPS(32,8),STRIPS(32,16),STRIPS(32,32),
#undef STRIPS
#define ALU(n) {64,64,64,1,1,n,0,0}
        ALU(1),ALU(4),ALU(8),ALU(16),
#undef ALU
#define TEX(n,d) {64,64,64,1,1,0,n,d}
        TEX(1,0),TEX(2,0),TEX(4,0),TEX(8,0),TEX(1,1),TEX(2,1),TEX(4,1),TEX(8,1),
#undef TEX
    };
    u16 *ref = cz_malloc(320*170*2);
    if (!ref) return 1;
    unsigned failed = 0;
    unsigned n = fast ? 16 : CZ_ARRAY_SIZE(cases);
    for (unsigned i = 0; i < n; ++i) {
        const sweep_case *s = &cases[i];
        cz_gl_ctx_t *c = cz_gl_create(s->w,s->h);
        int rc = 10;
        if (c) {
            if (!fast) rc = sweep_run(tty,c,s,ref);
            else if (i == 14) rc = sweep_patch(tty,c,ref);
            else if (i == 15) rc = sweep_barrier(tty,c);
            else rc = sweep_auto(tty,c,s,ref);
        }
        bool lost = c && cz_gl_context_lost(c);
        cz_gl_destroy(c);
        if (rc) {
            cz_tty_printf(tty,"sweep fail index=%u stage=%d\n",i,rc);
            ++failed;
        }
        if (lost || cz_heap_check()) { ++failed; break; }
    }
    cz_free(ref);
    cz_tty_printf(tty,"%s %s cases=%u failed=%u\n",fast?"fast":"sweep",cz_is_emulated()?"reference":"hardware",
                  n,failed);
    return !!failed;
}
