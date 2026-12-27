/* Internal helpers shared by gfx.c and text.c (gui/gfx only). */
#pragma once
#include <cz/gfx.h>

cz_gfx_ctx_t *cz__gfx_ctx(void);   /* the caller's context (default: LCD) */
cz_gfx_t *cz__gfx_target(void);    /* its current drawing target */
/* Add the intersection of [x0,x1)x[y0,y1) with the target clip to its dirty region. */
void cz__gfx_mark(cz_gfx_t *g, int x0, int y0, int x1, int y1);
/* Draw a 1-bpp bitmap (stride (w+7)/8) clipped, without dirty marking (logical). */
void cz__gfx_bits(cz_gfx_t *g, int x, int y, int w, int h, const u8 *bits, cz_color_t fg);
void cz__gfx_fill(cz_gfx_t *g, int x, int y, int w, int h, cz_color_t c);   /* no dirty marking */
/* Blend an 8-bit coverage bitmap at PHYSICAL position x, y (no dirty marking). */
void cz__gfx_alpha_phys(cz_gfx_t *g, int x, int y, int w, int h, int pitch, const u8 *alpha, cz_color_t fg);

/* ---- shadow drawing (cz_gfx_ctx_set_shadow) --------------------------------
 * A public drawing call aimed at its context's own screen runs twice: on the
 * screen, then with the shadow's screen as the target (the screen's clip
 * copied over).  Calls nested inside either pass draw once, on that pass's
 * target.  CZ__SHADOWED(void|ret, name, params, args) defines the public
 * function `name` around a static body `name##_1` that follows it; a value
 * is returned from the first pass (the context's own screen). */
typedef struct {
    cz_gfx_ctx_t *cx;
    cz_rect_t clip;            /* the shadow screen's own clip, put back after */
} cz__shadow_t;
bool cz__gfx_shadow_enter(cz__shadow_t *t);   /* true: draw twice */
void cz__gfx_shadow_swap(cz__shadow_t *t);    /* second pass: target = the shadow */
void cz__gfx_shadow_leave(cz__shadow_t *t);

#define CZ__SHADOWED_VOID(name, params, args) \
    static void name##_1 params;                \
    void name params                            \
    {                                           \
        cz__shadow_t t_;                        \
        if (cz__gfx_shadow_enter(&t_)) {        \
            name##_1 args;                      \
            cz__gfx_shadow_swap(&t_);           \
            name##_1 args;                      \
            cz__gfx_shadow_leave(&t_);          \
        } else {                                \
            name##_1 args;                      \
        }                                       \
    }                                           \
    static void name##_1 params

#define CZ__SHADOWED_RET(type, name, params, args) \
    static type name##_1 params;                   \
    type name params                               \
    {                                              \
        cz__shadow_t t_;                           \
        if (!cz__gfx_shadow_enter(&t_))            \
            return name##_1 args;                  \
        type r_ = name##_1 args;                   \
        cz__gfx_shadow_swap(&t_);                  \
        (void)name##_1 args;                       \
        cz__gfx_shadow_leave(&t_);                 \
        return r_;                                 \
    }                                              \
    static type name##_1 params
