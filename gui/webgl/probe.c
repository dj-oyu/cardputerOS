/* End-to-end programmable profile probe. No direct access to the shader IR. */
#include <cz/gl.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <string.h>

static int check_program(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    const char *vs =
        "attribute vec2 pos; uniform vec2 scale; varying vec2 uv; varying float mask;"
        "void main(){uv=pos*0.5+0.5; mask=uv.x; gl_Position=vec4(pos*scale,0.0,1.0);}";
    const char *fs =
        "precision mediump float; varying float mask; varying vec2 uv;"
        "uniform sampler2D image; uniform float cutoff;"
        "float gain(float x){for(int i=0;i<3;i++){x=x*0.5;}return x;}"
        "void main(){if(mask<cutoff)discard;"
        "gl_FragColor=texture2D(image,uv)*vec4(gain(8.0),uv.y,gl_FragCoord.x/64.0,1.0);}";
    char log[192] = {0};
    unsigned p = glCreateProgram(), shaders[2];
    glMaxShaderCompilerThreadsKHR(1);
    for (int i = 0; i < 2; ++i) {
        shaders[i] = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(shaders[i], 1, i ? &fs : &vs, NULL);
        glCompileShader(shaders[i]);
        glAttachShader(p, shaders[i]);
    }
    glBindAttribLocation(p, 3, "pos");
    glLinkProgram(p);
    int ok = 0;
    for (int i = 0; i < 2; i++) {
        glGetShaderiv(shaders[i], GL_COMPILE_STATUS, &ok);
        if (!ok) {
            glGetShaderInfoLog(shaders[i], sizeof(log), NULL, log);
            cz_tty_printf(tty, "compile stage=%d %s\n", i, log);
            return 1;
        }
    }
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        cz_tty_printf(tty, "link %s\n", log);
        return 2;
    }
    for (int i = 0; i < 2; i++) {
        glDetachShader(p, shaders[i]);
        glDeleteShader(shaders[i]);
    }
    glUseProgram(p);
    if (glGetAttribLocation(p, "pos") != 3) return 3;
    glUniform2f(glGetUniformLocation(p, "scale"), 1, 1);
    glUniform1i(glGetUniformLocation(p, "image"), 1);
    int loc = glGetUniformLocation(p, "cutoff");
    if (loc < 0) return 4;
    unsigned id = 0;
    glGenTextures(1, &id);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, id);
    const u8 tex[] = {0,255,255,255, 255,255,255,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,1,0,GL_RGBA,GL_UNSIGNED_BYTE,tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    cz_gl_buffers_only(ctx);
    const float pos[] = {-1,-1, 1,-1, 1,1, -1,1};
    const u16 idx[] = {0,1,2, 0,2,3};
    unsigned buffers[2] = {0};
    glGenBuffers(2,buffers);
    glBindBuffer(GL_ARRAY_BUFFER,buffers[0]);
    glBufferData(GL_ARRAY_BUFFER,sizeof(pos),pos,GL_STATIC_DRAW);
    glVertexAttribPointer(3,2,GL_FLOAT,false,0,NULL);
    glEnableVertexAttribArray(3);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(idx),idx,GL_STATIC_DRAW);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glClearColor(1,0,1,1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUniform1f(loc,.5f);
    glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,NULL);
    u8 left[4] = {0}, right[4] = {0}, bottom[4] = {0};
    glReadPixels(16,48,1,1,GL_RGBA,GL_UNSIGNED_BYTE,left);
    glReadPixels(48,48,1,1,GL_RGBA,GL_UNSIGNED_BYTE,right);
    glReadPixels(48,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,bottom);
    if (left[0]!=255 || left[1] || left[2]!=255 || right[0]!=255 ||
        right[1]<185 || right[1]>200 || right[2]<185 || right[2]>200 ||
        bottom[1]<58 || bottom[1]>72) {
        cz_tty_printf(tty, "pixels left=%u,%u,%u right=%u,%u,%u bottomG=%u\n",
                      left[0],left[1],left[2],right[0],right[1],right[2],bottom[1]);
        return 5;
    }
    /* Equal depth must pass only where discard left the depth untouched. */
    glUniform1f(loc,0);
    glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,NULL);
    cz_gl_fence_t f = cz_gl_submit(ctx);
    if (!f || cz_gl_fence_wait(f,5000)) return 6;
    glReadPixels(16,48,1,1,GL_RGBA,GL_UNSIGNED_BYTE,left);
    if (left[0] || left[1]<185 || left[1]>200 || left[2]<58 || left[2]>72) return 7;
    if (glGetError() || cz_gl_triangles_last(ctx)!=4) return 8;

    unsigned bad = glCreateShader(GL_FRAGMENT_SHADER);
    const char *mismatch = "precision mediump float; varying vec3 uv; void main(){gl_FragColor=vec4(uv,1.0);}";
    glShaderSource(bad,1,&mismatch,NULL);
    glCompileShader(bad);
    glGetShaderiv(bad,GL_COMPILE_STATUS,&ok);
    if (!ok) return 9;
    unsigned other = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(v,1,&vs,NULL);
    glCompileShader(v);
    glAttachShader(other,v);
    glAttachShader(other,bad);
    glLinkProgram(other);
    glGetProgramiv(other,GL_LINK_STATUS,&ok);
    glGetProgramInfoLog(other,sizeof(log),NULL,log);
    return ok || !strstr(log,"mismatch") ? 10 : 0;
}

#include "cube.inc"
#include "native_bench.inc"
#include "array_probe.inc"
#include "material_probe.inc"
#include "attachment_probe.inc"
#include "cube_map_probe.inc"
#include "instances_probe.inc"
#include "coverage_probe.inc"
#include "queries_probe.inc"
#include "probe_c30.inc"
#include "resize_probe.inc"
#include "rgba_probe.inc"
#include "sweep.inc"
#include "probe_texnative.inc"
#include "probe_es.inc"
#include "probe_storage.inc"
#include "probe_derivatives.inc"
#include "probe_samplers.inc"
#include "probe_uniforms.inc"
#include "probe_float.inc"
#include "probe_uint.inc"
#include "probe_mrt.inc"
#include "probe_formats.inc"
#include "probe_passes.inc"
#include "probe_zs.inc"
#include "probe_wide.inc"
#include "probe_lines.inc"
#include "probe_matrix.inc"

static int webgl_test(cz_tty_t *tty, int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1],"sweep")) return sweep_test(tty,false);
    if (argc == 2 && !strcmp(argv[1],"fast")) return sweep_test(tty,true);
    if (argc == 2 && !strcmp(argv[1],"native")) return native_bench(tty);
    if (argc == 2 && !strcmp(argv[1],"matrix")) return probe_matrix(tty);
    if (argc == 2 && !strcmp(argv[1],"stride")) return cube_stride(tty);
    if (argc == 2 && !strcmp(argv[1],"cube")) return cube_test(tty);
    if (argc == 2 && !strcmp(argv[1],"resize")) return resize_test(tty);
    if (argc == 2 && !strcmp(argv[1],"rgba")) return rgba_test(tty);
    if (argc == 2 && !strcmp(argv[1],"texnative")) {
        int stage = probe_texnative();
        cz_tty_printf(tty, "webgltest texnative %s stage=%d\n", stage ? "FAIL" : "PASS", stage);
        return !!stage;
    }
    bool mrt = argc == 2 && !strcmp(argv[1],"mrt");
    bool es = argc == 2 && !strcmp(argv[1],"es");
    bool budget = argc == 2 && !strcmp(argv[1],"budget");
    bool lines = argc == 2 && !strcmp(argv[1],"lines");
    bool wide = argc == 2 && !strcmp(argv[1],"wide");
    bool zs = argc == 2 && !strcmp(argv[1],"zs");
    bool passes = zs || (argc == 2 && !strcmp(argv[1],"passes"));
    bool materials = argc == 2 && !strcmp(argv[1], "materials");
    int (*probe)(cz_tty_t *) = NULL;
    if (argc == 2 && !lines && !wide && !mrt && !materials && !passes && !es && !budget) {
        if (!strcmp(argv[1], "arrays")) probe = check_arrays;
        else if (!strcmp(argv[1], "attachments")) probe = check_attachments;
        else if (!strcmp(argv[1], "cube_map")) probe = check_cube_map;
        else if (!strcmp(argv[1], "instances")) probe = check_instances;
        else if (!strcmp(argv[1], "coverage")) probe = check_coverage;
        else if (!strcmp(argv[1], "queries")) probe = check_queries;
        else if (!strcmp(argv[1], "c30")) probe = probe_c30;
        else if (!strcmp(argv[1], "derivatives")) probe = probe_derivatives;
        else if (!strcmp(argv[1], "samplers")) probe = probe_samplers;
        else if (!strcmp(argv[1], "uniforms")) probe = probe_uniforms;
        else if (!strcmp(argv[1], "float")) probe = probe_float;
        else if (!strcmp(argv[1], "uint")) probe = probe_uint;
        else if (!strcmp(argv[1], "formats")) probe = probe_formats;
        else if (!strcmp(argv[1], "storage")) probe = probe_storage;
        else return 2;
    } else if (argc != 1 && !lines && !wide && !mrt && !materials && !passes && !es && !budget) return 2;
    cz_gl_ctx_t *c = cz_gl_create(64,64);
    if (!c) return 1;
    cz_gl_begin_frame(c);
    int stage = lines ? probe_lines(tty,c) : wide ? probe_wide(tty,c) : mrt ? probe_mrt(tty,c) : budget ? probe_budget(c) : es ? probe_es(tty,c) : zs ? probe_zs(tty,c) : passes ? probe_passes(tty,c) : materials ? check_materials(tty, c) : probe ? probe(tty) : check_program(tty,c);
    int error = glGetError();
    gl_native_stats routes = cz_webgl_probe_native(c,false);
    if (!cz_is_emulated() && !stage && routes.scalar_draws) stage = 90;
    if (!cz_is_emulated() && (routes.draws || routes.scalar_draws))
        cz_tty_printf(tty,"routes native=%u scalar=%u submits=%u feedback=%u\n",
                      routes.draws,routes.scalar_draws,routes.submits,routes.feedback_jobs);
    cz_gl_destroy(c);
    cz_tty_printf(tty,"webgltest%s%s %s stage=%d error=%d\n", argc == 2 ? " " : "", argc == 2 ? argv[1] : "",
                  stage || error ? "FAIL" : "PASS",stage,error);
    return !!(stage || error);
}
CZ_SHELL_CMD(webgltest, "webgltest [es|storage|formats|mrt|uint|float|uniforms|samplers|derivatives|budget|lines|wide|passes|zs|texnative|arrays|materials|attachments|cube_map|instances|coverage|queries|c30|resize|rgba|stride|cube|native|matrix|sweep|fast] - linked GLSL stages, texture, interpolation and discard", webgl_test);
