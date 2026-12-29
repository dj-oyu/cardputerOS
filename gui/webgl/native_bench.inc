/* Offscreen A/B comparison. Same GL state, VBO and program on both paths.
 * Time clear through completion, excluding compilation, comparisons and I/O. */
#include "native_probe.h"
#include <cz/board.h>

enum { BENCH_DERIV = 4, BENCH_HALF, BENCH_FLOAT, BENCH_UINT, BENCH_BANK,
       BENCH_VOLUME, BENCH_ARRAY, BENCH_GATHER, BENCH_MATH, BENCH_HDR, BENCH_DIV,
       BENCH_LONG, BENCH_FILTER, BENCH_TRILINEAR, BENCH_STRIP, BENCH_FAN, BENCH_QUAD,
       BENCH_HALF_MIP, BENCH_LAYER, BENCH_COORD, BENCH_COUNT };

static int native_case(cz_tty_t *tty, cz_gl_ctx_t *c, unsigned which, u16 *ref)
{
    static const char *names[] = {"flat","gradient","texture","discard",
                                  "deriv","half","float","uint","bank","volume","array","gather","math","hdr","div",
                                  "long","filter","trilinear","strip","fan","quad","half_mip","layer","coord"};
    const char *vs =
        "attribute vec2 pos;attribute vec2 tex;attribute vec4 tint;"
        "uniform mat4 mvp; varying vec2 uv; varying vec3 rgb;"
        "void main(){gl_Position=mvp*vec4(pos,0.0,1.0);uv=tex;rgb=tint.rgb;}";
    static const char *frag[] = {
        "void main(){gl_FragColor=vec4(1.0,0.0,0.0,1.0);}",
        "void main(){gl_FragColor=vec4(rgb*gain+vec3(uv.x,uv.y,0.0)*0.25,1.0);}",
        "void main(){gl_FragColor=texture2D(atlas,uv);}",
        "void main(){if(uv.x<gain) discard;gl_FragColor=vec4(0.0,1.0,0.0,1.0);}",
        "void main(){gl_FragColor=vec4(dFdx(uv.x)*29.,dFdy(uv.y)*43.,fwidth(uv.x-uv.y)*33.,1.);}",
        "void main(){gl_FragColor=texture2D(atlas,uv);}",
        "void main(){gl_FragColor=texture2D(atlas,uv);}",
        "void main(){uint k=((seed>>31u)<<23u);"
        "color=vec4(uintBitsToFloat(0x3f000000u|k),uintBitsToFloat((seed+1u)^0x3f800000u),"
        "uintBitsToFloat((seed-0xc07fffffu)&0x7fffffffu),1.);}",
        "void main(){gl_FragColor=vec4(rgb,1.);}",
        "void main(){color=texture(atlas,vec3(uv,layer));}",
        "void main(){color=texture(atlas,vec3(uv,layer));}",
        "void main(){gl_FragColor=vec4(rgb,1.);}",
        "void main(){uint q=seed/3u;uint r=seed%7u;uint p=seed*seed;"
        "color=vec4(float(q==0x55555555u),float(r==3u),float(p==1u && q<seed),1.);}",
        "void main(){vec4 c=texture2D(atlas,uv);gl_FragColor=vec4(c.rgb*.25+.25,1.);}",
        "void main(){uint q=seed/divisor;uint r=seed%divisor;"
        "color=vec4(float(q==0x55555555u),float(r==0u),1.,1.);}",
        "void main(){uint q=seed/divisor;uint r=(seed-1u)/divisor;"
        "color=vec4(float(q==0x55555555u),float(r==0x55555554u),float(seed)*0.00000000023283064365386962890625,1.);}",
        "uniform sampler2D other;void main(){vec4 a=texture2D(atlas,uv);vec4 b=texture2D(other,uv);"
        "gl_FragColor=vec4((a.rgb+b.rgb)*.125+.25,1.);}",
        "void main(){color=texture(atlas,vec3(uv,uv.x));}",
        "void main(){gl_FragColor=texture2D(atlas,uv);}",
        "void main(){gl_FragColor=texture2D(atlas,uv);}",
        "void main(){gl_FragColor=texture2D(atlas,uv);}",
        "void main(){vec4 c=textureLod(atlas,uv,1.);color=vec4(c.rgb*.25+.25,1.);}",
        "void main(){color=texture(atlas,vec3(uv,uv.x));}",
        "void main(){gl_FragColor=vec4(gl_FragCoord.xy*vec2(.0078125,1./96.),gl_FragCoord.zw);}"
    };
    const char *fs[] = {"precision mediump float;varying vec3 rgb;varying vec2 uv;"
                        "uniform float gain;uniform sampler2D atlas;",frag[which]};
    if (which == BENCH_DERIV)
        fs[0] = "#extension GL_OES_standard_derivatives : enable\nprecision highp float; varying vec2 uv;";
    if (which == BENCH_UINT || which == BENCH_MATH || which == BENCH_DIV || which == BENCH_LONG) {
        vs = "#version 300 es\nin vec2 pos;uniform mat4 mvp;"
             "void main(){gl_Position=mvp*vec4(pos,0.,1.);}";
        fs[0] = "#version 300 es\nprecision highp float;precision highp int;uniform uint seed;out vec4 color;";
    }
    if (which == BENCH_DIV || which == BENCH_LONG)
        fs[0] = "#version 300 es\nprecision highp float;precision highp int;"
                "uniform uint seed;uniform uint divisor;out vec4 color;";
    if (which == BENCH_BANK) {
        fs[0] = "precision mediump float;varying vec3 rgb;";
        vs = "attribute vec2 pos;uniform vec4 bank[127];uniform int which;varying vec3 rgb;"
             "void main(){gl_Position=vec4(pos*.75,0.,1.);rgb=bank[which].rgb;}";
    }
    bool volume = which == BENCH_LAYER || which == BENCH_VOLUME || which == BENCH_ARRAY || which == BENCH_TRILINEAR;
    if (volume) {
        vs = "#version 300 es\nin vec2 pos;in vec2 tex;out vec2 uv;"
             "void main(){gl_Position=vec4(pos*.75,0.,1.);uv=tex;}";
        fs[0] = (which == BENCH_VOLUME || which == BENCH_TRILINEAR) ?
            "#version 300 es\nprecision highp float;in vec2 uv;uniform highp sampler3D atlas;"
            "uniform float layer;out vec4 color;" :
            "#version 300 es\nprecision highp float;in vec2 uv;uniform highp sampler2DArray atlas;"
            "uniform float layer;out vec4 color;";
    }
    if (which == BENCH_HALF_MIP) {
        vs = "#version 300 es\nin vec2 pos;in vec2 tex;out vec2 uv;"
             "void main(){gl_Position=vec4(pos*.75,0.,1.);uv=tex;}";
        fs[0] = "#version 300 es\nprecision highp float;in vec2 uv;uniform sampler2D atlas;out vec4 color;";
    }
    if (which == BENCH_GATHER) {
        fs[0] = "precision mediump float;varying vec3 rgb;";
        vs = "attribute vec2 pos;attribute vec2 tex;uniform vec4 bank[128];varying vec3 rgb;"
             "void main(){gl_Position=vec4(pos*.75,0.,1.);rgb=bank[int(tex.x*127.)].rgb;}";
    }
    u64 t = cz_time_us();
    unsigned p = glCreateProgram();
    for (int i = 0; i < 2; i++) {
        unsigned s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, i ? 2 : 1, i ? fs : &vs, NULL);
        glCompileShader(s);
        glAttachShader(p,s);
        glDeleteShader(s);
    }
    glBindAttribLocation(p,0,"pos");
    glBindAttribLocation(p,1,"tex");
    glBindAttribLocation(p,2,"tint");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if (!ok) return 1;
    unsigned build = (unsigned)(cz_time_us()-t);
    glUseProgram(p);
    float matrix[16] = {.75f,0,0,0, 0,.75f,0,0, 0,0,1,0, 0,0,0,1};
    glUniformMatrix4fv(glGetUniformLocation(p,"mvp"),1,GL_FALSE,matrix);
    glUniform1f(glGetUniformLocation(p,"gain"),.5f);
    glUniform1i(glGetUniformLocation(p,"atlas"),0);
    if (which == BENCH_BANK) {
        glUniform4f(glGetUniformLocation(p,"bank[126]"),1,0,1,1);
        glUniform4f(glGetUniformLocation(p,"bank[32]"),0,1,0,1);
    }
    if (which == BENCH_MATH || which == BENCH_DIV || which == BENCH_LONG) glUniform1ui(glGetUniformLocation(p,"seed"),0xffffffffu);
    float data[][8] = {
        {-1,-1,0,0, 1,0,0,1}, {1,-1,1,0, 0,1,0,1}, {1,1,1,1, 0,0,1,1},
        {-1,-1,0,0, 1,0,0,1}, {1,1,1,1, 0,0,1,1}, {-1,1,0,1, 0,1,0,1}
    };
    if (which == BENCH_GATHER) {
        glUniform4f(glGetUniformLocation(p,"bank[0]"),1,0,1,1);
        glUniform4f(glGetUniformLocation(p,"bank[127]"),0,1,0,1);
        for (unsigned i = 0; i < 6; ++i) data[i][2] = i < 3 ? 0.f : 1.f;
    }
    int mode = GL_TRIANGLES;
    if (which >= BENCH_STRIP && which <= BENCH_QUAD) {
        mode = which == BENCH_STRIP ? GL_TRIANGLE_STRIP :
               which == BENCH_FAN ? GL_TRIANGLE_FAN : GL_QUADS;
        if (mode == GL_TRIANGLE_STRIP) {
            memcpy(data[2],data[5],sizeof data[2]);
            memcpy(data[3],data[4],sizeof data[3]);
        } else memcpy(data[3],data[5],sizeof data[3]);
    }
    unsigned id, texture;
    glGenBuffers(1,&id);
    glBindBuffer(GL_ARRAY_BUFFER,id);
    glBufferData(GL_ARRAY_BUFFER,sizeof(data),data,GL_STATIC_DRAW);
    for (unsigned j = 0; j < 3; j++) {
        glVertexAttribPointer(j,j == 2 ? 4 : 2,GL_FLOAT,false,32,(void *)(uintptr_t)(j*8));
        glEnableVertexAttribArray(j);
    }
    glGenTextures(1,&texture);
    int target = (which == BENCH_VOLUME || which == BENCH_TRILINEAR) ? GL_TEXTURE_3D :
                 (which == BENCH_ARRAY || which == BENCH_LAYER) ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
    glBindTexture(target,texture);
    const u8 pixels[] = {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255};
    if (volume) {
        u8 layers[32];
        for (int i=0; i<4; ++i) {
            memcpy(layers+4*i,pixels,4);
            memcpy(layers+16+4*i,pixels+4,4);
        }
        glTexImage3D(target,0,GL_RGBA8,2,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,layers);
    } else if (which == BENCH_HALF_MIP) {
        u16 mip[16];
        for (int i=0; i<16; ++i) mip[i] = pixels[i] ? 0x4200 : 0xbc00;
        glTexStorage2D(target,3,GL_RGBA16F,4,4);
        glTexSubImage2D(target,1,0,0,2,2,GL_RGBA,GL_HALF_FLOAT,mip);
        glTexParameteri(target,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(target,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    } else if (which == BENCH_FILTER) {
        float hdr[24];
        for (int i=0; i<24; ++i) hdr[i] = i%4 == 0 ? 3.f : -1.f;
        glTexImage2D(target,0,GL_RGBA,3,2,0,GL_RGBA,GL_FLOAT,hdr);
        unsigned other;
        glGenTextures(1,&other);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(target,other);
        for (int i=0; i<16; ++i) hdr[i] = i%4 == 1 ? 3.f : -1.f;
        glTexImage2D(target,0,GL_RGBA,2,2,0,GL_RGBA,GL_FLOAT,hdr);
        glTexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(target,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(target,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glUniform1i(glGetUniformLocation(p,"other"),1);
        glActiveTexture(GL_TEXTURE0);
    } else if (which == BENCH_HDR) {
        float hdr[16];
        for (int i=0; i<16; ++i) hdr[i] = pixels[i] ? 3.f : -1.f;
        glTexParameteri(target,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(target,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexImage2D(target,0,GL_RGBA,2,2,0,GL_RGBA,GL_FLOAT,hdr);
    } else if (which == BENCH_HALF || which == BENCH_FLOAT) {
        u16 half[16];
        float fp[16];
        for (int i=0; i<16; ++i) {
            half[i] = pixels[i] ? 0x3c00 : 0;
            fp[i] = pixels[i] ? 1.f : 0.f;
        }
        bool h = which == BENCH_HALF;
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,h ? GL_HALF_FLOAT_OES : GL_FLOAT,
                     h ? (const void *)half : (const void *)fp);
    } else glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (which == BENCH_HALF_MIP)
        glTexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);
    if (which == BENCH_FILTER || which == BENCH_TRILINEAR) {
        glTexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(target,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(target,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(target,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        if (volume) glTexParameteri(target,GL_TEXTURE_WRAP_R,GL_CLAMP_TO_EDGE);
    }
    glDisable(GL_CULL_FACE);
    if (which >= 2) glEnable(GL_DEPTH_TEST);
    else glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glClearColor(0,0,0,1);
    enum { W=128, H=96, RUNS=9 };
    unsigned elapsed[2][RUNS] = {{0}}, bad = 0, diff = 0, sample = 0;
    unsigned zbad = 0;
    gl_native_stats stats = {0};
    for (int run = -1; run < RUNS; run++) {
        if (which == BENCH_BANK)
            glUniform1i(glGetUniformLocation(p,"which"),run % 2 ? 32 : 126);
        if (which == BENCH_UINT)
            glUniform1ui(glGetUniformLocation(p,"seed"),run % 2 ? 0xc07fffffu : 0xffffffffu);
        if (which == BENCH_DIV || which == BENCH_LONG)
            glUniform1ui(glGetUniformLocation(p,"divisor"),run % 2 ? 2u : 3u);
        if (volume) glUniform1f(glGetUniformLocation(p,"layer"),(which == BENCH_VOLUME || which == BENCH_TRILINEAR) ?
                                (run % 2 ? .25f : .75f) : (run % 2 ? 0.f : 1.f));
        for (int path = 0; path < 2; path++) {
            cz_gl_begin_frame(c);
            cz_webgl_probe_native(c, !path);
            t = cz_time_us();
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            glDrawArrays(mode,0,mode == GL_TRIANGLES ? 6 : 4);
            int n = cz_gl_end_frame(c,NULL);
            unsigned dt = (unsigned)(cz_time_us() - t);
            stats = cz_webgl_probe_native(c,false);
            int err = glGetError();
            if (n != 2 || err) {
                cz_tty_printf(tty,"native %s n=%d error=%d driver=%d\n",names[which],n,err,stats.error);
                return 2;
            }
            if (run >= 0) {
                int j = run;
                while (j && elapsed[path][j-1] > dt) {
                    elapsed[path][j] = elapsed[path][j-1];
                    --j;
                }
                elapsed[path][j] = dt;
            }
            const u16 *out = cz_gl_output(c);
            if (!out) return 3;
            if (!path) {
                if (out[0] || !out[(H/2)*W+W*2/3]) return 4;
                if (which == BENCH_BANK && out[(H/2)*W+W*2/3] != (run % 2 ? 0x07e0 : 0xf81f)) return 5;
                if (which == BENCH_UINT && out[(H/2)*W+W*2/3] != (run % 2 ? 0xf800 : 0xffff)) return 6;
                if (volume && which != BENCH_TRILINEAR && which != BENCH_LAYER && out[(H/2)*W+W*2/3] != (run % 2 ? 0xf800 : 0x07e0)) return 7;
                if (which == BENCH_MATH && out[(H/2)*W+W*2/3] != 0xffff) return 8;
                if (which == BENCH_GATHER && (out[(H/2)*W+W/3] != 0x07e0 ||
                    out[(H/2)*W+W*2/3] != 0xf81f)) return 9;
                if (which == BENCH_DIV && out[(H/2)*W+W*2/3] != (run % 2 ? 0x001f : 0xffff)) return 10;
                if ((which == BENCH_HDR || which == BENCH_HALF_MIP || which == BENCH_LAYER) && out[(H/2)*W+W*2/3] != 0x07e0) return 11;
                memcpy(ref,out,W*H*2);
            } else {
                sample = out[(H/2)*W+W*2/3];
                for (unsigned i=0; i<W*H; ++i) {
                    if (which >= 2) {
                        float z = cz_webgl_probe_z(c)[i];
                        float expected = ref[i] ? .5f : 1.0f;
                        if (!(fabsf(z - expected) < .00001f) && ++zbad == 1) {
                            u32 bits;
                            memcpy(&bits, &z, sizeof(bits));
                            cz_tty_printf(tty,"depth %s at=%u rgba565=%x zbits=%08x\n",
                                          names[which],i,ref[i],bits);
                        }
                    }
                    if (ref[i] == out[i]) continue;
                    diff++;
                    int r=(ref[i]>>11)-(out[i]>>11), g=((ref[i]>>5)&63)-((out[i]>>5)&63);
                    int b=(ref[i]&31)-(out[i]&31);
                    if ((which != 1 && which != BENCH_COORD && which != BENCH_TRILINEAR && which != BENCH_FILTER) || r < -1 || r > 1 || g < -1 || g > 1 || b < -1 || b > 1)
                        ++bad;
                }
            }
            cz_yield();
        }
    }
    cz_tty_printf(tty,"native %s build_us=%u cpu_us=%u auto_us=%u draws=%u direct=%u "
                  "words=%u/%u/%u diff=%u bad=%u zbad=%u cpu_draws=%u sample=%04x rc=%d\n",
                  names[which],build,elapsed[0][RUNS/2],elapsed[1][RUNS/2],stats.draws,
                  stats.direct,stats.cs,stats.vs,stats.fs,diff,bad,zbad,stats.scalar_draws,sample,stats.error);
    return zbad || bad || (!cz_is_emulated() && (stats.scalar_draws || stats.draws != RUNS+1 || (mode == GL_TRIANGLES && stats.direct != RUNS+1) || (which == BENCH_LONG && stats.fs <= 512)));
}

static int native_bench(cz_tty_t *tty)
{
    u16 *ref = cz_malloc(128*96*sizeof(u16));
    if (!ref) return 1;
    int failed = 0;
    for (unsigned i=0; i<BENCH_COUNT; i++) {
        cz_gl_ctx_t *c = cz_gl_create(128,96);
        if (!c) { failed++; break; }
        cz_gl_begin_frame(c);
        cz_gl_buffers_only(c);
        int rc = native_case(tty,c,i,ref);
        if (rc) {
            cz_tty_printf(tty,"native case=%u failed=%d\n",i,rc);
            failed++;
        }
        bool lost = cz_gl_context_lost(c);
        cz_gl_destroy(c);
        if (lost) break;
    }
    cz_free(ref);
    cz_tty_printf(tty,"native %s failed=%d\n",cz_is_emulated() ? "reference" : "hardware",failed);
    return !!failed;
}
