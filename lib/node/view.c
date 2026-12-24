#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#ifdef CZ_ZCLAW
#include <cz/zclaw.h>
#include <cz/ime_skk.h>
#endif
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

#ifdef CZ_NODE
#include "vector.h"
#include "animation.h"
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
    bool enabled;
    char label[128];
} widget_t;

typedef struct {
    widget_t nodes[MAX_NODES];
#ifdef CZ_NODE
    int vectors[VECTOR_WORDS], used;
#endif
    int count;
} tree_t;

struct node_view {
#ifdef CZ_NODE
    animation_t anim;
#endif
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
    bool done;
    char log[512];
#if defined(CZ_ZCLAW) && defined(CZ_IME_SKK)
    cz_ime_t *ime;
    char commit[CZ_IME_CAP];
#endif
};

#if defined(CZ_ZCLAW) && defined(CZ_IME_SKK)
JSValue node_view_commit(JSContext *ctx, node_view_t *v)
{
    return JS_NewString(ctx,v->commit);
}
#endif

#ifdef CZ_NODE
static animation_t *animation_owner(JSContext *ctx)
{
    node_view_t *v = node_view_owner(ctx);
    return v ? &v->anim : NULL;
}

void node_frame_done(node_view_t *v, JSRuntime *rt, size_t backing)
{
    animation_t *a=&v->anim;
    layer_t *l=&a->layer[0];
    cz_rect_t r=a->dirty;
    if (!cz_rect_empty(&r)) {
        for (int y=r.y0;y<r.y1;y++) {
            int at=y*l->w+r.x0;
            memcpy(a->front+at,l->pixels+at,(r.x1-r.x0)*sizeof(u16));
        }
    }
#ifdef CZ_FRAME_STATS
    cz_frame_stats(rt,a->stats);
    a->paint_us+=cz_time_us()-a->paint_start;
    cz_frame_threads[0]=cz_thread_self();
    a->backing=backing;
#endif
    a->painting=false;
    a->ready=true;
    cz_ui_request_redraw();
}

#endif
static void focus(node_view_t *v, int step)
{
    tree_t *tree = &v->trees[v->front];
    int n = tree->count;
    for (int i = 0; i < n; i++) {
        v->focus = (v->focus + n + step) % n;
        if (tree->nodes[v->focus].enabled) return;
    }
    v->focus = -1;
}

#ifdef CZ_NODE
/* The producer yields only on core 0. Publish the entire tree at once,
 * keeping JS values and event handlers exclusively in the owning VM. */
JSValue node_view_publish(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    node_view_t *v = node_view_owner(ctx);
    int32_t a[7];
    if (!v || (argc != 1 && argc != 9 && argc != 10)) return JS_ThrowTypeError(ctx, "Bad widget");
    for (int i = 0; i < (argc == 1 ? 1 : 7); i++)
        if (JS_ToInt32(ctx, &a[i], argv[i])) return JS_EXCEPTION;
    int i = a[0];
    tree_t *t = &v->trees[1-v->front];
    if (argc == 1) {
        if (i < 0 || i > MAX_NODES) return JS_ThrowRangeError(ctx, "Widget limit");
        t->count = i;
        v->front ^= 1;
        v->anim.full=true;
        v->revision++;
        if (v->revision == 1) CZ_LOGI("jsapp", "UI mounted");
        if (v->focus < 0 || v->focus >= i || !t->nodes[v->focus].enabled) {
            v->focus = -1;
            focus(v, 1);
        }
        cz_ui_request_redraw();
        return JS_UNDEFINED;
    }
    if (i < 0 || i >= MAX_NODES || a[1] < -1 || a[1] >= i || a[2] < 0 || a[2] > 8)
        return JS_ThrowRangeError(ctx, "Invalid tree or more than 96 widgets");
    widget_t *w = &t->nodes[i];
    if (!i) t->used = 0;
    if (a[2] == 4) {
        if (argc != 10) return JS_ThrowTypeError(ctx, "Missing drawing");
        size_t bytes;
        const u8 *data = JS_GetArrayBuffer(ctx,&bytes,argv[9]);
        if (!data && JS_HasException(ctx)) return JS_EXCEPTION;
        if (bytes % sizeof(int) || bytes > (VECTOR_WORDS-t->used)*sizeof(int))
            return JS_ThrowRangeError(ctx,"Drawing limit");
        w->start = t->used;
        w->words = bytes/sizeof(int);
        if (bytes) memcpy(t->vectors+t->used,data,bytes);
        if (!vector_valid(t->vectors+t->used,w->words))
            return JS_ThrowRangeError(ctx,"Invalid drawing");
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
    w->enabled = (w->kind == 3 || w->kind == 6 || w->kind == 7) && JS_ToBool(ctx, argv[8]);
    const char *text = JS_ToCString(ctx, argv[7]);
    if (!text) return JS_EXCEPTION;
    strlcpy(w->label, text, sizeof(w->label));
    JS_FreeCString(ctx, text);
    return JS_UNDEFINED;
}

int node_view_action(node_view_t *v)
{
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
            int tw = cz_gfx_text_width(w->label,&cz_font_8x16);
            cz_gfx_text_fit(x+CZ_MAX(4,(span-tw)/2),y+5,w->label,span-8,&cz_font_8x16,fg,bg);
        }
    }
}

#else
/* The producer yields only on core 0. Publish the entire tree at once,
 * keeping JS values and event handlers exclusively in the owning VM. */
bool oxide_widget(node_view_t *v, int count, const int *a, const char *text, bool enabled)
{
    if (!v || (count != 1 && count != 9)) return false;
    int i = a[0];
    tree_t *t = &v->trees[1-v->front];
    if (count == 1) {
        if (i < 0 || i > MAX_NODES) return false;
        t->count = i;
        v->front ^= 1;
        v->revision++;
        if (v->revision == 1) CZ_LOGI("jsapp", "UI mounted");
        if (v->focus < 0 || v->focus >= i || !t->nodes[v->focus].enabled) {
            v->focus = -1;
            focus(v, 1);
        }
        cz_ui_request_redraw();
        return true;
    }
    if (i < 0 || i >= MAX_NODES || a[1] < -1 || a[1] >= i || a[2] < 0 || a[2] > 3)
        return false;
    widget_t *w = &t->nodes[i];
    w->parent = a[1];
    w->kind = a[2];
    w->pad = CZ_CLAMP(a[3], 0, 32);
    w->gap = CZ_CLAMP(a[4], 0, 32);
    w->size = a[5];
    u32 rgb = a[6];
    w->color = CZ_RGB(rgb >> 16, rgb >> 8, rgb & 255);
    w->enabled = w->kind == 3 && enabled;
    strlcpy(w->label, text, sizeof(w->label));
    return true;
}

int node_view_action(node_view_t *v)
{
    int action = v->action;
    v->action = -1;
    return v->pressed == v->revision ? action : -1;
}

static int measure(tree_t *tree, int i)
{
    widget_t *w = &tree->nodes[i];
    if (w->kind == 3) return 26;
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
            } else {
                y += b->offset;
                b->offset += w->height + p->gap;
            }
        }
        boxes[i] = (struct box){x,y,span,0};
        if (span <= 0) continue;
        if (w->kind == 2) {
            const cz_font_t *font = w->size <= 10 ? &cz_font_6x8 : &cz_font_8x16;
            cz_gfx_text_fit(x,y+1,w->label,span,font,w->color,PAPER);
        } else if (w->kind == 3 && span >= 12) {
            bool active = i == v->focus;
            u16 bg = active ? MINT : CZ_RGB(38,52,74);
            u16 fg = active ? PAPER : w->enabled ? CZ_WHITE : MUTED;
            cz_shapo_fill_round_rect(s,x,y,span,26,6,bg,255);
            int tw = cz_gfx_text_width(w->label,&cz_font_8x16);
            cz_gfx_text_fit(x+CZ_MAX(4,(span-tw)/2),y+5,w->label,span-8,&cz_font_8x16,fg,bg);
        }
    }
}

#endif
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
#ifdef CZ_SELFTEST_ESBUILD
#ifdef CZ_OXIDE_SHELL
    if (v->source && !strncmp(v->path,"/sd/",4)) {
#else
    if (v->compile && !strncmp(v->path,"/sd/",4)) {
#endif
        int rc = cz_esbuild_preview(&v->tty,v->path,v->source,v->length,
                                     v->log,sizeof(v->log),&js);
        if (rc) return cz_proc_stopping() ? 130 : rc;
        v->log[0] = 0;
    } else
#endif
    if (v->compile) {
#ifdef CZ_TYPESCRIPT
        extern int cz_ts_emit(const char *, const char *, size_t, char *, size_t, char **);
        if (cz_ts_emit(v->path,v->source,v->length,v->log,sizeof(v->log),&js)) return 1;
        v->log[0] = 0;
#else
        strlcpy(v->log,"TypeScript is unavailable",sizeof(v->log));
        return 1;
#endif
    }
    v->emitted = js;
    return cz_proc_stopping() ? 130 : node_view_vm(v,&v->tty,v->path,
             js ? js : v->source,js ? strlen(js) : v->length);
}

static int execute(void *arg)
{
    node_view_t *v = arg;
    int status = evaluate(v);
    cz_tty_release(&v->tty);
    v->status = status;
    v->done = true;
    CZ_LOGI("jsapp", "VM exit %d",status);
    cz_ui_request_redraw();
    return status;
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
    cz_gfx_present();
}

#ifdef CZ_NODE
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
        cz_gfx_present();
    } else return;
#ifdef CZ_FRAME_STATS
    if (!cz_rect_empty(&r)) frame_report(a,(r.x1-r.x0)*(r.y1-r.y0));
#endif
}

#endif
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
#ifdef CZ_OXIDE_CZC
    v->build = compile == 2;
#endif
    v->action = v->focus = -1;
    v->tty = (cz_tty_t){.priv=v,.read=no_input,.write=output,.get_size=dimensions};
    cz_proc_spec_t spec = {.name="jsapp",.main=execute,.arg=v,.stack_size=(compile ? 2u : 1u)<<20,
                           .prio=CZ_PRIO_NORMAL};
    int pid = cz_proc_spawn(&spec);
    if (pid < 0) goto fail;
#ifdef CZ_NODE
    animation_t *a=&v->anim;
    a->full=true;
    for (;;) {
        if (a->ready) {
            present_frame(v,pixels);
            a->ready=false;
        } else if (a->full) draw(v,pixels);
        a->full=false;
        int wait=-1;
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
        int type = cz_ui_get_event(&e,wait);
        if (type == CZ_UI_EV_QUIT) { rc = -1; break; }
        if (type == CZ_UI_EV_REDRAW && !a->ready) a->full=true;
        if (!cz_ui_key_down(&e)) continue;
        a->full=true;
#else
    for (;;) {
        draw(v,pixels);
        cz_ui_event_t e;
        int type = cz_ui_get_event(&e,-1);
        if (type == CZ_UI_EV_QUIT) { rc = -1; break; }
        if (!cz_ui_key_down(&e)) continue;
#endif
        int key = e.key.code;
#ifdef CZ_ZCLAW
        if (!source && !strcmp(path, CZ_SORA_APP)) {
            if (key == CZ_KEY_TAB) break;
#ifdef CZ_IME_SKK
            if (!v->done && v->focus>=0 && v->trees[v->front].nodes[v->focus].kind==6) {
                char text[CZ_IME_CAP];
                int n=cz_ime_filter(&v->ime,&e.key,text);
                if (n==CZ_IME_PREEDIT) continue;
                if (n>0) {
                    if (v->action<0) {
                        memcpy(v->commit,text,n);
                        v->commit[n]=0;
                        v->pressed=v->revision;
                        v->action=NODE_COMMIT+v->focus;
                        cz_tty_signal_input(&v->tty);
                    } else cz_ui_toast("入力待ち",600);
                    continue;
                }
            }
#endif
            if (e.key.mods & CZ_MOD_CTRL) {
                if (key == CZ_KEY_O) { cz_sora_open_file(); continue; }
                if (key == CZ_KEY_K) { cz_sora_review(); continue; }
            }
        }
#endif
        if (key == CZ_KEY_ESC) break;
        if (v->done) continue;
        int kind = v->focus >= 0 ? v->trees[v->front].nodes[v->focus].kind : -1;
        int ch = 0;
        if (kind == 6 && !(e.key.mods & CZ_MOD_CTRL)) {
            if (key == CZ_KEY_BACKSPACE) ch = 8;
            else if (e.key.ch >= 32 && e.key.ch < 127) ch = e.key.ch;
        }
        if (kind == 7 && (key == CZ_KEY_LEFT || key == CZ_KEY_RIGHT))
            ch = key == CZ_KEY_LEFT ? 1 : 2;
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
        if ((key == CZ_KEY_ENTER || key == CZ_KEY_SPACE) && v->focus >= 0 && v->action < 0) {
            v->action = v->focus;
            v->pressed = v->revision;
            cz_tty_signal_input(&v->tty);
        }
    }
#if defined(CZ_ZCLAW) && defined(CZ_IME_SKK)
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
#ifdef CZ_NODE
    if (v) animation_free(&v->anim);
#endif
    cz_free(pixels);
    cz_free(v);
    return rc;
}

int node_view_show(const char *path) { return cz_node_preview(path,NULL,0,0); }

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
