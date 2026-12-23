/* Independent premultiplied BGRA sprites. Local pivot is the centre.
 * Inverse sample each layer so semi-transparent edges blend exactly once. */
#pragma once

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

static void sprite_draw(layer_t *dst, const u32 *src, int w, int h, const int *p)
{
    float cx=p[2]/16.f, cy=p[3]/16.f, width=p[4]/16.f, height=p[5]/16.f;
    float a=p[6]/4096.f, b=p[7]/4096.f;
    float rx=(__builtin_fabsf(a*width)+__builtin_fabsf(b*height))*.5f+1;
    float ry=(__builtin_fabsf(b*width)+__builtin_fabsf(a*height))*.5f+1;
    int right=CZ_MIN(dst->w,(int)(cx+rx)), bottom=CZ_MIN(dst->h,(int)(cy+ry));
    float sx=w/width, sy=h/height;
    for (int y=CZ_MAX(0,(int)(cy-ry));y<bottom;++y) {
        for (int x=CZ_MAX(0,(int)(cx-rx));x<right;++x) {
            float dx=x+.5f-cx, dy=y+.5f-cy;
            float u=(dx*a+dy*b)*sx+w*.5f, v=(dy*a-dx*b)*sy+h*.5f;
            if (u<0 || v<0 || u>=w || v>=h) continue;
            int tx=CZ_CLAMP((int)(u*256)-128,0,(w-1)*256);
            int ty=CZ_CLAMP((int)(v*256)-128,0,(h-1)*256);
            int i=tx>>8, j=ty>>8, du=i+1<w, dv=j+1<h ? w : 0;
            const u32 *s=src+j*w+i;
            u64 top=sprite_lerp(sprite_expand(s[0]),sprite_expand(s[du]),tx&255);
            u64 low=sprite_lerp(sprite_expand(s[dv]),sprite_expand(s[dv+du]),tx&255);
            u64 color=sprite_lerp(top,low,ty&255);
            int alpha=color>>48;
            if (!alpha) continue;
            u16 *pixel=dst->pixels+y*dst->w+x;
            int r=color>>16&255, g=color>>32&255, blue=color&255;
            if (alpha<255) {
                int inv=255-alpha;
                r=CZ_MIN(255,r+((*pixel>>11)*inv+15)/31);
                g=CZ_MIN(255,g+(((*pixel>>5)&63)*inv+31)/63);
                blue=CZ_MIN(255,blue+((*pixel&31)*inv+15)/31);
            }
            *pixel=CZ_RGB(r,g,blue);
        }
    }
}
