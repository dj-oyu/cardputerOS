#pragma once
#include "../../include/cz/mesh.h"

static bool mesh_draw(layer_t *dst,const void *tex,int w,int h,const int16_t *xy,
                      int cols,int rows,bool sprite,bool mirror,int origin)
{
    cz_mesh_target_t target={.pixels=dst->pixels,.stride=dst->w,.w=dst->w,.h=dst->h};
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
    target.rgba=dst->rgba;
#endif
    return cz_mesh_draw(&target,tex,w,h,xy,cols,rows,sprite,mirror,origin);
}
