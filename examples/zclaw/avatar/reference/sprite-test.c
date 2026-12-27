/* Standalone host check for the Canvas sprite path used by avatar_sora. */
#include <stdint.h>
#include <stdbool.h>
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
#define CZ_LCD_WIDTH 320
#define CZ_LCD_HEIGHT 170
#include "../../../../lib/node/mesh.h"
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
        int p[9]={0};
        p[2]=(int)(next()%500)-64;
        p[3]=(int)(next()%420)-64;
        p[4]=(1+(int)(next()%512))*(n&1?-1:1);
        p[5]=(1+(int)(next()%400))*(n&2?-1:1);
        p[6]=n&4?4096:3547;
        p[7]=n&4?0:2048;
        u16 clipped[23*19];
        memcpy(clipped,out,sizeof out);
        cz_sprite_project(clipped,23,3,4,18,15,src,w,h,p,0.f);
        sprite_original(&old,src,w,h,p);
        for (int y=0;y<19;y++) for (int x=0;x<23;x++) {
            int at=y*23+x;
            if (clipped[at]!=(x>=3 && x<18 && y>=4 && y<15?ref[at]:out[at])) return 11;
        }
        sprite_draw(&cur,src,w,h,p);
        if (memcmp(ref,out,sizeof(ref))) return 2;
    }
    // A 16 px strip, split into 12+4 or 4+12. No holes across the pivot.
    for (int i=0;i<16;i++) src[i]=i<8?0xffff0000u:0xff0000ffu;
    for (int side=-1;side<=1;side+=2) {
        int p[9]={9,0,16*11,16*9+8,16*16,16,4096,0,side*2048};
        memset(out,0,sizeof(out));
        sprite_draw(&cur,src,16,1,p);
        for (int x=0;x<23;x++) {
            int on=x>=11-8-4*side && x<11+8-4*side;
            if (!!out[9*23+x]!=on) return 3;
        }
        if (out[9*23+9]!=0xf800 || out[9*23+12]!=0x001f) return 4;
    }
    // Pixel centres on the diagonal and shared vertical edge must be
    // blended once, even when replaying only part of the target.
    const u32 tex[]={0x10001,0x80800000};
    const int16_t grid[]={0,0,72,0,144,0,0,144,72,144,144,144};
    memset(out,0,sizeof(out));
    if (!mesh_draw(&cur,tex,1,1,grid,2,1,true,false,0)) return 5;
    for (int y=0;y<19;y++) for (int x=0;x<23;x++)
        if (out[y*23+x]!=(x<9 && y<9?0x8000:0)) return 6;
    const u32 pair[]={0x10002,0xffff0000,0xff0000ff};
    const int16_t box[]={0,32,32,32,0,48,32,48};
    if (!mesh_draw(&cur,pair,2,1,box,1,1,true,true,2)) return 7;
    if (out[0]!=31 || out[1]!=0xf800) return 8;
    const u16 opaque[]={0x07e0,0xf800};
    if (!mesh_draw(&cur,opaque,2,1,box,1,1,false,false,2)) return 9;
    if (out[0]!=0x07e0 || out[1]!=0xf800) return 10;
    puts("OK: 16777216 interpolations, 4096 transforms, split, alpha mesh, mirror, RGB565");
    return 0;
}
