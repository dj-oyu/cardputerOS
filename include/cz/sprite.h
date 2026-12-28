/* Independent premultiplied BGRA sprites. Local pivot is the centre.
 * Inverse sample each layer so semi-transparent edges blend exactly once. */
#pragma once
/* Shared by the freestanding Canvas sampler test, native widgets and Oxide.
 * Caller supplies CZ_RGB, CZ_CLAMP and integer types. Bounds are half-open.
 * p[2..5] is the centre and signed size in sixteenths of a pixel, p[6..7]
 * the cosine and sine scaled by 4096. */

/* Place B,R,G,A in separate 16-bit lanes. Each weighted sum is at
 * most 255*256, so no carry reaches the neighbouring channel. */
static u64 sprite_expand(u32 c)
{
    return (c|((u64)c<<24)) & 0x00ff00ff00ff00ffULL;
}

static u64 sprite_lerp(u64 a, u64 b, unsigned f)
{
    return ((a*(256-f)+b*f)>>8) & 0x00ff00ff00ff00ffULL;
}

static inline u64 sprite_filter(const u32 *src, int w, int h, float u, float v)
{
    int tx=CZ_CLAMP((int)(u*256)-128,0,(w-1)*256);
    int ty=CZ_CLAMP((int)(v*256)-128,0,(h-1)*256);
    int i=tx>>8, j=ty>>8, du=i+1<w, dv=j+1<h ? w : 0;
    const u32 *s=src+j*w+i;
    u64 top=sprite_lerp(sprite_expand(s[0]),sprite_expand(s[du]),tx&255);
    u64 low=sprite_lerp(sprite_expand(s[dv]),sprite_expand(s[dv+du]),tx&255);
    return sprite_lerp(top,low,ty&255);
}

static inline void sprite_sample(u16 *pixel, const u32 *src, int w, int h, float u, float v)
{
    u64 color=sprite_filter(src,w,h,u,v);
    int alpha=color>>48;
    if (!alpha) return;
    int r=color>>16&255, g=color>>32&255, blue=color&255;
    if (alpha<255) {
        int inv=255-alpha;
        r=CZ_MIN(255,r+((*pixel>>11)*inv+15)/31);
        g=CZ_MIN(255,g+(((*pixel>>5)&63)*inv+31)/63);
        blue=CZ_MIN(255,blue+((*pixel&31)*inv+15)/31);
    }
    *pixel=CZ_RGB(r,g,blue);
}

static inline __attribute__((always_inline)) void cz_sprite_project(
    u16 *pixels, int stride, int x0, int y0, int x1, int y1,
    const u32 *src, int w, int h, const int *p, float split)
{
    float cx=p[2]/16.f, cy=p[3]/16.f, width=p[4]/16.f, height=p[5]/16.f;
    float a=p[6]/4096.f, b=p[7]/4096.f;
    // Project both halves about the same local pivot. One inverse sample
    // per pixel avoids seams and double blending along the centre line.
    float extent=width*(1+__builtin_fabsf(split));
    float rx=(__builtin_fabsf(a*extent)+__builtin_fabsf(b*height))*.5f+1;
    float ry=(__builtin_fabsf(b*extent)+__builtin_fabsf(a*height))*.5f+1;
    int right=CZ_MIN(x1,(int)(cx+rx)), bottom=CZ_MIN(y1,(int)(cy+ry));
    float sx=w/width, sy=h/height;
    float left=sx/(1+split), rightScale=sx/(1-split);
    for (int y=CZ_MAX(y0,(int)(cy-ry));y<bottom;++y) {
        for (int x=CZ_MAX(x0,(int)(cx-rx));x<right;++x) {
            float dx=x+.5f-cx, dy=y+.5f-cy;
            float lateral=dx*a+dy*b;
            float u=lateral*(lateral<0?left:rightScale)+w*.5f, v=(dy*a-dx*b)*sy+h*.5f;
            if (u<0 || v<0 || u>=w || v>=h) continue;
            sprite_sample(pixels+y*stride+x,src,w,h,u,v);
        }
    }
}
