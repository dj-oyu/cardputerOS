/* lib/tgl/gl1.c: OpenGL 1.x for sketches, on top of TinyGL (cz/gl.h). */
#pragma once
#include <cz/gl.h>
#include <cz/v3d.h>
#include "tgl_priv.h"

enum {                                  /* gl1_state_t.on                     */
    ON_LIGHTING = 1u << 8, ON_COLMAT = 1u << 9, ON_DEPTH = 1u << 10, ON_CULL = 1u << 11, ON_BLEND = 1u << 12,
    ON_ALPHA = 1u << 13, ON_FOG = 1u << 14, ON_TEX = 1u << 15, ON_SCISSOR = 1u << 16, ON_OFFSET_FILL = 1u << 17,
    ON_OFFSET_LINE = 1u << 18, ON_OFFSET_POINT = 1u << 19, ON_GEN_S = 1u << 20, ON_GEN_T = 1u << 21, ON_STIPPLE = 1u << 22,
    ON_ROUND = 1u << 23, ON_LIGHTS = 255u,                      /* bits 0-7: GL_LIGHT0..7 */
};

typedef struct { float amb[4], diff[4], spec[4], emis[4], shine; } gl1_mat_t;
typedef struct { float amb[4], diff[4], spec[4], pos[4], dir[3], exp, cut, att[3]; } gl1_light_t;

/* What glPushAttrib() saves; its bits choose among the parts. */
typedef struct {
    u32 on;
    struct { float color[4], normal[3], st[2], raster[4], raster_color[4]; bool raster_ok; } cur;
    struct { float size; } point;
    struct { float width; u32 factor, pattern; } line;
    struct { int cull, front, mode[2]; float offs[2]; } poly;
    struct { gl1_light_t l[8]; gl1_mat_t m[2]; float ambient[4]; bool local, two_side, flat; int track, track_face; } light;
    struct { int mode; float color[4], density, start, end; } fog;
    struct { int func; bool mask; float clear; } depth;
    struct { int xywh[4]; } view;
    struct { int src, dst, eq, alpha; float ref, clear[4]; u32 mask; } color;      /* mask: r g b a not written */
    struct { int bound, env; float env_color[4]; int gen[2]; float plane[2][2][4]; } tex;      /* [s t][object eye] */
    struct { int xywh[4]; } scissor;
} gl1_state_t;

typedef struct { int hw; u32 w, h; u8 base; bool used, built, named, make; int min, mag, wrap[2]; } gl1_tex_t;
typedef struct { u32 *at; u32 n, cap; } gl1_list_t;
typedef struct { bool on; u32 addr; int size, type, stride; } gl1_array_t;

/* A vertex of a primitive that is put together here. */
typedef struct { float p[3], c[2][4], st[2]; } gl1_vert_t;

#define GL1_TEXTURES 128
#define GL1_LISTS    1024
#define GL1_ATTRIBS  16
#define GL1_BATCH    96
typedef struct {
    gl1_state_t s;
    bool changed;                       /* the draw states below are old      */
    bool moved;                         /* only their matrices are            */
    bool known;                         /* filled primitives are TinyGL's own, its state is set: a matrix changes neither */
    bool cleared;                       /* glClear in this frame              */
    /* between glBegin and glEnd */
    int  mode;
    bool fast, fast_lit, fast_color;    /* TinyGL's own glVertex3f() does it  */
    bool quick;                         /* fast, and no list is recorded: the calls write to `now` */
    float *now;                         /* cz_gl_current()                    */
    bool nothing;                       /* culled or masked: draws nothing    */
    bool edge;
    u32  n;
    gl1_vert_t v[4];
    /* derived by prepare() */
    float mv[16], mvp[16], nmat[9];
    bool lit, textured, gen, cpu_fog, sides;
    cz_v3d_gl_draw_t tri, flat;         /* object space / window space        */
    cz_v3d_gl_vertex_t batch[GL1_BATCH];
    u32  nbatch, batch_how;             /* CZ_V3D_HOW_LINES..., 0: triangles  */
    bool batch_flat, batch_strip, batch_new;
    int  poly_side;                     /* of the last triangle, -1: culled     */
    bool strip;                         /* this primitive goes out as a strip */
    u32  nstrip;                        /* vertices of the strip draw so far, 0: it cannot go on */
    cz_v3d_gl_draw_t strip_state;
    cz_v3d_gl_vertex_t strip_end;
    float dash;                         /* pixels into the line stipple       */
    /* objects */
    gl1_tex_t tex[GL1_TEXTURES];        /* [0] is never used                  */
    int  trash[GL1_TEXTURES]; u32 ntrash;
    int  unpack, row_length;
    gl1_list_t list[GL1_LISTS];
    bool taken[GL1_LISTS];
    int  recording, list_base, depth;   /* list number or 0                   */
    bool also_run;
    u32  list_bytes;
    gl1_array_t arr[4];                 /* vertex normal colour texcoord      */
    struct { u32 mask; gl1_state_t s; } *stack;
    u32  nstack;
    u32  strings[5];
    int  win[2];                        /* the size the sketch sees           */
    float scale, at[2];                 /* screen = window * scale + at       */
} gl1_t;

struct tgl_run;
bool gl1_open(struct tgl_run *r);
void gl1_close(struct tgl_run *r);
void gl1_begin_frame(struct tgl_run *r);
void gl1_end_frame(struct tgl_run *r);      /* before cz_gl_end_frame()       */
void gl1_window(struct tgl_run *r, int w, int h);
void gl1_drawn(struct tgl_run *r);          /* the V3D is done with the frame */

/* For glut.c: as the functions of that name, lists included. */
void gl1_glBegin(tgl_vm_t *vm, int mode);
void gl1_glEnd(tgl_vm_t *vm);
void gl1_glVertex(tgl_vm_t *vm, float x, float y, float z);
void gl1_glNormal(tgl_vm_t *vm, float x, float y, float z);
void gl1_glColor(tgl_vm_t *vm, float r, float g, float b);
void gl1_glTexCoord(tgl_vm_t *vm, float s, float t);
/* A glyph at the raster position, which moves on by `advance` pixels. */
void gl1_raster_move(tgl_vm_t *vm, float dx, float dy);
void gl1_glTranslate(tgl_vm_t *vm, float x, float y, float z);
void gl1_glyph(tgl_vm_t *vm, int font, int ch);
