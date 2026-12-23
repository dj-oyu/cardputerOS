/* Standalone host check for the Canvas sprite path used by B1. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef struct { u16 *pixels; int w,h; } layer_t;
#define CZ_MIN(a,b) ((a)<(b)?(a):(b))
#define CZ_MAX(a,b) ((a)>(b)?(a):(b))
#define CZ_CLAMP(x,a,b) CZ_MAX(a,CZ_MIN(x,b))
#define CZ_RGB(r,g,b) ((u16)((((r)&248)<<8)|(((g)&252)<<3)|((b)>>3)))
#include "../../../../lib/node/sprite.h"
#include "sprite-original.h"

static u32 next(void)
{
    static u32 state=1234;
    return state=1664525u*state+1013904223u;
}

int main(void)
{
    /* Exercise every coefficient and endpoint pair in each channel,
     * with neighbouring lanes varying in different directions. */
    for (u32 x=0;x<256;x++) for (u32 y=0;y<256;y++) {
        u32 a=x*0x01010101u ^ 0xff5500aau;
        u32 b=y*0x01010101u ^ 0x115aff00u;
        for (unsigned f=0;f<256;f++) {
            u64 v=sprite_lerp(sprite_expand(a),sprite_expand(b),f);
            u32 bgra=(u32)v | (u32)(v>>24);
            if (bgra!=original_lerp(a,b,f)) return 1;
        }
    }
    u32 src[17*13];
    u16 ref[23*19], out[23*19];
    layer_t old={ref,23,19}, cur={out,23,19};
    for (int n=0;n<4096;n++) {
        int w=1+n%17, h=1+n%13;
        for (int i=0;i<w*h;i++) src[i]=next();
        for (int i=0;i<23*19;i++) ref[i]=out[i]=(u16)next();
        int p[8]={0};
        p[2]=(int)(next()%500)-64;
        p[3]=(int)(next()%420)-64;
        p[4]=(1+(int)(next()%512))*(n&1?-1:1);
        p[5]=(1+(int)(next()%400))*(n&2?-1:1);
        p[6]=n&4?4096:3547;
        p[7]=n&4?0:2048;
        sprite_original(&old,src,w,h,p);
        sprite_draw(&cur,src,w,h,p);
        if (memcmp(ref,out,sizeof(ref))) return 2;
    }
    puts("OK: 16777216 interpolations, 4096 transforms");
    return 0;
}
