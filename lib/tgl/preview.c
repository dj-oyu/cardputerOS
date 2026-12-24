/* The full-screen preview of zcode: the running sketch under its metrics.
 * Runs on the app's thread.  Paused, or with the display off, it blocks. */
#include <cz/tgl.h>
#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/shapo.h>
#include <cz/ui.h>
#include <stdio.h>
#include <string.h>

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT
#define PANEL 204               /* left edge of the full metrics */
#define GRAPH 96                /* frames in the graph */

enum { HUD_FULL, HUD_LINE, HUD_OFF, HUD_COUNT };

typedef struct {
    u32  keys;                  /* held, TGL_KEY_* */
    bool back, quit, pause, restart, redraw, step;
    int  hud;
    tgl_run_t *run;
    bool typing;                /* the sketch reads the keyboard */
    char line[52];              /* the newest printf line */
    size_t n;
    bool ended;
    u16  script[GRAPH], gpu[GRAPH];     /* 0.1 ms */
    u32  at;
} state_t;

static u32 key_bit(u32 code)
{
    switch (code) {
    case CZ_KEY_LEFT: return TGL_KEY_LEFT;
    case CZ_KEY_RIGHT: return TGL_KEY_RIGHT;
    case CZ_KEY_UP: return TGL_KEY_UP;
    case CZ_KEY_DOWN: return TGL_KEY_DOWN;
    case CZ_KEY_ENTER: return TGL_KEY_ENTER;
    default: return 0;
    }
}

/* GLUT_KEY_* of a key without a character, 0: none */
static int special(u32 code)
{
    static const struct { u8 code, glut; } keys[] = {
        { CZ_KEY_LEFT, 100 }, { CZ_KEY_UP, 101 }, { CZ_KEY_RIGHT, 102 }, { CZ_KEY_DOWN, 103 }, { CZ_KEY_PAGEUP, 104 },
        { CZ_KEY_PAGEDOWN, 105 }, { CZ_KEY_HOME, 106 }, { CZ_KEY_END, 107 }, { CZ_KEY_INSERT, 108 },
        { CZ_KEY_F11, 11 }, { CZ_KEY_F12, 12 },
    };
    if (code >= CZ_KEY_F1 && code <= CZ_KEY_F10) return (int)(code - CZ_KEY_F1) + 1;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(keys); i++) if (keys[i].code == code) return keys[i].glut;
    return 0;
}

/* A key for glutKeyboardFunc() or glutSpecialFunc().  Esc and Tab stay here. */
static void type(state_t *s, const cz_key_event_t *k)
{
    if (!s->run || k->code == CZ_KEY_ESC || k->code == CZ_KEY_TAB) return;
    const bool down = k->action != CZ_KEY_RELEASED;
    const int glut = special(k->code);
    if (glut) tgl_run_key(s->run, glut, true, down);
    else if (s->typing) {
        const int ch = k->code == CZ_KEY_ENTER ? 13 : k->code == CZ_KEY_BACKSPACE ? 8 : k->code == CZ_KEY_DELETE ? 127 : (int)k->ch;
        if (ch > 0 && ch < 128) tgl_run_key(s->run, ch, false, down);
    }
}

static void event(state_t *s, const cz_ui_event_t *ev)
{
    if (ev->type == CZ_UI_EV_QUIT) s->quit = true;
    if (ev->type == CZ_UI_EV_REDRAW) s->redraw = true;
    if (ev->type != CZ_UI_EV_KEY) return;
    type(s, &ev->key);
    const u32 bit = key_bit(ev->key.code);
    if (ev->key.action == CZ_KEY_RELEASED) { s->keys &= ~bit; return; }
    s->keys |= bit;
    if (ev->key.action != CZ_KEY_PRESSED) return;
    if (s->typing && ev->key.code != CZ_KEY_ESC && ev->key.code != CZ_KEY_TAB) return;
    switch (ev->key.code) {
    case CZ_KEY_ESC: s->back = true; break;
    case CZ_KEY_SPACE: s->pause = !s->pause; s->redraw = true; break;
    case CZ_KEY_R: s->restart = true; break;
    case CZ_KEY_N: s->pause = s->step = true; break;
    case CZ_KEY_TAB: case CZ_KEY_H: s->hud = (s->hud + 1) % HUD_COUNT; s->redraw = true; break;
    default: break;
    }
}

static int poll(void *user)
{
    state_t *s = user;
    cz_ui_event_t ev;
    /* QUIT stays queued until the app returns */
    while (!s->quit && cz_ui_get_event(&ev, 0) != CZ_UI_EV_NONE) event(s, &ev);
    return s->back || s->quit;
}

static void print(void *user, const char *p, size_t n)
{
    state_t *s = user;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '\n') { s->ended = true; continue; }
        if (s->ended) { s->n = 0; s->ended = false; }
        if (s->n + 1 < sizeof(s->line)) s->line[s->n++] = p[i];
        s->line[s->n] = 0;
    }
}

static void put(int x, int y, const char *t, u16 c) { cz_gfx_text(x, y, t, &cz_font_6x8, c, c); }

static void percent(char *buf, size_t n, i32 permille)
{
    if (permille < 0) strlcpy(buf, "--", n);
    else snprintf(buf, n, "%d%%", (int)(permille + 5) / 10);
}

static void meter(int y, const char *name, const char *value, i32 permille, u16 c)
{
    put(210, y, name, CZ_RGB(150, 165, 190));
    put(312 - (int)strlen(value) * 6, y, value, CZ_WHITE);
    if (permille < 0) return;
    cz_gfx_fill_rect(210, y + 9, 102, 2, CZ_RGB(45, 55, 75));
    cz_gfx_fill_rect(210, y + 9, CZ_MIN(permille, 1000) * 102 / 1000, 2, c);
}

static void hud(state_t *s, const tgl_metrics_t *m, int fps)
{
    const u16 green = CZ_RGB(110, 235, 160), blue = CZ_RGB(90, 170, 255), amber = CZ_RGB(255, 190, 90);
    char a[64], q[8];
    if (s->hud == HUD_LINE) {
        cz_shapo_fill_rect(cz_shapo_screen(), 0, 0, W, 11, CZ_BLACK, 170);
        percent(q, sizeof(q), m->gpu ? (i32)m->v3d_permille : -1);
        snprintf(a, sizeof(a), "%u.%u fps  V3D %s  CPU %u%%  %u tri%s", m->fps_x10 / 10, m->fps_x10 % 10, q,
                 (m->cpu_permille + 5) / 10, m->triangles, m->gpu ? "" : "  wireframe");
        put(4, 2, a, green);
        return;
    }
    cz_gfx_fill_rect(PANEL, 0, W - PANEL, H, CZ_RGB(10, 14, 26));
    snprintf(a, sizeof(a), "%u.%u / %d", m->fps_x10 / 10, m->fps_x10 % 10, fps);
    meter(4, "FPS", a, (i32)(m->fps_x10 * 100 / (u32)fps), green);
    percent(a, sizeof(a), m->gpu ? (i32)m->v3d_permille : -1);
    meter(18, "V3D busy", a, m->gpu ? (i32)m->v3d_permille : -1, blue);
    percent(a, sizeof(a), m->qpu_permille);
    meter(32, "QPU load", a, m->qpu_permille, blue);
    percent(a, sizeof(a), (i32)m->cpu_permille);
    meter(46, "CPU", a, (i32)m->cpu_permille, amber);
    const struct { const char *name; u32 us; } times[] = { { "script", m->script_us }, { "bin", m->bin_us }, { "render", m->render_us } };
    for (int i = 0; i < 3; i++) {
        snprintf(a, sizeof(a), "%u.%02u ms", times[i].us / 1000, times[i].us % 1000 / 10);
        meter(61 + i * 10, times[i].name, a, -1, 0);
    }
    snprintf(a, sizeof(a), "%u", m->triangles);
    meter(91, "triangles", a, -1, 0);
    snprintf(a, sizeof(a), "%u", m->draws);
    meter(101, "draws", a, -1, 0);
    if (m->dropped) {
        snprintf(a, sizeof(a), "%u", m->dropped);
        meter(111, "DROPPED", a, -1, 0);
    } else if (m->temp_mc >= 0) {
        snprintf(a, sizeof(a), "%d.%d C", (int)m->temp_mc / 1000, (int)m->temp_mc % 1000 / 100);
        meter(111, "SoC", a, -1, 0);
    } else {
        snprintf(a, sizeof(a), "%u KB", (m->mem_bytes + m->code_bytes) / 1024);
        meter(111, "memory", a, -1, 0);
    }
    /* script (amber) and V3D (blue) time per frame; the top is one frame */
    const u32 full = 10000u / (u32)fps;
    cz_gfx_fill_rect(210, 122, 102, 32, CZ_RGB(24, 30, 46));
    for (u32 i = 0; i < GRAPH; i++) {
        const u32 k = (s->at + i) % GRAPH;
        const int sc = (int)CZ_MIN(s->script[k] * 32u / full, 32u);
        const int g = (int)CZ_MIN(s->gpu[k] * 32u / full, 32u - (u32)sc);
        if (sc) cz_gfx_vline(213 + (int)i, 154 - sc, sc, amber);
        if (g) cz_gfx_vline(213 + (int)i, 154 - sc - g, g, blue);
    }
    put(210, 159, m->gpu ? "Tab view  Esc" : "no V3D: wires", CZ_RGB(150, 165, 190));
}

static void paint(state_t *s, tgl_run_t *r)
{
    tgl_metrics_t m;
    tgl_run_metrics(r, &m);
    cz_gfx_direct_end();
    /* beside the full panel, show the middle of the picture: both edges are cut */
    cz_gfx_blit(s->hud == HUD_FULL ? -(W - PANEL) / 2 : 0, 0, W, H, tgl_run_pixels(r));
    if (s->hud != HUD_OFF) hud(s, &m, tgl_run_fps(r));
    if (s->hud != HUD_OFF && *s->line) {
        cz_shapo_fill_rect(cz_shapo_screen(), 0, H - 11, s->hud == HUD_FULL ? PANEL : W, 11, CZ_BLACK, 170);
        char cut[sizeof(s->line)];
        strlcpy(cut, s->line, s->hud == HUD_FULL ? 34 : sizeof(cut));
        put(4, H - 9, cut, CZ_RGB(255, 220, 150));
    }
    if (s->pause) {
        cz_shapo_fill_rect(cz_shapo_screen(), 4, 14, 190, 12, CZ_BLACK, 190);
        put(8, 16, "PAUSED  Space run  N next frame", CZ_WHITE);
    }
    cz_gfx_present();
}

int tgl_preview(const char *path, const char *src, size_t len, tgl_error_t *err)
{
    state_t *s = cz_calloc(1, sizeof(*s));
    if (!s) { memset(err, 0, sizeof(*err)); strlcpy(err->msg, "out of memory", sizeof(err->msg)); return 1; }
    const tgl_host_t host = { .poll = poll, .print = print, .user = s };
    const bool direct = cz_setting_get_int("tgl.direct", 0) != 0;
    int rc = 0;
    do {
        s->restart = false;
        s->step = s->pause;             /* a paused restart shows frame 1 */
        s->n = 0;
        s->line[0] = 0;
        tgl_run_t *r = tgl_run_open(src, len, W, H, &host, err);
        if (!r) { rc = 1; break; }
        CZ_LOGI("tgl", "running %s", path);
        s->run = r;
        s->typing = tgl_run_wants_keys(r);
        const bool text = cz_ui_set_text_input(s->typing);      /* F Z X C are letters then */
        float t = 0;
        while (!poll(s) && !s->restart) {
            const bool idle = !cz_display_is_on();
            /* without metrics nothing is painted over the picture */
            tgl_run_direct(r, direct && s->hud == HUD_OFF && !s->pause && !idle);
            if ((s->pause && !s->step) || idle || tgl_run_waiting(r)) {
                if (s->redraw && !idle) { s->redraw = false; paint(s, r); }
                cz_ui_event_t ev;
                cz_ui_get_event(&ev, -1);       /* asleep until a key */
                event(s, &ev);
                continue;
            }
            const u64 start = cz_time_us();
            if (tgl_run_frame(r, t, s->keys, err)) { rc = 1; break; }
            s->step = s->redraw = false;
            tgl_metrics_t m;
            tgl_run_metrics(r, &m);
            s->script[s->at] = (u16)CZ_MIN(m.script_us / 100, 65535u);
            s->gpu[s->at] = (u16)CZ_MIN((m.bin_us + m.render_us) / 100, 65535u);
            s->at = (s->at + 1) % GRAPH;
            /* without metrics nothing is painted over it: no copy either */
            if (!tgl_run_direct_active(r) && (s->hud != HUD_OFF || s->pause || !tgl_run_show(r))) paint(s, r);
            const u32 frame = 1000000u / (u32)tgl_run_fps(r);
            const u64 used = cz_time_us() - start;
            /* the sketch's time stands still while it is paused */
            t += (float)CZ_MAX(used, (u64)frame) * 1e-6f;
            const u64 end = start + frame;
            for (u64 now; !s->back && !s->quit && (now = cz_time_us()) + 999 < end;) {
                cz_ui_event_t ev;
                if (cz_ui_get_event(&ev, (int)((end - now) / 1000)) == CZ_UI_EV_NONE) break;
                event(s, &ev);
            }
            if (used >= frame) cz_yield();
        }
        cz_ui_set_text_input(text);
        s->run = NULL;
        tgl_run_close(r);
    } while (!rc && s->restart && !s->back && !s->quit);
    if (rc && (tgl_stopped(err) || tgl_ended(err))) rc = 0;
    if (rc) CZ_LOGI("tgl", "%s:%d:%d: %s", path, err->line, err->col, err->msg);
    if (s->quit) rc = -1;
    cz_free(s);
    return rc;
}
