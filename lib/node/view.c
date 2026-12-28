#ifdef CZ_OXIDE_SHELL
#ifdef CZ_ZCLAW
#include <cz/zclaw.h>
#include <cz/lamp.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/tgl.h>
#ifdef CZ_FOX_GL
#include "../tgl/fox_gl.h"
#endif
#endif
#include <cz/ime_skk.h>
#include <cz/utf8.h>
#include <cz/ui.h>
#include <cz/jsapp.h>
#include <cz/shapo.h>
#include <cz/proc.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <string.h>
#include "view.h"
#ifdef CZ_OXIDE_CZC
#include <cz/czc.h>
#include <cz/kernel.h>
#include <stdio.h>
#endif
#ifdef CZ_SELFTEST_ESBUILD
#include <cz/esbuild.h>
#endif

#include "vector.h"
#include "animation.h"

#ifdef CZ_OXIDE_WORKERS
bool node_worker_mesh(u32 *out,int width,int height,const void *tex,size_t tn,
                      const void *coords,size_t xn,int cols,int rows,bool mirror)
{
    if (tn<4 || cols<1 || cols>96 || rows<1 || rows>64 ||
        xn!=(size_t)(cols+1)*(rows+1)*4) return false;
    u32 header;
    memcpy(&header,tex,4);
    int w=header&65535,h=header>>16;
    if (!w || w>1024 || !h || h>1024 || tn!=4+(size_t)w*h*4) return false;
    const int16_t *xy=coords;
    for (size_t i=0;i<xn/2;i++) if (xy[i]<-8192 || xy[i]>8192) return false;
    layer_t dst={.w=width,.h=height,.rgba=out};
    return mesh_draw(&dst,tex,w,h,xy,cols,rows,true,mirror,0);
}
#endif

#define MAX_NODES 96
#define PAPER CZ_RGB(14, 21, 34)
#define MINT CZ_RGB(91, 232, 193)
#define MUTED CZ_RGB(151, 169, 192)

typedef struct {
    int parent, kind, pad, gap, size, height;
    int start, words;
    bool painted;
    u16 color;
    bool enabled, confirm, paging, modes, placeholder;
    char label[128];
} widget_t;

typedef struct {
    widget_t nodes[MAX_NODES];
    int vectors[VECTOR_WORDS], used;
    int count;
} tree_t;

struct node_view {
    animation_t anim;
    cz_tty_t tty;
    const char *path;
    const char *source;
    size_t length;
    bool compile;
#ifdef CZ_OXIDE_CZC
    bool build;
    cz_czc_info_t info;
    u64 elapsed;
    size_t peak;
    bool measured;
#endif
    char *emitted;
    tree_t trees[2];
    int front, focus, action, status;
    unsigned revision, pressed;
#ifdef CZ_ZCLAW
    bool probe_wait, opening_chat, chat_frame;
    bool river_failed, river_static;
    u64 river_start;
#endif
    bool done;
    char log[512];
#ifdef CZ_IME_SKK
    cz_ime_t *ime;
    int caret_x, caret_y, caret_h;
    bool ime_observed, ime_changed;
    char commit[CZ_IME_CAP];
#endif
};

#ifdef CZ_ZCLAW
/* TinyGL owns one V3D context. Give foreground sketches priority, including
 * agent reports from a different process. Never queue a missed Canvas tick. */
bool node_view_is_chat(const node_view_t *v) { return v && v->opening_chat; }

#include "avatar_cat.h"
static cz_mutex_t river_lock;
static tgl_run_t *river;
static node_view_t *river_owner;
static unsigned river_pauses;

static void river_close(void)
{
    avatar_cat_close();
    tgl_run_close(river);
    river = NULL;
    river_owner = NULL;
}

void node_river_pause(void)
{
    cz_mutex_lock(&river_lock);
    river_pauses++;
    river_close();
    cz_mutex_unlock(&river_lock);
}

void node_river_resume(void)
{
    cz_mutex_lock(&river_lock);
    river_pauses--;
    cz_mutex_unlock(&river_lock);
}

static int river_stop(void *unused)
{
    (void)unused;
    return cz_proc_stopping();
}

bool node_cat_frame(node_view_t *v,int skin,float t,float yaw,int state,float age)
{
    animation_t *a=&v->anim;
    layer_t *l=&a->layer[0];
    if(v->river_failed || !a->painting || !l->pixels || l->w!=AVATAR_CAT_W || l->h!=AVATAR_CAT_H ||
       !v->opening_chat || !cz_mutex_trylock(&river_lock))
        return false;
    bool ok=false;
    if(!river_pauses && (!river_owner || river_owner==v)){
        if(river)river_close();
        river_owner=v;
        ok=avatar_cat_draw(l->pixels,skin,t,yaw,state,age);
        if(ok)a->dirty=cz_rect_xywh(0,0,l->w,l->h);
        else{
            CZ_LOGI("zclaw","avatar_cat mesh %d unavailable",skin);
            v->river_failed=true;
            river_close();
        }
    }
    cz_mutex_unlock(&river_lock);
    return ok;
}

bool node_river_frame(node_view_t *v)
{
    animation_t *a = &v->anim;
    layer_t *l = &a->layer[0];
    if (v->river_failed || !a->painting || !l->pixels || l->w != 304 || l->h != 108 ||
        !v->opening_chat || !cz_mutex_trylock(&river_lock))
        return false;
    bool ok = false;
    tgl_error_t err = {0};
    if (river_pauses || (river_owner && river_owner != v)) goto done;
    if (avatar_cat.data) river_close();
    if (!river) {
        char *src = NULL;
        size_t len = 0;
        if (cz_read_file("/sd/zclaw/spring.c", &src, &len)) goto fail;
        const tgl_host_t host = { .poll = river_stop };
        river = tgl_run_open(src, len, l->w, l->h, &host, &err);
        cz_free(src);
        if (!river) goto fail;
#ifdef CZ_FOX_GL
        tgl_fox_enable(river);
#endif
        river_owner = v;
        v->river_static = !cz_setting_get_int("zclaw.motion", 1);
        v->river_start = cz_time_us();
    } else if (v->river_static) goto copy;
    /* Canvas already schedules the selected 15/30 Hz. Use elapsed time so
     * the scroll lasts 30 minutes even when the renderer drops a frame. */
    if (tgl_run_frame(river, (float)(cz_time_us() - v->river_start) * 1e-6f, 0, &err))
        goto fail;
copy:
    memcpy(l->pixels, tgl_run_pixels(river), (size_t)l->w * l->h * sizeof(u16));
    a->dirty = cz_rect_xywh(0, 0, l->w, l->h);
    ok = true;
    goto done;
fail:
    CZ_LOGI("zclaw", "spring.c unavailable: %s", err.msg);
    v->river_failed = true;
    river_close();
done:
    cz_mutex_unlock(&river_lock);
    return ok;
}
#endif

const char *node_view_commit(node_view_t *v)
{
#ifdef CZ_IME_SKK
    return v->commit;
#else
    return "";
#endif
}

const char *node_view_ime(node_view_t *v)
{
#ifdef CZ_IME_SKK
    v->ime_observed = true;
    v->ime_changed = false;
    switch (cz_ime_mode(v->ime)) {
    case CZ_IME_HIRA: return "hiragana";
    case CZ_IME_KATA: return "katakana";
    case CZ_IME_ROMAJI: return "romaji";
    case CZ_IME_READING: return "reading";
    case CZ_IME_CANDIDATE: return "candidate";
    default: return "ascii";
    }
#else
    return "";
#endif
}

const char *oxide_surface(node_view_t *v,int n,const oxide_arg_t *args)
{
#ifdef CZ_RIG_JS
    if (n==4 && args[0].value==19 && v->anim.painting) {
        animation_t *a=&v->anim;
        if (a->layer[0].w!=304 || a->layer[0].h!=108) return "Worker canvas size";
        if (a->shared_enabled && a->shared && !a->shared->active) {
            shared_rig_t *old=a->shared;
            a->shared_enabled=false;
            a->shared=NULL;
            sr_end(old);
            cz_free(old);
        }
        int gen=(int)args[2].value;
        if (gen>0) {
            if (gen==a->js_gen) a->js_repeat++;
            if (a->js_gen && gen>a->js_gen+1) a->js_skipped+=gen-a->js_gen-1;
            a->js_gen=gen;
            a->js_epoch=cz_time_us()-(u32)(int)args[3].value;
            a->js_swap=true;
        }
        return NULL;
    }
#endif
#ifdef CZ_RIG_AUTO
    if (n>=3 && args[0].kind==OX_NUM && args[0].value==18)
        return ar_surface(&v->anim,n,args);
#endif
    return surface(&v->anim,n,args);
}

static void commit_canvas(animation_t *a)
{
    layer_t *l=&a->layer[0];
    cz_rect_t r=a->dirty;
#ifdef CZ_RIG_SHARED
#ifdef CZ_RIG_JS
    if (a->js_swap) {
        a->js_swap=false;
        cz_shapo_unwrap(l->ctx);
        u16 *old=a->front;
        a->front=l->pixels;
        l->pixels=old;
        l->ctx=cz_shapo_wrap(old,l->w,l->h);
        a->js_last=cz_time_us();
        if (!a->js_frames) a->js_first=a->js_last;
        int n=a->js_frames++-5;
        if (n>=0 && n<31) {
            a->js_paint[n]=(int)(a->js_last-a->paint_start);
            a->js_age[n]=(int)(a->js_last-a->js_epoch);
            if (n==30) {
                sr_sort(a->js_paint); sr_sort(a->js_age);
                CZ_LOGI("jsrig","paint=%d/%d age=%d/%d",a->js_paint[15],a->js_paint[29],a->js_age[15],a->js_age[29]);
            }
        }
    } else
#endif
#ifdef CZ_RIG_AUTO
    if (a->autonomous && a->autonomous->drawn) ar_commit(a);
    else
#endif
    if (a->shared && a->shared->swap) sr_publish(a);
    else
#endif
    if (!cz_rect_empty(&r)) {
        for (int y=r.y0;y<r.y1;y++) {
            int at=y*l->w+r.x0;
            memcpy(a->front+at,l->pixels+at,(r.x1-r.x0)*sizeof(u16));
        }
    }
#ifdef CZ_RIG_SHARED
    if (a->shared && a->shared->frame>5 && a->shared->frame<=5+SR_SAMPLES)
        a->shared->serial[a->shared->frame-6]=(int)(cz_time_us()-a->paint_start);
#endif
#ifdef CZ_FRAME_STATS
    a->paint_us+=cz_time_us()-a->paint_start;
#ifdef CZ_RIG_BENCH
    rb_frame(cz_time_us()-a->paint_start);
#endif
#endif
    a->painting=false;
    a->ready=true;
    cz_ui_request_redraw();
}

void node_frame_done(node_view_t *v, size_t backing, const size_t *stats)
{
    animation_t *a=&v->anim;
#ifdef CZ_FRAME_STATS
    memcpy(a->stats,stats,4*sizeof(size_t));
    cz_frame_threads[0]=cz_thread_self();
    a->backing=backing;
#endif
#ifdef CZ_RIG_SHARED
    shared_rig_t *s=a->shared;
    if (s && s->active) {
        if (!sr_complete(s)) {
            s->late++;
            s->pending=true;
            cz_ui_request_redraw();
            return;
        }
        if (!sr_flush(a)) { a->painting=false; return; }
    }
#endif
    commit_canvas(a);
}

static void focus(node_view_t *v, int step)
{
#ifdef CZ_IME_SKK
    int previous = v->focus;
#endif
    tree_t *tree = &v->trees[v->front];
    int n = tree->count;
    for (int i = 0; i < n; i++) {
        v->focus = (v->focus + n + step) % n;
        if (tree->nodes[v->focus].enabled) goto selected;
    }
    v->focus = -1;
selected:
#ifdef CZ_IME_SKK
    if (v->ime && previous != v->focus) {
        cz_ime_close(&v->ime);
        v->ime_changed = true;
        cz_tty_signal_input(&v->tty);
    }
#endif
    return;
}

/* The producer yields only on core 0. Publish the entire tree at once,
 * keeping JS values and event handlers exclusively in the owning VM. */
const char *oxide_widget(node_view_t *v,int argc,const oxide_arg_t *argv)
{
    int a[7]={0};
    if (!v || (argc!=1 && argc!=9 && argc!=10)) return "Bad widget";
    for (int j=0;j<(argc==1?1:7);j++) a[j]=(int)argv[j].value;
    int i = a[0];
    tree_t *t = &v->trees[1-v->front];
    if (argc == 1) {
        if (i < 0 || i > MAX_NODES) return "Widget limit";
        t->count = i;
        v->front ^= 1;
        v->anim.full=true;
        v->revision++;
        if (v->revision == 1) CZ_LOGI("jsapp", "UI mounted");
#ifdef CZ_IME_SKK
        if (v->ime && (v->focus < 0 || v->focus >= i ||
                       !t->nodes[v->focus].enabled || t->nodes[v->focus].kind != 6)) {
            cz_ime_close(&v->ime);
            v->ime_changed = true;
        }
#endif
        if (v->focus < 0 || v->focus >= i || !t->nodes[v->focus].enabled) {
            v->focus = -1;
            focus(v, 1);
        }
        cz_ui_request_redraw();
        return NULL;
    }
    if (i < 0 || i >= MAX_NODES || a[1] < -1 || a[1] >= i || a[2] < 0 || a[2] > 8)
        return "Invalid tree or more than 96 widgets";
    widget_t *w = &t->nodes[i];
    if (!i) t->used = 0;
    if (a[2] == 4) {
        if (argc != 10) return "Missing drawing";
        size_t bytes;
        const u8 *data = buffer(&argv[9],&bytes);
        if (!data && bytes) return "Invalid buffer";
        if (bytes % sizeof(int) || bytes > (VECTOR_WORDS-t->used)*sizeof(int))
            return "Drawing limit";
        w->start = t->used;
        w->words = bytes/sizeof(int);
        if (bytes) memcpy(t->vectors+t->used,data,bytes);
        if (!vector_valid(t->vectors+t->used,w->words))
            return "Invalid drawing";
        t->used += w->words;
    }
    w->parent = a[1];
    w->kind = a[2];
    w->pad = CZ_CLAMP(a[3], 0, 32);
    w->gap = CZ_CLAMP(a[4], 0, 32);
    w->size = a[5];
    u32 rgb = a[6];
    w->color = CZ_RGB(rgb >> 16, rgb >> 8, rgb & 255);
    w->painted = argc == 10 && a[6] != -1;
    w->enabled = (w->kind == 3 || w->kind == 6 || w->kind == 7) && argv[8].value!=0;
    int options = argc == 10 && argv[9].kind == OX_NUM ? (int)argv[9].value : 0;
    w->confirm = w->kind == 3 && (options & 1);
    w->paging = w->kind == 6 && (options & 1);
    w->modes = w->kind == 6 && (options & 2);
    w->placeholder = w->kind == 6 && (options & 4);
    const char *text = argv[7].kind==OX_STR ? argv[7].data : "";
    if (!text) return "Invalid buffer";
    strlcpy(w->label, text, sizeof(w->label));
    return NULL;
}

int node_view_action(node_view_t *v)
{
#ifdef CZ_IME_SKK
    if (v->ime_observed && v->ime_changed && v->action < 0) {
        v->ime_changed = false;
        return NODE_IME;
    }
#endif
#ifdef CZ_ZCLAW
    /* A synchronous button callback can return without calling redraw().
     * The event loop polls again after the callback, even for an unchanged UI. */
    if (v->action<0) v->probe_wait=false;
#endif
    if (v->anim.requested && v->action < 0) {
        v->anim.requested=false;
        if (v->anim.fps && cz_display_is_on()) {
            v->anim.painting=true;
#ifdef CZ_FRAME_STATS
            v->anim.paint_start=cz_time_us();
#endif
            v->anim.dirty=(cz_rect_t){0};
            return NODE_FRAME;
        }
        cz_ui_request_redraw();
    }
    int action = v->action;
    v->action = -1;
    return v->pressed == v->revision ? action : -1;
}

static int measure(tree_t *tree, int i)
{
    widget_t *w = &tree->nodes[i];
    if (w->kind == 4 || w->kind == 8) return CZ_CLAMP(w->size,1,CZ_LCD_HEIGHT);
    if (w->kind == 3 || w->kind >= 6) return 26;
    if (w->kind == 2) return w->size <= 10 ? 12 : 18;
    int h = 0;
    for (int j = i+1; j < tree->count; j++) {
        widget_t *child = &tree->nodes[j];
        if (child->parent != i) continue;
        h = w->kind ? CZ_MAX(h, child->height) : h + (h ? w->gap : 0) + child->height;
    }
    return h + 2*w->pad;
}

/* Preorder indices make the layout iterative, independent of the UI stack. */
static void render(node_view_t *v, cz_shapo_t *s, int width)
{
    tree_t *tree = &v->trees[v->front];
    struct box { int x, y, width, offset; } boxes[MAX_NODES];
    v->anim.placed=(cz_rect_t){0};
    v->anim.overlay=false;
    for (int i = tree->count-1; i >= 0; i--) tree->nodes[i].height = measure(tree,i);
    int top = 8;
    for (int i = 0; i < tree->count; i++) {
        widget_t *w = &tree->nodes[i];
        int x = 8, y = top, span = width-16;
        if (w->parent < 0) top += w->height;
        else {
            widget_t *p = &tree->nodes[w->parent];
            struct box *b = &boxes[w->parent];
            x = b->x + p->pad;
            y = b->y + p->pad;
            span = b->width - 2*p->pad;
            if (p->kind == 1) {
                int n = 0;
                for (int j = w->parent+1; j < tree->count; j++)
                    if (tree->nodes[j].parent == w->parent) n++;
                span = (span - (n-1)*p->gap)/n;
                x += b->offset;
                b->offset += CZ_MAX(0, span) + p->gap;
            } else if (p->kind != 5) {
                y += b->offset;
                b->offset += w->height + p->gap;
            }
        }
        boxes[i] = (struct box){x,y,span,0};
        if (span <= 0) continue;
        if (w->kind == 8 && v->anim.front) {
            layer_t *l=&v->anim.layer[0];
            int h=CZ_MIN(l->h,(v->source ? CZ_LCD_HEIGHT-48 : CZ_LCD_HEIGHT)-y);
            if (h<=0 || !l->ctx) continue;
            v->anim.placed=cz_rect_xywh(x,y,CZ_MIN(span,l->w),h);
            for (int j=w->parent; j>=0; j=tree->nodes[j].parent)
                if (tree->nodes[j].kind==5) v->anim.overlay=true;
            cz_rect_t r=cz_rect_xywh(0,0,CZ_MIN(span,l->w),h);
#ifdef CZ_ZCLAW
            // The input is mounted before the first TinyGL frame is available.
            if (v->opening_chat && !v->chat_frame) {
                cz_gfx_text_center(y+h/2-19,cz_zclaw_name(cz_zclaw_skin()),&cz_font_8x16,MINT,PAPER);
                cz_gfx_text_center(y+h/2+3,"アバターを準備中",&cz_font_8x16,MUTED,PAPER);
                continue;
            }
#endif
            cz_shapo_blit(s,x,y,v->anim.front,l->w,l->h,&r);
        } else if (w->kind == 4) {
            vector_draw(tree->vectors+w->start,w->words,x,y,span,w->height);
        } else if ((w->kind < 2 || w->kind == 5) && w->painted) {
            cz_gfx_fill_rect(x,y,span,w->height,w->color);
        } else if (w->kind == 2) {
            const cz_font_t *font = w->size <= 10 ? &cz_font_6x8 : &cz_font_8x16;
            cz_gfx_text_fit(x,y+1,w->label,span,font,w->color,w->color);
        } else if ((w->kind == 3 || w->kind == 6 || w->kind == 7) && span >= 12) {
            bool active = i == v->focus;
            u16 bg = active ? MINT : CZ_RGB(38,52,74);
            u16 fg = active ? PAPER : w->enabled ? CZ_WHITE : MUTED;
            cz_shapo_fill_round_rect(s,x,y,span,26,6,bg,255);
            const char *label = w->label;
            int tw = cz_gfx_text_width(label,&cz_font_8x16);
            // Input renders a trailing underscore. Keep it visible in narrow fields.
            if (active && w->kind == 6 && !w->placeholder) {
                while (*label && tw > span-8) {
                    cz_utf8_next(&label);
                    tw = cz_gfx_text_width(label,&cz_font_8x16);
                }
            }
            int tx = x+CZ_MAX(4,(span-tw)/2);
            cz_gfx_text_fit(tx,y+5,label,span-8,&cz_font_8x16,fg,bg);
            // Centre the empty caret independently of the hint. Keep it below
            // the hint's baseline until the first keystroke clears the hint.
            int caret_width = cz_gfx_text_width("_",&cz_font_8x16);
            int center = x+(span-caret_width)/2;
            if (active && w->placeholder)
                cz_gfx_fill_rect(center,y+(tw ? 22 : 18),caret_width-1,1,fg);
#ifdef CZ_IME_SKK
            if (active && w->kind == 6) {
                v->caret_x = w->placeholder ? center : tx+CZ_MAX(0,tw-caret_width);
                // Keep the chat's one-line IME guide above the field readable.
                int guide = 0;
#ifdef CZ_ZCLAW
                if (v->opening_chat && v->ime_observed) guide = 18;
#endif
                v->caret_y = y-guide;
                v->caret_h = 26+guide;
                cz_ime_cursor(v->ime,v->caret_x,v->caret_y,v->caret_h);
            }
#endif
        }
    }
}

static int output(cz_tty_t *t, const void *buf, size_t len)
{
    node_view_t *v = t->priv;
    size_t keep = CZ_MIN(sizeof(v->log)-1,len);
    size_t old = strlen(v->log);
    size_t left = CZ_MIN(old, sizeof(v->log)-1-keep);
    memmove(v->log, v->log+old-left, left);
    memcpy(v->log+left,(const char *)buf+len-keep,keep);
    v->log[left+keep] = 0;
    cz_ui_request_redraw();
    return (int)len;
}

static int no_input(cz_tty_t *t, void *p, size_t n, int ms) { return 0; }
static void dimensions(cz_tty_t *t, int *cols, int *rows) { *cols = 42; *rows = 7; }

static int evaluate(node_view_t *v)
{
#ifdef CZ_OXIDE_CZC
    if (v->build) {
        v->measured = cz_heap_window_begin();
        u64 start = cz_time_us();
        int rc = cz_czc_build(&v->tty,v->path,v->source,v->length,
                              v->log,sizeof(v->log),&v->info);
        v->elapsed = cz_time_us()-start;
        if (v->measured) v->peak = cz_heap_window_end();
        if (cz_proc_stopping()) return 130;
        CZ_LOGI("zcode","CZC %s us=%lu bytes=%u index=%u heap=%lu measured=%d",rc ? "failed" :
                (v->info.cached ? "hit" : "built"),v->elapsed,v->info.bytes,v->info.index,v->peak,v->measured);
        return rc;
    }
#endif
    char *js = NULL;
    if (v->source && (!strncmp(v->path,"/sd/",4) || !strncmp(v->path,"/wt/",4))) {
        int rc = cz_esbuild_preview(&v->tty,v->path,v->source,v->length,
                                     v->log,sizeof(v->log),&js);
        if (rc) return cz_proc_stopping() ? 130 : rc;
        v->log[0] = 0;
    } else if (v->compile) {
        strlcpy(v->log,"Save to SD or a worktree before compiling",sizeof(v->log));
        return 1;
    }
    v->emitted = js;
    return cz_proc_stopping() ? 130 : node_view_vm(v,&v->tty,v->path,
             js ? js : v->source,js ? strlen(js) : v->length);
}

static int execute(void *arg)
{
    node_view_t *v = arg;
    int status = evaluate(v);
#ifdef CZ_ZCLAW
    cz_mutex_lock(&river_lock);
    if (river_owner == v) river_close();
    cz_mutex_unlock(&river_lock);
#endif
#ifdef CZ_RIG_JS
    if (v->anim.js_frames)
        CZ_LOGI("jsrig","frames=%d repeats=%d skipped=%d elapsed=%lu",v->anim.js_frames,v->anim.js_repeat,
            v->anim.js_skipped,(unsigned long)(v->anim.js_last-v->anim.js_first));
#endif
#ifdef CZ_RIG_AUTO
    ar_close(v->anim.autonomous);
#endif
#ifdef CZ_RIG_SHARED
    if (v->anim.shared) sr_end(v->anim.shared);
#endif
    cz_tty_release(&v->tty);
    v->status = status;
    v->done = true;
    CZ_LOGI("jsapp", "VM exit %d",status);
    cz_ui_request_redraw();
    return status;
}

#ifdef CZ_ZCLAW
// The same fixed RGB PNG layout as tgl_write_png and sketch.mjs. Keep only
// a half-size RGB565 copy, never a VM pointer or an open SD file.
static u16 picture[160*85];
static u64 picture_until;

void node_chat_picture(const void *data,size_t len)
{
    const u8 *png=data;
    picture_until=0;
    enum { ROW=966 };
    if (!png || len!=43+170*ROW+20 || memcmp(png,"\x89PNG\r\n\x1a\n",8) ||
        memcmp(png+16,"\0\0\1\x40\0\0\0\xaa\x08\x02",10)) return;
    for (int y=0;y<85;y++) {
        const u8 *p=png+49+2*y*ROW;
        for (int x=0;x<160;x++,p+=6) {
            unsigned rgb[3];
            for (int c=0;c<3;c++) rgb[c]=(p[c]+p[c+3]+p[c+ROW]+p[c+ROW+3]+2)/4;
            picture[y*160+x]=CZ_RGB(rgb[0],rgb[1],rgb[2]);
        }
    }
    picture_until=cz_time_ms()+30000;
    CZ_LOGI("zclaw","image preview opened");
    cz_ui_request_redraw();
}

static void draw_picture(node_view_t *v)
{
    const int skin=cz_zclaw_state()->speaker;
    const int x=v->anim.placed.x0+((skin==SKIN_RABBIT||skin==SKIN_BON||skin==SKIN_DENJIRO)?12:132);
    const int y=v->anim.placed.y0+19;
    const u16 bar=CZ_RGB(23,43,66);
    cz_gfx_fill_rect(x-2,y-13,164,100,bar);
    cz_gfx_text(x+3,y-11,"IMAGE",&cz_font_6x8,MINT,bar);
    cz_gfx_text(x+95,y-11,"Esc  Close",&cz_font_6x8,CZ_WHITE,bar);
    cz_gfx_blit(x,y,160,85,picture);
}
#endif

static void present_view(node_view_t *v)
{
#ifdef CZ_ZCLAW
    if (v->opening_chat && v->chat_frame && !v->done && picture_until)
        draw_picture(v);
    if (v->opening_chat && v->chat_frame && !v->done)
        cz_lamp_draw(v->anim.placed.x1-15,v->anim.placed.y0+2,cz_zclaw_state()->verification,cz_time_ms());
#else
    (void)v;
#endif
    cz_gfx_present();
}

static void draw(node_view_t *v, u16 *pixels)
{
    int x = v->source ? 22 : 0, y = v->source ? 32 : 0;
    int w = CZ_LCD_WIDTH-2*x, h = CZ_LCD_HEIGHT-y-(v->source ? 16 : 0);
    cz_gfx_state_t state;
    cz_gfx_t surface;
    cz_gfx_save(&state);
    cz_gfx_surface_init(&surface,pixels,w,h);
    cz_gfx_set_target(&surface);
    cz_gfx_clear(PAPER);
    cz_shapo_t *s = cz_shapo_wrap(pixels,w,h);
#ifdef CZ_OXIDE_CZC
    if (v->build) {
        const char *title = !v->done ? "Checking / building..." : v->status ? "Build failed" :
                            v->info.cached ? "Cache hit" : "Cache saved";
        cz_gfx_text(10,8,title,&cz_font_8x16,v->status ? CZ_RED : MINT,PAPER);
        if (v->done) {
            char line[64];
            snprintf(line,sizeof(line),"%lu.%lu ms",v->elapsed/1000,(v->elapsed/100)%10);
            cz_gfx_text(196,12,line,&cz_font_6x8,CZ_WHITE,PAPER);
            if (!v->status) {
                snprintf(line,sizeof(line),"JS  %u B     CZC  %u B",v->info.js,v->info.bytes);
                cz_gfx_text(10,41,line,&cz_font_6x8,CZ_WHITE,PAPER);
                snprintf(line,sizeof(line),"Index  %u B     Hints  %u B",v->info.index,v->info.hints);
                cz_gfx_text(10,58,line,&cz_font_6x8,CZ_WHITE,PAPER);
                if (v->measured) {
                    snprintf(line,sizeof(line),"Peak heap +%lu B",v->peak);
                    cz_gfx_text(10,74,line,&cz_font_6x8,MINT,PAPER);
                }
                cz_gfx_text(10,101,v->info.index ? "Ctrl+H  Type     Ctrl+D  Definition" :
                            "No index  /  Use TS service",&cz_font_6x8,MINT,PAPER);
            }
        }
        if (v->done && v->status) {
            cz_rect_t rect = {10,34,w-10,h-4};
            cz_gfx_text_box(&rect,v->log,&cz_font_8x16,CZ_WHITE,PAPER,CZ_ALIGN_LEFT,17,true);
        } else {
            cz_gfx_text_fit(10,v->done ? 88 : 80,v->path,w-20,&cz_font_6x8,MUTED,PAPER);
        }
    } else
#endif
#ifdef CZ_ZCLAW
    if (v->opening_chat && !v->revision && !v->done) {
        cz_gfx_text_center(39,cz_zclaw_name(cz_zclaw_skin()),&cz_font_8x16,MINT,PAPER);
        cz_gfx_text_center(65,"会話を準備中",&cz_font_8x16,CZ_WHITE,PAPER);
        unsigned phase=(cz_time_ms()/250)%8;
        for (unsigned i=0;i<8;i++)
            cz_gfx_fill_rect(w/2-47+12*i,94,10,3,i==phase?MINT:CZ_RGB(45,69,92));
        cz_gfx_text_center(h-30,"Esc  ホームに戻る",&cz_font_8x16,MUTED,PAPER);
    } else
#endif
    if (v->revision && !v->done && s) render(v,s,w);
    else {
        const char *title = v->done ? (v->status ? "Execution failed" : "Finished") : "Running";
        cz_gfx_text(10,8,title,&cz_font_8x16,v->status ? CZ_RED : MINT,PAPER);
        cz_rect_t rect = {10,32,w-10,h-8};
        cz_gfx_text_box(&rect, v->log[0] ? v->log : v->path, &cz_font_8x16, CZ_WHITE, PAPER,
                        CZ_ALIGN_LEFT, 17, true);
    }
    cz_shapo_unwrap(s);
    cz_gfx_restore(&state);
    if (v->source) {
        cz_gfx_fill_rect(x-2,y-16,w+4,h+18,CZ_RGB(43,66,86));
        const char *caption = "PREVIEW";
#ifdef CZ_OXIDE_CZC
        if (v->build) caption = "BUILD  /  CZC   tsgo + esbuild";
#endif
        cz_gfx_text(x+5,y-12,caption,&cz_font_6x8,MINT,CZ_RGB(43,66,86));
        if (v->revision && !v->done)
            cz_gfx_text(x+104,y-12,"I  Install",&cz_font_6x8,CZ_WHITE,CZ_RGB(43,66,86));
        cz_gfx_text(x+w-64,y-12,v->done ? "Esc  Back" : "Esc  Stop",&cz_font_6x8,CZ_WHITE,CZ_RGB(43,66,86));
    }
    cz_gfx_blit(x,y,w,h,pixels);
    present_view(v);
}

static void present_frame(node_view_t *v, u16 *pixels)
{
    animation_t *a=&v->anim;
    cz_rect_t p=a->placed, r=a->dirty;
    if (a->full || a->overlay || v->done) {
        draw(v,pixels);
    } else if (!cz_rect_empty(&p)) {
        r.x1=CZ_MIN(r.x1,p.x1-p.x0);
        r.y1=CZ_MIN(r.y1,p.y1-p.y0);
        if (cz_rect_empty(&r)) return;
        int dx=p.x0+(v->source?22:0), dy=p.y0+(v->source?32:0);
        for (int y=r.y0;y<r.y1;y++)
            cz_gfx_blit(dx+r.x0,dy+y,r.x1-r.x0,1,a->front+y*a->layer[0].w+r.x0);
        present_view(v);
    } else return;
#ifdef CZ_FRAME_STATS
    if (!cz_rect_empty(&r)) frame_report(a,(r.x1-r.x0)*(r.y1-r.y0));
#endif
}

/* The editor lends one immutable snapshot through the modal call. Joining
 * before returning also prevents stale redraws and callbacks on a later run. */
int cz_node_preview(const char *path, const char *source, size_t len, int compile)
{
    node_view_t *v = cz_calloc(1,sizeof(*v));
    u16 *pixels = cz_malloc(CZ_LCD_WIDTH*CZ_LCD_HEIGHT*sizeof(u16));
    int rc = 0;
    if (!v || !pixels) goto fail;
    v->path = path;
    v->source = source;
    v->length = len;
    v->compile = compile;
#ifdef CZ_ZCLAW
    v->opening_chat=!source && path && !strcmp(path,cz_zclaw_entry());
#endif
#ifdef CZ_RIG_SHARED
    v->anim.shared_enabled=v->opening_chat;
#endif
#ifdef CZ_OXIDE_CZC
    v->build = compile == 2;
#endif
    v->action = v->focus = -1;
    v->tty = (cz_tty_t){.priv=v,.read=no_input,.write=output,.get_size=dimensions};
    cz_proc_spec_t spec = {.name="jsapp",.main=execute,.arg=v,.stack_size=(compile ? 2u : 1u)<<20,
                           .prio=CZ_PRIO_NORMAL};
    int pid = cz_proc_spawn(&spec);
    if (pid < 0) goto fail;
    animation_t *a=&v->anim;
    a->full=true;
#ifdef CZ_ZCLAW
    enum cz_lamp last_check=CZ_LAMP_OFF;
    u64 last_picture=0, ignore_escape_until=0;
#endif
    for (;;) {
#ifdef CZ_ZCLAW
        if (v->opening_chat) {
            if (picture_until && cz_time_ms()>=picture_until) picture_until=0;
            if (last_picture && !picture_until) {
                ignore_escape_until=cz_time_ms()+500;
                CZ_LOGI("zclaw","image preview closed");
            }
            if (picture_until!=last_picture) a->full=true;
            last_picture=picture_until;
            enum cz_lamp frame=cz_lamp_frame(cz_zclaw_state()->verification,cz_time_ms());
            if (frame!=last_check) a->full=true;
            last_check=frame;
        }
#endif
#ifdef CZ_RIG_SHARED
        if (a->shared && a->shared->pending && sr_complete(a->shared)) {
            a->shared->pending=false;
            if (sr_flush(a)) commit_canvas(a);
            else a->painting=false;
        }
#endif
        if (a->ready) {
#ifdef CZ_ZCLAW
            if (v->opening_chat && !v->chat_frame) {
                v->chat_frame=true;
                a->full=true;
                present_frame(v,pixels);
                CZ_LOGI("zclaw","first avatar frame");
            } else
#endif
                present_frame(v,pixels);
            a->ready=false;
        } else if (a->full) draw(v,pixels);
        a->full=false;
        int wait=-1;
#ifdef CZ_RIG_SHARED
        // Keep displaying the previous generation. Retry on the next
        // presentation tick or earlier if a UI event arrives.
        if (a->shared && a->shared->pending) {
            u64 now=cz_time_us();
            int period=a->fps ? (1000+a->fps-1)/a->fps : 17;
            wait=a->due>now ? CZ_MIN(period,(int)((a->due-now+999)/1000)) : period;
        }
#endif
        if (!v->done && a->fps && !a->requested && !a->painting && cz_display_is_on()) {
            u64 now=cz_time_us();
            if (now>=a->due) {
                u64 period=(1000000u+a->fps/2)/a->fps;
                a->due=(now-a->due>=period ? now : a->due)+period;
                a->requested=true;
                cz_tty_signal_input(&v->tty);
            } else wait=(int)((a->due-now+999)/1000);
        }
        cz_ui_event_t e;
#ifdef CZ_ZCLAW
        bool opening=v->opening_chat && !v->revision && !v->done;
        if (opening && cz_display_is_on()) wait=250;
        if (v->opening_chat && picture_until) {
            const u64 now=cz_time_ms();
            const int timeout=picture_until>now?(int)(picture_until-now):0;
            if (wait<0 || timeout<wait) wait=timeout;
        }
        if (v->opening_chat && cz_zclaw_state()->verification==CZ_LAMP_PULSE && cz_display_is_on()) {
            int tick=320-(int)(cz_time_ms()%320);
            if (wait<0 || wait>tick) wait=tick;
        }
#endif
        int type = cz_ui_get_event(&e,wait);
        if (type == CZ_UI_EV_QUIT) { rc = -1; break; }
        if (type == CZ_UI_EV_REDRAW && !a->ready) a->full=true;
#ifdef CZ_ZCLAW
        // A shortcut pressed before mount must not act on an absent input
        // or approve anything in the first frame. Plain Tab/Esc still exit.
        if (opening) {
            a->full=true;
            if (cz_ui_key_down(&e) && e.key.action==CZ_KEY_PRESSED &&
                !(e.key.mods & (CZ_MOD_CTRL|CZ_MOD_SHIFT|CZ_MOD_ALT)) &&
                (e.key.code==CZ_KEY_ESC || e.key.code==CZ_KEY_TAB)) break;
            continue;
        }
        // Esc may have been queued while the image was still visible.
        // Repeats of that press must never cancel the task or exit chat.
        if (v->opening_chat && cz_ui_key_down(&e) && e.key.code==CZ_KEY_ESC) {
            if (picture_until || last_picture) {
                picture_until=0;
                ignore_escape_until=cz_time_ms()+500;
                a->full=true;
                continue;
            }
            if (e.key.action!=CZ_KEY_PRESSED || cz_time_ms()<ignore_escape_until) continue;
        }
        if (v->opening_chat && cz_zclaw_play_asked()) {
            if (cz_zclaw_play()) { rc=-1; break; }
            a->full=true;
            continue;
        }
#endif
        if (!cz_ui_key_down(&e)) continue;
        a->full=true;
        int key = e.key.code;
        /* A confirmation owns its keys. Never turn Enter, an IME commit,
         * a shortcut or auto-repeat into approval. */
        if (!v->done && v->focus >= 0 && v->trees[v->front].nodes[v->focus].confirm) {
            if (key == CZ_KEY_TAB && !(e.key.mods & CZ_MOD_SHIFT)) break;
            if (e.key.action != CZ_KEY_PRESSED || v->action >= 0 ||
                (e.key.mods & (CZ_MOD_CTRL | CZ_MOD_ALT))) continue;
            int ch = key == CZ_KEY_LEFT ? 1 : key == CZ_KEY_RIGHT ? 2 :
                     key == CZ_KEY_Y ? 'y' : key == CZ_KEY_N ? 'n' : 0;
            if (ch) {
                v->pressed = v->revision;
                v->action = v->focus + (ch << 8);
                cz_tty_signal_input(&v->tty);
            }
            continue;
        }
        int shortcut = key == CZ_KEY_TAB && (e.key.mods & CZ_MOD_SHIFT) ? 3 :
                       key == CZ_KEY_W && (e.key.mods & CZ_MOD_CTRL) ? 4 : 0;
        if (shortcut && !v->done && v->focus >= 0 && v->trees[v->front].nodes[v->focus].modes) {
            if (e.key.action == CZ_KEY_PRESSED && v->action < 0) {
                v->pressed = v->revision;
                v->action = v->focus + (shortcut << 8);
                cz_tty_signal_input(&v->tty);
            }
            continue;
        }
#ifdef CZ_ZCLAW
        if (v->opening_chat) {
            if (key == CZ_KEY_TAB) break;
            if (key == CZ_KEY_ESC && e.key.action == CZ_KEY_PRESSED &&
#ifdef CZ_IME_SKK
                cz_ime_mode(v->ime) != CZ_IME_ROMAJI && cz_ime_mode(v->ime) != CZ_IME_READING &&
                cz_ime_mode(v->ime) != CZ_IME_CANDIDATE &&      /* those take Esc themselves */
#endif
                cz_zclaw_stop()) continue;
            enum cz_zclaw_key_result handled=cz_zclaw_shortcut(&e.key);
            if (handled==ZCLAW_LEAVE) { rc=-1; break; }
            if (handled==ZCLAW_HANDLED) continue;
        }
#endif
        int kind = v->focus >= 0 ? v->trees[v->front].nodes[v->focus].kind : -1;
        if (!v->done && kind == 6) {
            if ((key == CZ_KEY_ENTER || key == CZ_KEY_SPACE) &&
                (e.key.mods & (CZ_MOD_CTRL | CZ_MOD_ALT))) continue;
            if (key == CZ_KEY_ENTER && e.key.action != CZ_KEY_PRESSED) continue;
#ifdef CZ_IME_SKK
            char text[CZ_IME_CAP];
            int before = cz_ime_mode(v->ime);
            int n = cz_ime_filter(&v->ime, &e.key, text);
            int after = cz_ime_mode(v->ime);
#ifdef CZ_ZCLAW
            if (v->opening_chat && v->ime_observed && (after == CZ_IME_HIRA || after == CZ_IME_KATA))
                cz_ime_overlay(v->ime,NULL);
            else
#endif
                cz_ime_cursor(v->ime,v->caret_x,v->caret_y,v->caret_h);
            if (before != after) {
                v->ime_changed = true;
                cz_tty_signal_input(&v->tty);
            }
            if (n == CZ_IME_PREEDIT) continue;
            if (n > 0) {
                if (v->action < 0) {
                    memcpy(v->commit, text, n);
                    v->commit[n] = 0;
                    v->pressed = v->revision;
                    v->action = NODE_COMMIT + v->focus;
                    cz_tty_signal_input(&v->tty);
                } else cz_ui_toast("入力待ち",600);
                continue;
            }
#endif
        }
        if (key == CZ_KEY_ESC) break;
        if (v->done) continue;
        int ch = 0;
        if (kind == 6 && !(e.key.mods & CZ_MOD_CTRL)) {
            if (key == CZ_KEY_BACKSPACE) ch = 8;
            else if (e.key.ch >= 32 && e.key.ch < 127) ch = e.key.ch;
        }
        const bool paging=kind==6 && v->trees[v->front].nodes[v->focus].paging;
#ifdef CZ_ZCLAW
        if (v->opening_chat && paging) {
            if (key==CZ_KEY_UP || key==CZ_KEY_DOWN) ch=key==CZ_KEY_UP?1:2;
        } else
#endif
        if ((kind==7 || paging) && (key==CZ_KEY_LEFT || key==CZ_KEY_RIGHT))
            ch=key==CZ_KEY_LEFT?1:2;
        if (ch) {
            if (v->action < 0) {
                v->action = v->focus + (ch << 8);
                v->pressed = v->revision;
                cz_tty_signal_input(&v->tty);
            }
            continue;
        }
        if (key == CZ_KEY_I && e.key.action == CZ_KEY_PRESSED && v->source && v->revision) {
            const char *code = v->emitted ? v->emitted : v->source;
            int result = cz_jsapp_install(v->path,code,v->emitted ? strlen(code) : v->length);
            if (result != -CZ_ECANCELED)
                cz_ui_toast(result ? "Install failed" : "Installed - HOME to launch",1800);
            continue;
        }
        if (key == CZ_KEY_UP || key == CZ_KEY_LEFT) focus(v,-1);
        if (key == CZ_KEY_DOWN || key == CZ_KEY_RIGHT || key == CZ_KEY_TAB) focus(v,1);
        if ((key == CZ_KEY_ENTER || (key == CZ_KEY_SPACE && kind != 6)) && v->focus >= 0 && v->action < 0) {
            v->action = v->focus;
            v->pressed = v->revision;
            cz_tty_signal_input(&v->tty);
        }
    }
#ifdef CZ_IME_SKK
    cz_ime_close(&v->ime);
#endif
    if (!v->done) cz_proc_kill(pid,CZ_SIGTERM);
    cz_proc_wait(pid,NULL,-1);
#ifdef CZ_FRAME_STATS
    cz_frame_threads[0]=cz_frame_threads[1]=NULL;
#endif
    cz_free(v->emitted);
    goto out;
fail:
    cz_ui_toast("Cannot start JS app",1500);
out:
    if (v) animation_free(&v->anim);
    cz_free(pixels);
    cz_free(v);
    return rc;
}

int node_view_show(const char *path) { return cz_node_preview(path,NULL,0,0); }

#ifdef CZ_ZCLAW
#include <cz/crypto.h>
/* Exercise the real VM, widget callbacks and Canvas command buffers without
 * changing the foreground app's global graphics target. */
int cz_zclaw_probe(const char *path,const char *keys,char *out,size_t cap)
{
    size_t count=strlen(keys);
    if (count>10 || strspn(keys,"ELRUD")!=count) return -1;
    node_view_t *v=cz_calloc(1,sizeof *v);
    if (!v) return -1;
    /* Borrow the same TSX snapshot as an editor preview. Re-bundling a
     * generated JS file as a module loses its default export. */
    char *source=NULL;
    if (cz_read_file(path,&source,&v->length)) {
        strlcpy(out,"Cannot read App.tsx",cap);
        cz_free(v);
        return -1;
    }
    v->path=path;
    v->source=source;
    v->compile=true;
    v->action=v->focus=-1;
    v->tty=(cz_tty_t){.priv=v,.read=no_input,.write=output,.get_size=dimensions};
    cz_proc_spec_t spec={.name="zclaw-probe",.main=execute,.arg=v,.stack_size=2u<<20,.prio=CZ_PRIO_NORMAL};
    int pid=cz_proc_spawn(&spec), rc=-1;
    if (pid<0) { cz_free(source); cz_free(v); return -1; }
    u8 hashes[11][32];
    u64 until=cz_time_ms()+10000;
    size_t used=0;
    for (size_t i=0;i<=count;i++) {
        while ((!v->revision || v->probe_wait) && !v->done && !cz_proc_stopping() && cz_time_ms()<until)
            cz_proc_sleep_ms(10);
        if (v->done || !v->revision || v->probe_wait || cz_proc_stopping() || v->anim.fps) goto done;
        tree_t *t=&v->trees[v->front];
        cz_sha256_ctx hash;
        cz_sha256_init(&hash);
        cz_sha256_update(&hash,&v->focus,sizeof v->focus);
        for (int j=0;j<t->count;j++) {
            const widget_t *w=&t->nodes[j];
            cz_sha256_update(&hash,w,offsetof(widget_t,label));
            cz_sha256_update(&hash,w->label,strlen(w->label)+1);
        }
        cz_sha256_update(&hash,t->vectors,t->used*sizeof(int));
        cz_sha256_final(&hash,hashes[i]);
        size_t first=0;
        while (first<i && memcmp(hashes[first],hashes[i],32)) first++;
        used+=snprintf(out+used,cap-used,"%s%u%s",i?",":"[",(unsigned)first,i==count?"]":"");
        if (used>=cap) goto done;
        if (i==count) { rc=0; break; }
        if (keys[i]=='E') {
            if (v->focus<0 || v->action>=0) goto done;
            v->probe_wait=true;
            v->pressed=v->revision;
            v->action=v->focus;
            cz_tty_signal_input(&v->tty);
        } else {
            focus(v,(keys[i]=='L'||keys[i]=='U')?-1:1);
        }
    }
done:
    if (!v->done) cz_proc_kill(pid,CZ_SIGTERM);
    cz_proc_wait(pid,NULL,-1);
    if (rc) strlcpy(out,*v->log?v->log:"UI did not publish a static frame",cap);
    cz_free(v->emitted);
    cz_free(source);
    animation_free(&v->anim);
    cz_free(v);
    return rc;
}
#endif

static char selected[CZ_PATH_MAX];
static void ui_main(void *unused)
{
    char path[CZ_PATH_MAX];
    strlcpy(path,selected,sizeof(path));
    if (*path) node_view_show(path);
}
CZ_APP(jsview, .title="JS View", .flags=CZ_APP_F_HIDDEN|CZ_APP_F_FULLSCREEN, .main=ui_main);

int cz_jsapp_launch(const char *path)
{
    if (strncmp(path,"/sd/",4) || strlen(path) >= sizeof(selected)) return -CZ_EINVAL;
    if (cz_ui_foreground() == &__cz_app_jsview) return -CZ_EBUSY;
    strlcpy(selected,path,sizeof(selected));
    return cz_app_launch("jsview",NULL);
}

static int jsapp(cz_tty_t *tty, int argc, char **argv)
{
    char path[CZ_PATH_MAX];
    if (argc != 2 || cz_shell_path(tty,argv[1],path,sizeof(path))) return 1;
    return cz_jsapp_launch(path) < 0;
}
CZ_SHELL_CMD(jsapp, "jsapp /sd/App.js - open a native JS view", jsapp);
#endif
