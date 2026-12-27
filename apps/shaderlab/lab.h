/* Shader Lab renderer: C interface of lab.cpp.  Nothing here calls the kernel;
 * lab_render() may run on every core at once, with a different ctx on each. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAB_W        320
#define LAB_H        158                /* the app area */
#define LAB_CTXS     4                  /* one render context per core */
#define LAB_SHADERS  6
#define LAB_MODELS   3

typedef struct lab lab_t;

typedef struct {
    int   shader, model;
    float time;                         /* seconds: waves, lava */
    float angle;                        /* radians: rotation of the model */
} lab_scene_t;

typedef struct {
    int triangles;                      /* in the scene, after culling */
    int dropped;                        /* triangles, spans and shaders that did not fit */
} lab_stats_t;

const char *lab_shader_name(int shader);
const char *lab_model_name(int model);

size_t lab_size(void);                  /* bytes lab_init() needs, 16-byte aligned */
lab_t *lab_init(void *mem);
void   lab_begin(lab_t *lab, const lab_scene_t *scene);
/* Rows y .. y+h-1 into a LAB_W x LAB_H RGB565 picture */
void   lab_render(lab_t *lab, int ctx, int y, int h, uint16_t *pixels);
void   lab_end(lab_t *lab, lab_stats_t *stats);

#ifdef __cplusplus
}
#endif
