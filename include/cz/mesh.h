/* Regular UV lattice, projected XY pairs in signed Q4 screen pixels.
 * No pointers are retained across JS calls. Sample at LCD pixel centres. */
#pragma once
#include <stdint.h>
#include "sprite.h"

/* Clip limits are exclusive. The image pointer for sprites includes its
 * four-byte dimensions header, just like Canvas drawSpriteMesh. */
typedef struct {
    u16 *pixels;
    int stride,x0,y0,w,h;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
    u32 *rgba;
#endif
} cz_mesh_target_t;

static u32 mesh_mix(u32 a, u32 b, unsigned f)
{
    const u32 mask=0x07e0f81fu;
    return (((a* (32-f) + b*f) >> 5) & mask);
}

static u32 mesh_channels(u16 p)
{
    return (p | ((u32)p<<16)) & 0x07e0f81fu;
}

static u32 mesh_sample(const u16 *tex, int w, int h, int u, int v)
{
    u=CZ_CLAMP(u-16,0,(w-1)*32);
    v=CZ_CLAMP(v-16,0,(h-1)*32);
    int x=u>>5, y=v>>5, dx=x+1<w, dy=y+1<h ? w : 0;
    const u16 *p=tex+y*w+x;
    u32 a=mesh_mix(mesh_channels(p[0]),mesh_channels(p[dx]),u&31);
    u32 b=mesh_mix(mesh_channels(p[dy]),mesh_channels(p[dy+dx]),u&31);
    return mesh_mix(a,b,v&31);
}

static bool cz_mesh_draw(const cz_mesh_target_t *dst, const void *tex, int w, int h,
                      const int16_t *xy, int cols, int rows, bool sprite, bool mirror, int origin)
{
    /* Both triangles start at the right angle, UV legs parallel to texture axes. */
    int stride=2*(cols+1), budget=16*CZ_LCD_WIDTH*CZ_LCD_HEIGHT;
    for (int j=0; j<rows; ++j) for (int i=0; i<cols; ++i) for (int k=0; k<2; ++k) {
        int sign=k ? -1 : 1;
        const int16_t *a=xy+(j+k)*stride+2*(i+k), *b=a+sign*2, *c=a+sign*stride;
        int x0=CZ_MAX(dst->x0,CZ_MIN(a[0],CZ_MIN(b[0],c[0]))/16);
        int y0=CZ_MAX(dst->y0,CZ_MIN(a[1],CZ_MIN(b[1],c[1]))/16-origin);
        int x1=CZ_MIN(dst->w,(CZ_MAX(a[0],CZ_MAX(b[0],c[0]))+15)/16);
        int y1=CZ_MIN(dst->h,(CZ_MAX(a[1],CZ_MAX(b[1],c[1]))+15)/16-origin);
        if (x1<=x0 || y1<=y0) continue;
        budget-=(x1-x0)*(y1-y0);
        if (budget<0) return false;
        int bx=b[0]-a[0], by=b[1]-a[1], cx=c[0]-a[0], cy=c[1]-a[1];
        int det=bx*cy-by*cx;
        if (det<=0) continue;
        // Top-left rule for alpha: each shared edge has exactly one owner.
        int minS=sprite && !(cy>0 || (!cy && cx<0));
        int minT=sprite && !(by<0 || (!by && bx>0));
        int maxST=det-(sprite && !(cy<by || (cy==by && cx>bx)));
        float du=(float)(sign*w*32)/(cols*(float)det), dv=(float)(sign*h*32)/(rows*(float)det);
        float u=(i+k)*(float)(w*32)/cols, v=(j+k)*(float)(h*32)/rows;
        for (int y=y0; y<y1; ++y) {
            int dx=x0*16+8-a[0], dy=(y+origin)*16+8-a[1];
            int s=dx*cy-dy*cx, t=dy*bx-dx*by;
            for (int x=x0; x<x1; ++x,s+=cy*16,t-=by*16) {
                if (s<minS || t<minT || s+t>maxST) continue;
                if (sprite) {
                    float tu=(u+s*du)/32.f, tv=(v+t*dv)/32.f;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
                    if (dst->rgba) {
                        u64 rgba=sprite_filter((const u32 *)tex+1,w,h,mirror?w-tu:tu,tv);
                        u32 *out=&dst->rgba[y*dst->stride+x];
                        unsigned inv=255-(unsigned)(rgba>>48);
                        if (inv!=255) {
                            u32 result=0;
                            for (int k2=0;k2<4;k2++) {
                                unsigned v2=((rgba>>(k2*16))&255)+(((*out>>(k2*8))&255)*inv+127)/255;
                                result|=CZ_MIN(v2,255u)<<(k2*8);
                            }
                            *out=result;
                        }
                        continue;
                    }
#endif
                    sprite_sample(dst->pixels+y*dst->stride+x,(const u32 *)tex+1,w,h,mirror?w-tu:tu,tv);
                    continue;
                }
                int tx=(int)(u+s*du), ty=(int)(v+t*dv);
                u32 rgb;
                if (w>=dst->w*2 && h>=dst->h*2) {
                    /* Four taps for reduced pixel art to suppress crawling edges. */
                    rgb=(mesh_sample(tex,w,h,tx-21,ty-21)+mesh_sample(tex,w,h,tx+21,ty-21)
                        +mesh_sample(tex,w,h,tx-21,ty+21)+mesh_sample(tex,w,h,tx+21,ty+21)
                        +0x00401002u)>>2;
                    rgb&=0x07e0f81fu;
                } else rgb=mesh_sample(tex,w,h,tx,ty);
                dst->pixels[y*dst->stride+x]=(u16)(rgb | (rgb>>16));
            }
        }
    }
    return true;
}
