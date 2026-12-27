/* Owned by one preview. The JS process paints into slot 0 and commits
 * finished regions to a separate front buffer. The UI never reads a work
 * surface, even if a long JS callback yields halfway through a frame. */
#pragma once
#include <cz/hal.h>

typedef struct {
    cz_shapo_t *ctx;
    u16 *pixels;
    int w,h;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
    u32 *rgba;
#endif
} layer_t;

#include "sprite.h"
#include "mesh.h"
#ifdef CZ_RIG_BENCH
#include "../../tests/oxide/rig_bench.h"
#endif

typedef struct {
    layer_t layer[3]; /* leave one Shapo wrap for composing ordinary widgets */
#ifdef CZ_RIG_SHARED
    struct shared_rig *shared;
    bool shared_enabled;
#ifdef CZ_RIG_JS
    int js_frames,js_repeat,js_skipped,js_gen,js_paint[31],js_age[31];
    u64 js_first,js_last,js_epoch;
    bool js_swap;
#endif
#ifdef CZ_RIG_AUTO
    struct auto_rig *autonomous;
#endif
#endif
    cz_shapo_rig_t *rig;
    u16 *front;
    cz_rect_t dirty, placed;
    int fps;
    u64 due;
    bool requested, painting, ready, full, overlay;
#ifdef CZ_FRAME_STATS
    size_t stats[7], base[7], backing, before;
    unsigned frames, area;
    u64 paint_start,paint_us;
    u64 start;
#endif
} animation_t;

#ifdef CZ_RIG_SHARED
#include "../../tests/oxide/rig_shared.h"
#ifdef CZ_RIG_AUTO
#include "../../tests/oxide/rig_auto.h"
#endif
#endif



static void layer_free(layer_t *l)
{
    if (l->ctx) cz_shapo_unwrap(l->ctx);
    cz_free(l->pixels);
    *l = (layer_t){0};
}

static void animation_free(animation_t *a)
{
#ifdef CZ_RIG_SHARED
    cz_free(a->shared);
#ifdef CZ_RIG_AUTO
    cz_free(a->autonomous);
#endif
#endif
    cz_shapo_rig_free(a->rig);
    for (int i=0; i<3; ++i) layer_free(&a->layer[i]);
    cz_free(a->front);
}

static bool layer_init(animation_t *a, int i, int w, int h)
{
    layer_t *l = &a->layer[i];
    if (w < 1 || w > CZ_LCD_WIDTH || h < 1 || h > CZ_LCD_HEIGHT) return false;
    if (l->ctx && l->w == w && l->h == h) return true;
    if (i == 0) {
        if (a->painting) return false;
        cz_free(a->front);
        a->front = cz_calloc(w*h,sizeof(u16));
        a->placed = a->dirty = (cz_rect_t){0};
        a->full = true;
    }
    layer_free(l);
    l->w=w; l->h=h;
    l->pixels = cz_calloc(w*h,sizeof(u16));
    if (l->pixels && (i || a->front)) l->ctx = cz_shapo_wrap(l->pixels,w,h);
    if (l->ctx) return true;
    layer_free(l);
    return false;
}

static const void *buffer(const oxide_arg_t *arg,size_t *len)
{
    *len=arg->len;
    return arg->kind==OX_BUF ? arg->data : NULL;
}

/* Fixed arity integer operations. No JS property lookup or heap buffers. */
static const char *surface(animation_t *a, int argc, const oxide_arg_t *argv)
{
    int p[9] = {0};
    if (!a || argc < 2 || argc > 11) return "Canvas arguments";
    for (int j=0; j<argc; ++j) {
        if (j==9) {
            if (p[0]==9 && argc==10) break;
            if (p[0]!=15) return "Canvas arguments";
            break;
        }
        if (((p[0]==8 || p[0]==17) && j>=6) || (p[0]==9 && j==8 && argc==9) || (p[0]==10 && j==3) ||
            (p[0]==12 && j==7)) break;
        if (argv[j].kind!=OX_NUM) return "Canvas number";
        p[j]=(int)argv[j].value;
    }
    int op=p[0], i=p[1];
    if (i < 0 || i > 2) return "Canvas slot";
#ifdef CZ_RIG_SHARED
    // schedule() updates the frame rate even if the back buffer is busy.
    if (!i && op!=1 && a->shared && a->shared->active) {
        if (sr_complete(a->shared)) {
            if (!sr_flush(a)) return "Shared mesh";
        } else {
            return sr_record(a->shared,p,argc,argv);
        }
    }
#endif
    layer_t *l=&a->layer[i];
    if (op == 0) {
        if (!layer_init(a,i,p[2],p[3])) return "Canvas size or wrap limit";
        return NULL;
    }
    if (op == 1) {
        int fps = p[2];
        if (fps!=0 && fps!=15 && fps!=30 && fps!=60) return "Canvas fps";
        if (fps != a->fps) {
            a->fps = fps;
            a->due = 0;
            cz_ui_request_redraw();
        }
        return NULL;
    }
    if (op == 2 && i) {
        layer_free(l);
        return NULL;
    }
    if (!l->ctx || (!i && !a->painting)) return "Canvas inactive";
    int x=CZ_CLAMP(p[2],-1024,1024), y=CZ_CLAMP(p[3],-1024,1024);
    int u=CZ_CLAMP(p[4],-1024,1024), v=CZ_CLAMP(p[5],-1024,1024);
    cz_rect_t bounds=cz_rect_xywh(0,0,l->w,l->h), r=bounds;
    switch (op) {
    case 16: {
        unsigned width=(unsigned)p[8]>>24;
        if (!width) break;
        cz_shapo_quad(l->ctx,CZ_CLAMP(p[2],-16384,16384)/16.f,CZ_CLAMP(p[3],-16384,16384)/16.f,
                      CZ_CLAMP(p[4],-16384,16384)/16.f,CZ_CLAMP(p[5],-16384,16384)/16.f,
                      CZ_CLAMP(p[6],-16384,16384)/16.f,CZ_CLAMP(p[7],-16384,16384)/16.f,
                      width/4.f,vector_color(p[8]&0xffffff));
        break;
    }
    case 14: {
        int x2=CZ_CLAMP(p[6],-1024,1024), y2=CZ_CLAMP(p[7],-1024,1024);
        cz_shapo_fill_triangle_f(l->ctx,x,y,u,v,x2,y2,vector_color(p[8]&0xffffff),
                                 (unsigned)p[8]>>24);
        r=(cz_rect_t){CZ_MIN(x,CZ_MIN(u,x2))-1,CZ_MIN(y,CZ_MIN(v,y2))-1,
                      CZ_MAX(x,CZ_MAX(u,x2))+2,CZ_MAX(y,CZ_MAX(v,y2))+2};
        break;
    }
    case 13: {
        /* Horizontal spans of a projected ellipse. Q12 inputs keep subpixel
         * centres and shear without JS calls for individual scanlines. */
        if (argc!=8 || p[4]<0 || p[4]>320*4096 || p[5]<1 || p[5]>320 ||
            p[6]<-320*4096 || p[6]>320*4096)
            return "Oval dimensions";
        int half=p[5], cy=(int)__builtin_floorf(p[3]/4096.f+.5f);
        for (int j=CZ_MAX(-half,-cy); j<=CZ_MIN(half,l->h-1-cy); ++j) {
            int cx=(int)__builtin_floorf(p[2]/4096.f+j*(p[6]/4096.f)+.5f);
            int span=(int)(.5f+p[4]/4096.f*__builtin_sqrtf(1.f-(float)(j*j)/(half*half)));
            /* A rounded zero half-span has no coverage, including both poles. */
            if (!span || cx+span<0 || cx-span>=l->w) continue;
            cz_shapo_fill_rect(l->ctx,cx-span,cy+j,2*span+1,1,vector_color(p[7]),255);
        }
        break;
    }
    case 12: {
        if (argc!=8 || u<=0 || p[6]<1 || p[6]>2 || argv[7].kind!=OX_STR)
            return "Canvas text";
        const char *str=argv[7].data;
        if (!str) return "Canvas buffer";
        const char *cursor=str;
        int zoom=p[6], end=x+u;
        const cz_font_t *font=zoom==2 ? &cz_font_6x8 : &cz_font_8x16;
        for (int n=0; n<512 && *cursor; ++n) {
            cz_glyph_t g;
            bool found=cz_font_lookup(font,cz_utf8_next(&cursor),&g);
            if (x+g.adv*zoom>end) break;
            if (found && g.bits) {
                for (int j=0;j<g.h;j++) for (int k=0;k<g.w;k++)
                    if (g.bits[j*((g.w+7)/8)+k/8] & (128>>(k%8)))
                        cz_shapo_fill_rect(l->ctx,x+k*zoom,y+(g.dy+j)*zoom,
                                           zoom,zoom,vector_color(p[5]),255);
            } else if (!found) {
                cz_shapo_draw_round_rect(l->ctx,x,y+2,6,10,1,vector_color(p[5]));
            }
            x+=g.adv*zoom;
        }
        break;
    }
    case 10: {
        if (argc!=4 || argv[3].kind!=OX_BUF)
            return "Writable rig buffer required";
        size_t len;
        float *rows=(float *)buffer(&argv[3],&len);
        if (!rows) return "Canvas buffer";
        if (len%48 || len>24*48 || !cz_shapo_rig_pose(&a->rig,rows,(int)(len/48),p[2]/65536.f))
            return "Rig pose";
#ifdef CZ_RIG_SHARED
        if (!i && a->shared_enabled && l->w==304 && l->h==108 && (len==19*48 || len==4*48))
            sr_begin(a,len==19*48 ? 7 : 1);
#endif
#ifdef CZ_RIG_BENCH
        rb_pose(rows,(int)(len/48),p[2]/65536.f);
#endif
        return NULL;
    }
    case 9: {
        if ((argc!=9 && argc!=10) || p[8]<-2048 || p[8]>2048 ||
            p[2]<-16384 || p[2]>16384 || p[3]<-16384 || p[3]>16384 ||
            !p[4] || !p[5] || p[4]<-16384 || p[4]>16384 || p[5]<-16384 || p[5]>16384 ||
            p[6]<-4096 || p[6]>4096 || p[7]<-4096 || p[7]>4096)
            return "Sprite transform";
        size_t len;
        const u32 *src=(const u32 *)buffer(&argv[argc-1],&len);
        if (!src) return "Canvas buffer";
        if (len<4) return "Sprite header";
        int w=src[0]&65535, h=src[0]>>16;
        if (!w || !h || w>1024 || h>1024 || len!=4+(size_t)w*h*4)
            return "Sprite size";
        sprite_draw(l,src+1,w,h,p);
        break;
    }
    case 17: /* premultiplied sprite with a regular UV mesh */
    case 8: {
        int w=p[2], h=p[3], cols=p[4], rows=p[5];
        if (argc!=8 || cols<1 || rows<1 || cols>96 || rows>64)
            return "Mesh dimensions";
        size_t len;
        const void *tex=buffer(&argv[6],&len);
        if (!tex) return "Canvas buffer";
        if (op==17) {
            if (len<4) return "Sprite header";
            u32 size=*(const u32 *)tex;
            w=size&65535; h=size>>16;
        }
        if (w<1 || h<1 || w>1024 || h>1024 || len!=(op==17?4+(size_t)w*h*4:(size_t)w*h*2))
            return "Texture length";
        const int16_t *xy=(const int16_t *)buffer(&argv[7],&len);
        if (!xy) return "Canvas buffer";
        if (len!=(size_t)(cols+1)*(rows+1)*4) return "Mesh length";
        for (size_t n=0; n<len/2; ++n)
            if (xy[n]<-8192 || xy[n]>8192) return "Mesh coordinate";
#ifdef CZ_RIG_SHARED
        if (!i && op==17 && a->shared && a->shared->collecting)
            return sr_mesh(a,tex,w,h,xy,cols,rows,p[2]!=0);
#endif
        if (!mesh_draw(l,tex,w,h,xy,cols,rows,op==17,op==17 && p[2],0))
            return "Mesh overdraw";
#ifdef CZ_RIG_BENCH
        if (op==17 && !i) rb_mesh(tex,w,h,xy,cols,rows,p[2]!=0);
#endif
        break;
    }
    case 3:
        cz_shapo_clear(l->ctx,vector_color(p[2]));
        break;
    case 4:
        if (u<=0 || v<=0) return NULL;
        cz_shapo_fill_rect(l->ctx,x,y,u,v,vector_color(p[6]),255);
        r=cz_rect_xywh(x,y,u,v);
        break;
    case 5:
        if (u<0 || u>320) return "Circle radius";
        cz_shapo_fill_circle(l->ctx,x,y,u,vector_color(p[5]),255);
        r=cz_rect_xywh(x-u-1,y-u-1,2*u+3,2*u+3);
        break;
    case 6:
        cz_shapo_line(l->ctx,x,y,u,v,vector_color(p[6]));
        r=(cz_rect_t){CZ_MIN(x,u)-1,CZ_MIN(y,v)-1,CZ_MAX(x,u)+2,CZ_MAX(y,v)+2};
        break;
    case 15: /* one-based palette indices, zero is transparent */
    case 11: /* keyed copy: zero RGB565 is transparent */
    case 7: {
        int src=op==11 ? p[6]&3 : p[6];
        u8 alpha=(u8)((unsigned)p[6]>>2);
        if (src<1 || src>2 || src==i || !a->layer[src].ctx)
            return "Invalid image source";
        layer_t *s=&a->layer[src];
        int sx=CZ_CLAMP(p[7],0,s->w), sy=CZ_CLAMP(p[8],0,s->h);
        u=CZ_MIN(u,s->w-sx); v=CZ_MIN(v,s->h-sy);
        if (u<=0 || v<=0) return NULL;
        r=cz_rect_xywh(x,y,u,v);
        if (op==15) {
            if (argc<10) return "Blend palette required";
            size_t len;
            const u8 *lut=buffer(&argv[9],&len);
            if (!lut) return "Canvas buffer";
            if (!len || len%128 || len>256*128) return "Blend palette size";
            unsigned count=len/128;
            // Optional palette offsets per 4x4 source tile. Keep the stride
            // of the requested rectangle even if its right edge clips.
            const u8 *offsets=NULL;
            int stride=(CZ_CLAMP(p[4],0,1024)+3)/4;
            if (argc==11) {
                offsets=buffer(&argv[10],&len);
                if (!offsets) return "Canvas buffer";
                if (len<(size_t)stride*((v+3)/4))
                    return "Palette tile offsets";
            }
            int begin=CZ_MAX(0,-x), end=CZ_MIN(u,l->w-x);
            for (int j=CZ_MAX(0,-y);j<CZ_MIN(v,l->h-y);++j) {
                const u16 *row=s->pixels+(sy+j)*s->w+sx;
                u16 *dst=l->pixels+(y+j)*l->w;
                const u8 *tiles=offsets ? offsets+(j>>2)*stride : NULL;
                for (int k=begin;k<end;k++) {
                    unsigned idx=(unsigned)row[k]-1;
                    if (idx>=count) continue;
                    if (tiles) {
                        idx+=tiles[k>>2];
                        if (idx>=count) continue;
                    }
                    const u8 *t=lut+idx*128;
                    u16 bg=dst[x+k];
                    dst[x+k]=(u16)((t[bg>>11]<<11)|(t[32+((bg>>5)&63)]<<5)|t[96+(bg&31)]);
                }
            }
        } else if (op==11) {
            int begin=CZ_MAX(0,-x), end=CZ_MIN(u,l->w-x);
            for (int j=CZ_MAX(0,-y);j<CZ_MIN(v,l->h-y);++j) {
                const u16 *row=s->pixels+(sy+j)*s->w+sx;
                u16 *dst=l->pixels+(y+j)*l->w;
                for (int k=begin;k<end;k++) if (row[k])
                    dst[x+k]=alpha==255 ? row[k] : cz_color_blend(row[k],dst[x+k],alpha);
            }
        } else {
            cz_rect_t rect=cz_rect_xywh(sx,sy,u,v);
            cz_shapo_blit(l->ctx,x,y,s->pixels,s->w,s->h,&rect);
        }
        break;
    }
    default: return "Canvas operation";
    }
    if (!i && cz_rect_intersect(&r,&r,&bounds)) cz_rect_union(&a->dirty,&r);
    return NULL;
}

#ifdef CZ_FRAME_STATS
extern volatile size_t cz_frame_heap_calls;
extern cz_thread_t *cz_frame_threads[2];
extern volatile size_t cz_frame_thread_calls[2];

static void frame_report(animation_t *a, int area)
{
    cz_frame_threads[1]=cz_thread_self();
    a->stats[4]=cz_frame_heap_calls;
    a->stats[5]=cz_frame_thread_calls[0];
    a->stats[6]=cz_frame_thread_calls[1];
    if (++a->frames < 16) return;
    if (a->frames == 16) {
        memcpy(a->base,a->stats,sizeof(a->stats));
        a->before=a->backing;
        a->start=cz_time_us();
        a->area=0;
        a->paint_us=0;
        return;
    }
    a->area+=area;
    if (a->frames!=136) return;
    u64 elapsed=cz_time_us()-a->start;
    CZ_LOGI("canvas","paint_us=%lu frames=120",(unsigned long)a->paint_us);
    CZ_LOGI("canvas","hz=%d frames=120 us=%lu alloc=%lu bytes=%lu realloc=%lu gc=%lu heap=%lu vm=%lu ui=%lu start=%lu end=%lu pixels=%u",
            a->fps,(unsigned long)elapsed,a->stats[0]-a->base[0],a->stats[1]-a->base[1],
            a->stats[2]-a->base[2],a->stats[3]-a->base[3],a->stats[4]-a->base[4],
            a->stats[5]-a->base[5],a->stats[6]-a->base[6],a->before,a->backing,a->area);
    a->frames=15;
}
#endif
