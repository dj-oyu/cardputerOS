/* Pre-optimization reference, only for replay. */
static u32 original_lerp(u32 a, u32 b, unsigned f)
{
    const u32 mask=0x00ff00ffu;
    u32 lo=((a&mask)*(256-f)+(b&mask)*f)>>8;
    u32 hi=((a>>8&mask)*(256-f)+(b>>8&mask)*f);
    return (lo&mask)|(hi&~mask);
}

static void sprite_original(layer_t *dst, const u32 *src, int w, int h, const int *p)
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
            u32 top=original_lerp(s[0],s[du],tx&255);
            u32 low=original_lerp(s[dv],s[dv+du],tx&255);
            u32 color=original_lerp(top,low,ty&255);
            int alpha=color>>24;
            if (!alpha) continue;
            u16 *pixel=dst->pixels+y*dst->w+x;
            int r=color>>16&255, g=color>>8&255, blue=color&255;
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
