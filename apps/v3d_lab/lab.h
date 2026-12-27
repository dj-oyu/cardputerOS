#pragma once
#include <cz/v3d.h>

#define CZ_LAB_CAP 1536u
typedef struct {
    cz_v3d_nv_vertex_t *verts;
    u32 count, mode;
    bool depth, cull;
    u16 clear;
} cz_lab_scene_t;

void cz_lab_terrain(cz_lab_scene_t *s, unsigned frame);
void cz_lab_tunnel(cz_lab_scene_t *s, unsigned frame);
void cz_lab_ribbon(cz_lab_scene_t *s, unsigned frame);
void cz_lab_tiles(cz_lab_scene_t *s, unsigned frame);
void cz_lab_depth(cz_lab_scene_t *s, unsigned frame);
void cz_lab_overdraw(cz_lab_scene_t *s, unsigned frame);
void cz_lab_particles(cz_lab_scene_t *s, unsigned frame);
void cz_lab_cloth(cz_lab_scene_t *s, unsigned frame);
void cz_lab_city(cz_lab_scene_t *s, unsigned frame);
void cz_lab_torus(cz_lab_scene_t *s, unsigned frame);
void cz_lab_eclipse(cz_lab_scene_t *s, unsigned frame);
void cz_lab_subpixel(cz_lab_scene_t *s, unsigned frame);
void cz_lab_zfight(cz_lab_scene_t *s, unsigned frame);
void cz_lab_seams(cz_lab_scene_t *s, unsigned frame);
void cz_lab_perspective(cz_lab_scene_t *s, unsigned frame);
void cz_lab_clip(cz_lab_scene_t *s, unsigned frame);
void cz_lab_listquad(cz_lab_scene_t *s, unsigned frame);
void cz_lab_strip(cz_lab_scene_t *s, unsigned frame);
void cz_lab_fan(cz_lab_scene_t *s, unsigned frame);
void cz_lab_winding(cz_lab_scene_t *s, unsigned frame);
void cz_lab_reject(cz_lab_scene_t *s, unsigned frame);

typedef struct {
    const char *name;
    void (*build)(cz_lab_scene_t *, unsigned);
    u32 shader;
} cz_lab_experiment_t;

extern const cz_lab_experiment_t cz_lab_experiments[];
extern const unsigned cz_lab_count;
