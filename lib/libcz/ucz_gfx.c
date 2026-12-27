/* libcz: the app's window.  gui/gfx (compiled into libcz) draws into surfaces
 * in the app's own memory; presenting one is a system call that copies what
 * changed into the window's surface.  Dialogs, toasts and the status bar are
 * the kernel's.  The scalable fonts are rendered in the kernel, glyph by
 * glyph, and cached here. */
#include <cz/gfx.h>
#include <cz/mem.h>
#include <cz/power_pm.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <cz/vfont.h>
#include <string.h>
#include "ucz.h"
#include "usys.h"

static us_theme_t theme;
static cz_gfx_ctx_t shadow;

/* Surfaces with the window's size and scale.  What was drawn stays (scaled, from the top
 * left corner) until the app draws again. */
static u16 *surface(const cz_gfx_t *old, int w, int h, int s)
{
    int st = w * s, os = cz_gfx_scale_of(old), ow = old->width * os, oh = old->height * os;
    u16 *p = cz_calloc((size_t)st * h * s, 2);
    if (!p)
        cz_panic("no memory for the window");
    for (int y = 0; old->fb && y < h * s && y * os / s < oh; y++)
        for (int x = 0; x < st && x * os / s < ow; x++)
            p[y * st + x] = old->fb[(y * os / s) * ow + x * os / s];
    return p;
}

static void window_update(void)
{
    us_gfx_t g;
    if (US(gfx_info, &g) < 0)
        return;
    cz_gfx_ctx_t *c = cz_gfx_ctx_default();
    int s = CZ_CLAMP(g.scale, 1, 16);
    cz_rect_t all = cz_rect_xywh(0, 0, g.w, g.h);
    bool size = c->screen.width != g.w || c->screen.height != g.h;
    if (shadow.screen.fb && (size || !g.shadow)) {
        cz_free(shadow.screen.fb);
        shadow.screen.fb = NULL;
    }
    if (!c->screen.fb || c->screen.scale != s || size) {
        u16 *old = c->screen.fb, *p = surface(&c->screen, g.w, g.h, s);
        bool own = !c->tgt || c->tgt == &c->screen;
        cz_gfx_surface_init_scaled(&c->screen, p, g.w, g.h, s);
        if (own)
            c->tgt = &c->screen;
        cz_free(old);
        c->screen.dirty = all;
    }
    if (g.shadow && !shadow.screen.fb) {
        cz_gfx_ctx_init(&shadow, surface(&c->screen, g.w, g.h, 1), g.w, g.h, 1, NULL, NULL);
        shadow.screen.dirty = all;
    }
    c->shadow = g.shadow ? &shadow : NULL;
    if (memcmp(&g.limit, &c->limit, sizeof(g.limit))) {
        c->limit = g.limit;
        c->screen.clip = g.limit;
    }
}

void cz__u_window_changed(void)
{
    US(ui_theme, &theme);
    window_update();
}
void cz__u_gfx_init(void) { cz__u_window_changed(); }

void cz__u_present(cz_gfx_ctx_t *c)
{
    for (int i = 0; i < 2; i++) {
        us_present_t p = { .fb = (u64)c->screen.fb, .w = c->screen.width, .h = c->screen.height,
                           .scale = c->screen.scale, .dirty = c->screen.dirty };
        if (c->shadow) {
            p.sfb = (u64)c->shadow->screen.fb;
            p.sdirty = c->shadow->screen.dirty;
        }
        if (cz_rect_empty(&p.dirty) && cz_rect_empty(&p.sdirty))
            return;
        if (US(gfx_present, &p) != -CZ_EAGAIN)
            break;
        window_update();               /* it moved to another screen; a REDRAW event is on its way */
    }
    c->screen.dirty = cz_rect_xywh(0, 0, 0, 0);
    if (c->shadow)
        c->shadow->screen.dirty = cz_rect_xywh(0, 0, 0, 0);
}

/* a dialog is drawn over what the app shows: show what it drew */
static void before_dialog(void) { cz__u_present(cz_gfx_ctx_default()); }

/* ------------------------------------------------------------------ fonts -- */
struct cz_vfont { int state; };        /* 0 not asked, 1 there, -1 missing */
static cz_vfont_t faces[CZ_VFONT_ROLES];
#define ROLE(f) ((int)((f) - faces))

cz_vfont_t *cz_vfont_get(int role)
{
    if (role < 0 || role >= CZ_VFONT_ROLES)
        return NULL;
    cz_vfont_t *f = &faces[role];
    if (!f->state)
        f->state = US(vfont_metrics, role, 16, 0) < 0 ? -1 : 1;
    return f->state > 0 ? f : NULL;
}

void cz_vfont_metrics(cz_vfont_t *f, int px, int *ascent, int *descent, int *line_h)
{
    int m[3] = { 0 };
    US(vfont_metrics, ROLE(f), px, m);
    *ascent = m[0];
    *descent = m[1];
    *line_h = m[2];
}

static struct { u32 cp; i16 px; i8 role; bool ok; us_glyph_t g; u8 *alpha; } cache[512];

bool cz_vfont_glyph(cz_vfont_t *f, u32 cp, int px, cz_vglyph_t *g)
{
    int role = ROLE(f);
    u32 k = (cp * 31 + (u32)px * 7 + (u32)role) % CZ_ARRAY_SIZE(cache);
    __typeof__(cache[0]) *e = &cache[k];
    if (!e->px || e->cp != cp || e->px != px || e->role != role) {
        cz_free(e->alpha);
        memset(e, 0, sizeof(*e));
        size_t room = (size_t)CZ_CLAMP(px, 1, 512) * 2 * CZ_CLAMP(px, 1, 512) * 2;
        u8 *a = cz_malloc(room);
        i64 r = a ? US(vfont_glyph, role, cp, px, &e->g, a, room) : -CZ_ENOMEM;
        if (r < 0) {
            cz_free(a);
            memset(g, 0, sizeof(*g));
            return false;
        }
        e->cp = cp;
        e->px = (i16)px;
        e->role = (i8)role;
        e->ok = r > 0;
        size_t n = (size_t)e->g.w * e->g.h;
        e->alpha = n ? cz_realloc(a, n) : NULL;
        if (!n)
            cz_free(a);
    }
    *g = (cz_vglyph_t){ e->alpha, e->g.w, e->g.h, e->g.left, e->g.top, e->g.adv64, e->g.index };
    return e->ok;
}

i32 cz_vfont_advance64(cz_vfont_t *f, u32 cp, int px)
{
    cz_vglyph_t g;
    return cz_vfont_glyph(f, cp, px, &g) ? g.adv64 : 0;
}
bool cz_vfont_has(cz_vfont_t *f, u32 cp)
{
    cz_vglyph_t g;
    return cz_vfont_glyph(f, cp, 16, &g);
}

/* --------------------------------------------------------------------- ui -- */
/* text for the kernel, cut to its limit at a character boundary */
static const char *cut(const char *s, char *b, size_t n)
{
    if (!s)
        return "";
    if (strlen(s) < n)
        return s;
    strlcpy(b, s, n);
    size_t i = n - 1;
    while (i && ((u8)s[i] & 0xC0) == 0x80)
        i--;
    b[i] = 0;
    return b;
}
#define CUT(s, n) cut((s), (char[n]){ 0 }, (n))

int cz_ui_get_event(cz_ui_event_t *ev, int timeout_ms)
{
    i64 r = US(ui_event, ev, timeout_ms);
    if (r == CZ_UI_EV_REDRAW)
        cz__u_window_changed();
    return r < 0 ? CZ_UI_EV_NONE : (int)r;
}
void cz_ui_set_tick(int ms) { US(ui_op, UI_OP_TICK, ms); }
bool cz_ui_should_quit(void) { return US(ui_op, UI_OP_SHOULD_QUIT) > 0; }
bool cz_ui_set_text_input(bool on) { return US(ui_op, UI_OP_TEXT_INPUT, on) > 0; }
bool cz_ui_set_pointer(bool on) { return US(ui_op, UI_OP_POINTER, on) > 0; }
bool cz_ui_nav_keys_active(void) { return US(ui_op, UI_OP_NAV_KEYS) > 0; }
bool cz_ui_running(void) { return US(ui_op, UI_OP_RUNNING) > 0; }
void cz_ui_home(void) { US(ui_op, UI_OP_HOME); }
void cz_ui_request_redraw(void) { US(ui_op, UI_OP_REDRAW); }
void cz_ui_statusbar_draw(void) { US(ui_op, UI_OP_STATUSBAR); }
bool cz_display_is_on(void) { return US(ui_op, UI_OP_DISPLAY_ON) > 0; }
int  cz_ui_app_y(void) { return cz_gfx_ctx_default()->limit.y0; }
void cz_ui_set_fullscreen(bool on)
{
    US(ui_op, UI_OP_FULLSCREEN, on);
    window_update();
}

bool cz_ui_set_reflow(bool on)
{
    bool was = US(ui_op, UI_OP_REFLOW, on) > 0;
    window_update();
    return was;
}
void cz_ui_set_lcd_view(int x, int y) { US(ui_op, UI_OP_LCD_VIEW, x, y); }
bool cz_ui_set_window_full(bool on)
{
    bool was = US(ui_op, UI_OP_WINDOW_FULL, on) > 0;
    window_update();
    return was;
}

void cz_ui_set_title(const char *s) { US(ui_text, UI_TEXT_TITLE, CUT(s, 128)); }
void cz_ui_toast(const char *s, int ms) { US(ui_text, UI_TEXT_TOAST, CUT(s, 128), 0, ms); }
void cz_ui_notify(const char *t, const char *m) { US(ui_text, UI_TEXT_NOTIFY, CUT(t, 128), CUT(m, 256)); }
void cz_ui_osd(const char *l, int pct, int ms) { US(ui_text, UI_TEXT_OSD, CUT(l, 128), 0, pct, ms > 0 ? ms : 0); }
void cz_ui_progress(const char *t, const char *m, int pct)
{
    before_dialog();
    US(ui_text, UI_TEXT_PROGRESS, CUT(t, 128), CUT(m, 256), pct);
}
void cz_ui_progress_done(void) { US(ui_op, UI_OP_PROGRESS_DONE); }

int cz_ui_menu_ex(const char *title, const char *const *items, const char *const *values, int count, int initial)
{
    if (count <= 0)
        return -1;
    size_t len = 0;
    for (int i = 0; i < count; i++)
        len += strlen(items[i] ? items[i] : "") + (values && values[i] ? strlen(values[i]) : 1) + 2;
    char *b = cz_malloc(len), *p = b;
    if (!b)
        return -1;
    for (int i = 0; i < count; i++) {
        p = stpcpy(p, items[i] ? items[i] : "") + 1;
        p = stpcpy(p, values && values[i] ? values[i] : "\1") + 1;
    }
    before_dialog();
    i64 r = US(ui_menu, CUT(title, 128), b, p - b, count, initial);
    cz_free(b);
    return r < 0 ? -1 : (int)r;
}
int cz_ui_menu(const char *title, const char *const *items, int count, int initial)
{
    return cz_ui_menu_ex(title, items, NULL, count, initial);
}
int cz_ui_input(const char *title, const char *prompt, char *buf, size_t n, bool password)
{
    before_dialog();
    i64 r = US(ui_input, CUT(title, 128), CUT(prompt, 256), buf, n, password);
    return r < 0 ? -1 : (int)r;
}
int cz_ui_input_kana(const char *title, const char *prompt, char *buf, size_t n)
{
    before_dialog();
    i64 r = US(ui_input, CUT(title, 128), CUT(prompt, 256), buf, n, false, true);
    return r < 0 ? -1 : (int)r;
}
static i64 dialog(int kind, const char *title, const char *msg)
{
    before_dialog();
    return US(ui_dialog, kind, CUT(title, 128), CUT(msg, 4096));
}
bool cz_ui_confirm(const char *t, const char *m) { return dialog(UI_DLG_CONFIRM, t, m) > 0; }
bool cz_ui_confirm_no(const char *t, const char *m) { return dialog(UI_DLG_CONFIRM_NO, t, m) > 0; }
void cz_ui_message(const char *t, const char *m) { dialog(UI_DLG_MESSAGE, t, m); }

const cz_theme_t *cz_theme(void) { return &theme.t; }
int cz_theme_current(void) { return theme.current; }
int cz_theme_accent_count(void) { return CZ_MAX(theme.naccents, 1); }
cz_color_t cz_theme_accent(int i) { return i >= 0 && i < theme.naccents ? theme.accent[i] : theme.t.accent; }
const char *cz_theme_accent_name(int i) { return i >= 0 && i < theme.naccents ? theme.name[i] : ""; }

/* ------------------------------------------------------------------ power -- */
int  cz_pm_state(void) { return (int)US(pm_op, PM_OP_STATE); }
void cz_pm_hold(int what) { US(pm_op, PM_OP_HOLD, what); }
void cz_pm_release(int what) { US(pm_op, PM_OP_RELEASE, what); }
int  cz_pm_cpu_mhz(void) { return (int)US(pm_op, PM_OP_MHZ); }
void cz_pm_request_boost(int ms) { US(pm_op, PM_OP_BOOST, ms > 0 ? ms : 0); }
int  cz_battery_get(cz_battery_t *b) { return (int)US(battery, b); }
/* drivers the shared code asks when they are there (apps/about/ak_sys.c); not exported */
int  cz_mbox_get_clock_rate(u32 id, u32 *hz) { return -CZ_ENODEV; }
int  cz_mbox_get_temperature(u32 *mc) { return -CZ_ENODEV; }
