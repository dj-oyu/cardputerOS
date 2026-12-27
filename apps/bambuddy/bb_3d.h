/* Bambuddy 3D STL & G-code toolpath preview (pure data + ShapoGFX renderer). */
#pragma once
#include <cz/types.h>
#include <cz/gfx.h>
#include <stddef.h>

#define BB_MAX_TRIS  512
#define BB_MAX_SEGS  4096

typedef enum {
    BB_MESH_NONE = 0,
    BB_MESH_STL,
    BB_MESH_GCODE,
} bb_mesh_kind_t;

typedef struct {
    float v[3][3];
    float n[3];
} bb_tri_t;

typedef struct {
    float x0, y0, z0;
    float x1, y1, z1;
    u16   layer;
} bb_seg_t;

typedef struct {
    bb_mesh_kind_t kind;
    int   count;          /* tris (STL) or segs (GCODE) */
    int   max_layer;
    float cx, cy, cz;     /* normalized model center    */
    float inv_radius;     /* 1 / max half-extent        */
    char  label[48];
    union {
        bb_tri_t tris[BB_MAX_TRIS];
        bb_seg_t segs[BB_MAX_SEGS];
    } u;
} bb_mesh_t;

/* Streaming G-code -> 3D extrusion segment extractor (zero large RAM buffer). */
typedef struct {
    bb_mesh_t *mesh;
    char  line[128];
    int   llen;
    float cur_x, cur_y, cur_z;
    bool  have_xy;
    bool  seen_feature;   /* true once Bambu '; FEATURE:' tag is seen */
    bool  want_feature;   /* true for Outer wall / Top surface / Overhang */
    int   cur_layer;
    u32   seen_extrusions;
    u32   stride;         /* dynamic decimation stride (1, 2, 4, ...) */
} bb_gcode_stream_t;

/* Parse a binary STL buffer into `mesh` (decimated if > BB_MAX_TRIS). Returns 0 on success. */
int  bb_mesh_parse_stl(const u8 *data, size_t len, const char *label, bb_mesh_t *mesh);

/* Load a built-in calibration 3D STL mesh (for offline/demo preview). */
void bb_mesh_load_demo_stl(bb_mesh_t *mesh);

/* Streaming G-code 3D toolpath parser. */
void bb_gcode_begin(bb_gcode_stream_t *st, bb_mesh_t *mesh, const char *label);
void bb_gcode_feed(bb_gcode_stream_t *st, const u8 *chunk, size_t len);
int  bb_gcode_finish(bb_gcode_stream_t *st);

/* 3D camera parameters for interactive preview. */
typedef struct {
    float yaw;            /* radians around Z */
    float pitch;          /* radians tilt     */
    float zoom;           /* 1.0 = fit box    */
    int   progress_pct;   /* 0..100 for live layer highlight (-1 = full 100%) */
    cz_color_t tint;      /* primary filament color */
} bb_cam3d_t;

/* Render `mesh` onto a ShapoGFX surface inside rect (rx, ry, rw, rh). */
typedef struct cz_shapo cz_shapo_t;
void bb_3d_render(cz_shapo_t *s, const bb_mesh_t *mesh, const bb_cam3d_t *cam,
                  int rx, int ry, int rw, int rh);
