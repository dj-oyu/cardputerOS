/* A WebGL canvas that moves on a page that stands still, on a monitor.
 *
 * The picture of WebGL is small (512 pixels at most) and the page is painted with the monitor's own: to enlarge the one into the
 * other for every frame takes the renderer longer than the frame.  So the picture becomes a layer of its own that the display's
 * hardware enlarges (cz_ui_set_over), and the page is not painted at all until it changes.
 *
 * What the page has above the canvas (text, buttons) goes into a cover above that layer.  No painter is asked for it: the page
 * is painted with a black canvas and with a white one.  Where both are equal the canvas is not seen; the difference says how much
 * of it shows through, and the black one is the colour above it, multiplied with that already.
 *
 * All of this is core 0's.  web_layer_show() comes from the scripts' thread, the rest from the app's. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/ui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

#define FRAME_US  20000                  /* no layer reads a buffer any more so long after it was shown last */
#define DOM_STYLE 19
#define DOM_LAYER 180                    /* blood/canvas.blood */
enum { AS_IT_IS, BLACK, WHITE, NOTHING, WHERE };

static cz_mutex_t mx = CZ_MUTEX_INIT(mx);
static struct {
    bool armed;                          /* the page does not have the pictures: leave() before it is painted */
    bool on;                             /* the pictures come here */
    bool up;                             /* and are shown */
    bool going;                          /* still shown, but with no new ones: web_layer_gone() */
    bool ahead;                          /* there was one that the page has not got */
    web_gl_picture_t p;
    int pitch, front;
    u8 *buf[3];
    u64 since[3];                        /* not the front one since */
    u32 *cover;
    u32 frames;
    u64 t0;
} L;

bool web_layer_on(void) { return L.armed; }
bool web_layer_live(void) { return L.on; }

static void copy(u8 *to, const web_gl_picture_t *p)
{
    for (int y = 0; y < p->h; y++, to += L.pitch) {
        if (p->px) {
            memcpy(to, p->px + (size_t)y * (size_t)p->w, (size_t)p->w * 2);
            continue;
        }
        const u32 *s = p->px4 + (size_t)y * (size_t)p->w;
        u32 row[WEB_GL_SIDE], *o = (u32 *)to;
        memcpy(row, s, (size_t)p->w * 4);        /* the target is not in the cache */
        web_gl_tame(row, p->w, p->straight);
        for (int x = 0; x < p->w; x++)
            o[x] = (row[x] & 0xff00ff00u) | (row[x] & 255) << 16 | (row[x] >> 16 & 255);
    }
}

bool web_layer_show(const web_gl_picture_t *p)
{
    if (!L.armed)
        return false;
    cz_mutex_lock(&mx);
    bool ok = L.on && p->node == L.p.node && p->w == L.p.w && p->h == L.p.h && !p->px == !L.p.px;
    if (ok) {
        const int n = (L.front + 1) % 3;
        const u64 now = cz_time_us(), ready = L.since[n] + FRAME_US;
        if (L.up && now < ready)
            cz_sleep_us(ready - now);
        copy(L.buf[n], p);
        ok = !L.up || cz_ui_over_frame(L.buf[n]);
        if (ok) {
            L.since[L.front] = cz_time_us();
            L.front = n;
            L.ahead = true;
            L.frames++;
        }
    }
    if (!ok)
        L.on = L.ahead = false;          /* the page gets this one, the app hears of it and calls leave() */
    cz_mutex_unlock(&mx);
    return ok;
}

static void ask(int as)
{
    const char *text;
    size_t n;
    web_engine_dom(DOM_LAYER, (u32)L.p.node, (u32)as, 0, "", 0, "", 0, &text, &n);
}

/* The last picture as the page has them: RGBA, page_w wide. */
static void give_back(void)
{
    const int w = L.p.page_w, h = L.p.h;
    u32 *px = cz_malloc((size_t)w * (size_t)h * 4);
    if (!px)
        return;
    for (int y = 0; y < h; y++) {
        const u8 *row = L.buf[L.front] + (size_t)y * (size_t)L.pitch;
        for (int x = 0; x < w; x++) {
            const int from = x * L.p.w / w;
            u32 c;
            if (L.p.px) {
                const u32 v = ((const u16 *)row)[from], r = v >> 11, g = v >> 5 & 63, b = v & 31;
                c = 0xff000000u | (b << 3 | b >> 2) << 16 | (g << 2 | g >> 4) << 8 | (r << 3 | r >> 2);
            } else {
                const u32 v = ((const u32 *)row)[from];
                c = (v & 0xff00ff00u) | (v & 255) << 16 | (v >> 16 & 255);
            }
            px[(size_t)y * (size_t)w + (size_t)x] = c;
        }
    }
    char at[64];
    const char *text;
    size_t n;
    int l = snprintf(at, sizeof at, "%d %d 0 0 %d %d 0 0", w, h, w, h);
    web_engine_dom(WEB_DOM_PUT, (u32)L.p.node, 1, 0, (const char *)px, (size_t)w * (size_t)h * 4, at, (size_t)l, &text, &n);
    cz_free(px);
}

static void buffers_free(void)
{
    for (int i = 0; i < 3; i++) {
        cz_free(L.buf[i]);
        L.buf[i] = NULL;
    }
    cz_free(L.cover);
    L.cover = NULL;
}

u32 web_layer_leave(void)
{
    if (!L.armed)
        return 0;
    cz_mutex_lock(&mx);                  /* a picture that comes meanwhile waits, and goes to the page after this one */
    const u32 ms = (u32)((cz_time_us() - L.t0) / 1000);
    const bool was = L.up;
    L.on = L.up = false;
    if (was)
        cz_ui_over_last();
    ask(AS_IT_IS);
    if (L.ahead)
        give_back();
    L.armed = false;
    cz_mutex_unlock(&mx);
    if (was) {
        L.going = true;
        CZ_LOGI("web", "layer: %u frames in %u ms", (unsigned)L.frames, (unsigned)ms);
    } else
        buffers_free();
    return ms;
}

void web_layer_gone(void)
{
    if (!L.going)
        return;
    L.going = false;
    cz_ui_set_over(NULL);
    cz_sleep_us(FRAME_US);
    buffers_free();
}

/* Where the canvas is seen, in pixels of the window; false: it cannot be a layer. */
static bool place(int top, int left, const cz_gfx_t *g, cz_rect_t *all, cz_rect_t *seen)
{
    const char *text;
    size_t n;
    char s[160];
    if (web_engine_dom(DOM_STYLE, (u32)L.p.node, 0, 0, "transform", 9, "", 0, &text, &n) < 0 || n >= sizeof s)
        return false;
    if (n && !(n == 4 && !memcmp(text, "none", 4)))
        return false;
    if (web_engine_dom(DOM_LAYER, (u32)L.p.node, WHERE, 0, "", 0, "", 0, &text, &n) < 0 || !n || n >= sizeof s)
        return false;
    memcpy(s, text, n);
    s[n] = 0;
    double v[4];
    char *at = s;
    for (int i = 0; i < 4; i++) {
        char *end;
        v[i] = strtod(at, &end);
        if (end == at)
            return false;
        at = end;
    }
    const double k = g->scale, x = (v[0] - left) * k, y = (v[1] - top + CZ_UI_APP_Y) * k;
    if (v[2] < 1 || v[3] < 1 || v[2] > 4096 || v[3] > 4096 || x < -30000 || x > 30000 || y < -30000 || y > 30000)
        return false;
    *all = cz_rect_xywh((int)(x + 32768.5) - 32768, (int)(y + 32768.5) - 32768, (int)(v[2] * k + 0.5), (int)(v[3] * k + 0.5));
    const cz_rect_t page = { 0, CZ_UI_APP_Y * g->scale, WEB_W * g->scale, (CZ_UI_APP_Y + WEB_H) * g->scale };
    return cz_rect_intersect(seen, all, &page) && seen->x1 - seen->x0 >= 64 && seen->y1 - seen->y0 >= 64;
}

/* The page into `g`, with the canvas painted `as`. */
static void shot(int as, int top, cz_gfx_t *g, void (*paint)(cz_gfx_t *to))
{
    ask(as);
    web_engine_draw((u32)top, false);
    cz_gfx_set_target(g);
    paint(g ? g : cz_gfx());
    cz_gfx_set_target(NULL);
}

static bool make_cover(const cz_gfx_t *b, const cz_gfx_t *w, const cz_rect_t *r, int pitch, bool *any)
{
    const int k = b->scale, st = b->width * k;
    const cz_rect_t in = { r->x0 - k, r->y0 - k, r->x1 + k, r->y1 + k };          /* the edge may be between two pixels */
    *any = false;
    for (int y = CZ_UI_APP_Y * k; y < (CZ_UI_APP_Y + WEB_H) * k; y++) {
        const u16 *pb = b->fb + (size_t)y * (size_t)st, *pw = w->fb + (size_t)y * (size_t)st;
        const bool row = y >= in.y0 && y < in.y1;
        for (int x = 0; x < WEB_W * k; x++)
            if (pb[x] != pw[x] && !(row && x >= in.x0 && x < in.x1))
                return false;            /* the canvas is elsewhere, too: turned, or a background */
        if (y >= r->y0 && y < r->y1) {
            u32 *o = (u32 *)((u8 *)L.cover + (size_t)(y - r->y0) * (size_t)pitch);
            for (int x = r->x0; x < r->x1; x++) {
                const u32 p = pb[x], g = p >> 5 & 63, d = (u32)CZ_MAX(0, (int)(pw[x] >> 5 & 63) - (int)g);
                const u32 a = 255 - (d * 255 + 31) / 63, r8 = (p >> 11) * 255 / 31, g8 = g * 255 / 63, b8 = (p & 31) * 255 / 31;
                *o++ = a << 24 | CZ_MIN(r8, a) << 16 | CZ_MIN(g8, a) << 8 | CZ_MIN(b8, a);
                *any |= a != 0;
            }
        }
        if (y % 64 == 63)
            cz_yield();
    }
    return true;
}

bool web_layer_start(int top, int left, void (*paint)(cz_gfx_t *to))
{
    web_layer_gone();
    const cz_gfx_t *g = cz_gfx();
    web_gl_picture_t p;
    if (L.armed || !cz_ui_over_ready() || !web_gl_last(&p))
        return false;
    memset(&L, 0, sizeof L);
    L.p = p;
    cz_rect_t all, r;
    if (!place(top, left, g, &all, &r))
        return false;
    const int bpp = p.px ? 2 : 4, k = g->scale, dw = r.x1 - r.x0, dh = r.y1 - r.y0, cover_pitch = CZ_ALIGN_UP(dw * 4, 64);
    const size_t pixels = (size_t)(g->width * k) * (size_t)(g->height * k);
    L.pitch = CZ_ALIGN_UP(p.w * bpp, 64);
    u16 *shots = cz_malloc(CZ_MAX(pixels, (size_t)WEB_GL_SIDE * WEB_GL_SIDE) * 4);
    bool ok = shots != NULL, any = false;
    for (int i = 0; i < 3; i++)
        ok = (L.buf[i] = cz_memalign(64, (size_t)L.pitch * (size_t)p.h)) && ok;
    L.cover = cz_memalign(64, (size_t)cover_pitch * (size_t)dh);
    ok = ok && L.cover;
    L.t0 = cz_time_us();
    L.armed = true;
    if (ok && (ok = web_gl_last(&p) && p.node == L.p.node && p.w == L.p.w && p.h == L.p.h)) {
        web_gl_kept((u32 *)shots);       /* what the page shows now, until the next one comes */
        for (int y = 0; y < p.h; y++)
            for (int x = 0; x < p.w; x++) {
                const u32 v = ((const u32 *)shots)[(size_t)y * (size_t)p.page_w + (size_t)CZ_MIN(x, p.page_w - 1)];
                u8 *row = L.buf[0] + (size_t)y * (size_t)L.pitch;
                if (p.px)
                    ((u16 *)row)[x] = CZ_RGB(v & 255, v >> 8 & 255, v >> 16 & 255);
                else
                    ((u32 *)row)[x] = (v & 0xff00ff00u) | (v & 255) << 16 | (v >> 16 & 255);
            }
        L.on = true;
        cz_gfx_t black, white;
        memset(shots, 0, pixels * 4);
        cz_gfx_surface_init_scaled(&black, shots, g->width, g->height, k);
        cz_gfx_surface_init_scaled(&white, shots + pixels, g->width, g->height, k);
        shot(BLACK, top, &black, paint);
        shot(WHITE, top, &white, paint);
        ok = make_cover(&black, &white, &r, cover_pitch, &any);
        if (ok) {
            shot(NOTHING, top, NULL, paint);
            cz_mutex_lock(&mx);
            /* The part of the picture that is seen, in whole pixels of it. */
            const int aw = all.x1 - all.x0, ah = all.y1 - all.y0;
            const int x0 = (r.x0 - all.x0) * p.w / aw, y0 = (r.y0 - all.y0) * p.h / ah;
            const int x1 = CZ_CLAMP(((r.x1 - all.x0) * p.w + aw - 1) / aw, x0 + 1, p.w), y1 = CZ_CLAMP(((r.y1 - all.y0) * p.h + ah - 1) / ah, y0 + 1, p.h);
            ok = L.on && cz_ui_set_over(&(cz_ui_over_t){
                .px = L.buf[L.front], .skip = (size_t)y0 * (size_t)L.pitch + (size_t)(x0 * bpp), .w = x1 - x0, .h = y1 - y0, .pitch = L.pitch,
                .alpha = !p.px, .x = r.x0, .y = r.y0, .dw = dw, .dh = dh, .cover = any ? L.cover : NULL, .cover_pitch = cover_pitch });
            L.up = ok;
            cz_mutex_unlock(&mx);
        }
    } else
        ok = false;
    cz_free(shots);
    if (ok) {
        cz_gfx_present();
        CZ_LOGI("web", "layer: %dx%d for %dx%d of the window, %s, made in %u ms", p.w, p.h, dw, dh, any ? "with a cover" : "alone",
                (unsigned)((cz_time_us() - L.t0) / 1000));
        L.t0 = cz_time_us();
        L.frames = 0;
    } else
        web_layer_leave();
    return ok;
}
#endif
