#pragma once
#include "../../include/cz/sprite.h"

static void sprite_draw(layer_t *dst, const u32 *src, int w, int h, const int *p)
{
    // Specialize the common case so ordinary sprites keep one scale per axis.
    if (!p[8]) cz_sprite_project(dst->pixels,dst->w,0,0,dst->w,dst->h,src,w,h,p,0.f);
    else cz_sprite_project(dst->pixels,dst->w,0,0,dst->w,dst->h,src,w,h,p,p[8]/4096.f);
}
