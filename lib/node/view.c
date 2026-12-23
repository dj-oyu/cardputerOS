#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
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

#define MAX_NODES 96
#define PAPER CZ_RGB(14, 21, 34)
#define MINT CZ_RGB(91, 232, 193)
#define MUTED CZ_RGB(151, 169, 192)

typedef struct {
    int parent, kind, pad, gap, size, height;
    u16 color;
    bool enabled;
    char label[128];
} widget_t;

typedef struct {
    widget_t nodes[MAX_NODES];
    int count;
} tree_t;

struct node_view {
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
};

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

#ifdef CZ_NODE
JSValue node_view_publish(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    node_view_t *v = node_view_owner(ctx);
    int32_t a[7];
    if (!v || (argc != 1 && argc != 9)) return JS_ThrowTypeError(ctx, "Bad widget");
    for (int i = 0; i < (argc == 1 ? 1 : 7); i++)
        if (JS_ToInt32(ctx, &a[i], argv[i])) return JS_EXCEPTION;
    const char *text = argc == 9 ? JS_ToCString(ctx, argv[7]) : NULL;
    if (argc == 9 && !text) return JS_EXCEPTION;
    bool ok = oxide_widget(v, argc, a, text, argc == 9 && JS_ToBool(ctx, argv[8]));
    if (text) JS_FreeCString(ctx, text);
    return ok ? JS_UNDEFINED : JS_ThrowRangeError(ctx, "Invalid tree or more than 96 widgets");
}
#endif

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
    for (;;) {
        draw(v,pixels);
        cz_ui_event_t e;
        int type = cz_ui_get_event(&e,-1);
        if (type == CZ_UI_EV_QUIT) { rc = -1; break; }
        if (!cz_ui_key_down(&e)) continue;
        int key = e.key.code;
        if (key == CZ_KEY_ESC) break;
        if (v->done) continue;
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
    if (!v->done) cz_proc_kill(pid,CZ_SIGTERM);
    cz_proc_wait(pid,NULL,-1);
    cz_free(v->emitted);
    goto out;
fail:
    cz_ui_toast("Cannot start JS app",1500);
out:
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
