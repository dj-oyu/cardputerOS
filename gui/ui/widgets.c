/* Modal widgets, called from app threads: menu, line input, confirm,
 * message, progress.  Each saves the app area, dims it, draws a rounded
 * panel and restores the app's pixels when it closes, so the app does not
 * have to redraw.  A REDRAW received meanwhile is forwarded to the app.
 *
 * Mouse: while a modal is open the app gets pointer events (a modal turns
 * them on).  Everywhere the right button (or "back") cancels and the wheel
 * acts as UP / DOWN; the menu selects the row under a click and picks it
 * on release, a click outside its panel cancels; dialogs press the button
 * under a click. */
#include "ui_priv.h"
#include <cz/ime_skk.h>
#include <cz/gfx.h>
#include <cz/mem.h>
#include <string.h>
#include <stdio.h>

#define F        (&cz_font_8x16)
#define ROW_H    18
#define BTN_H    20
#define DIM_A    175     /* background dimming (alpha of black) */

/* ---- background save / restore -------------------------------------------- */
typedef struct {
    cz_gfx_state_t gs;
    cz_rect_t area;
    cz_gfx_pixels_t *pix;     /* the app's pixels at full resolution */
    bool redraw_seen;
    bool ptr_was;             /* the app's cz_ui_set_pointer() before the modal */
    bool want_ptr;            /* modal_key() returns clicks (2) instead of mapping them */
    cz_ui_pointer_t ptr;      /* the pointer event when modal_key() returned 2 */
} modal_t;

/* The app area, also after its window was resized; the LCD mirror of a larger
 * window shows its middle, where the dialogs are. */
static void modal_area(modal_t *m)
{
    m->area = ui_app_rect();
    cz_gfx_set_clip(&m->area);
    cz_ui_set_lcd_view((m->area.x1 - CZ_LCD_WIDTH) / 2, (m->area.y1 - CZ_LCD_HEIGHT) / 2);
}

static void modal_begin(modal_t *m)
{
    memset(m, 0, sizeof(*m));
    m->ptr_was = cz_ui_set_pointer(true);
    cz_gfx_save(&m->gs);
    cz_gfx_set_target(NULL);
    modal_area(m);
    m->pix = cz_gfx_pixels_save(&m->area);
}

/* repaint the saved app content, dimmed */
static void modal_backdrop(modal_t *m)
{
    int w = m->area.x1 - m->area.x0, h = m->area.y1 - m->area.y0;
    if (!cz_gfx_pixels_restore(m->pix)) {
        /* nothing saved, or the surface changed under us (moved to another
         * screen): plain background now, the app repaints at the end */
        cz_gfx_fill_rect(m->area.x0, m->area.y0, w, h, cz_theme()->bg);
        m->redraw_seen = true;
    }
    cz_gfx_fill_rect_alpha(m->area.x0, m->area.y0, w, h, CZ_BLACK, DIM_A);
}

static void modal_end(modal_t *m)
{
    int w = m->area.x1 - m->area.x0, h = m->area.y1 - m->area.y0;
    cz_gfx_set_target(NULL);
    cz_gfx_set_clip(&m->area);
    if (!cz_gfx_pixels_restore(m->pix)) {
        cz_gfx_fill_rect(m->area.x0, m->area.y0, w, h, cz_theme()->bg);
        m->redraw_seen = true;          /* app must repaint */
    }
    cz_gfx_pixels_free(m->pix);
    m->pix = NULL;
    cz_gfx_restore(&m->gs);
    cz_gfx_present();
    cz_ui_set_pointer(m->ptr_was);
    if (m->redraw_seen)
        ui_repost_redraw();
}

/* Next key press (not release, not a bare modifier).  Returns 1 key,
 * 0 = redraw needed, -1 = quit requested, 2 = a mouse button or wheel
 * event in m->ptr (only with m->want_ptr; otherwise the right button turns
 * into Esc and the wheel into UP / DOWN). */
static int modal_key(modal_t *m, cz_key_event_t *k)
{
    for (;;) {
        cz_ui_event_t ev;
        int t = cz_ui_get_event(&ev, -1);
        if (t == CZ_UI_EV_QUIT)
            return -1;
        if (t == CZ_UI_EV_REDRAW) {
            m->redraw_seen = true;
            modal_area(m);
            return 0;
        }
        if (t == CZ_UI_EV_POINTER) {
            const cz_ui_pointer_t *p = &ev.ptr;
            memset(k, 0, sizeof(*k));
            k->action = CZ_KEY_PRESSED;
            if (p->pressed == CZ_PTR_RIGHT || p->pressed == CZ_PTR_BACK) {
                k->code = CZ_KEY_ESC;
                return 1;
            }
            if (m->want_ptr && (p->pressed || p->released || p->wheel)) {
                m->ptr = *p;
                return 2;
            }
            if (p->wheel) {
                k->code = p->wheel > 0 ? CZ_KEY_UP : CZ_KEY_DOWN;
                return 1;
            }
            continue;
        }
        if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED && !cz_key_is_modifier(ev.key.code)) {
            *k = ev.key;
            return 1;
        }
    }
}

static bool is_back(const cz_key_event_t *k)
{
    return k->code == CZ_KEY_ESC || k->code == CZ_KEY_BACKSPACE;
}

static bool is_ok(const cz_key_event_t *k)
{
    return k->code == CZ_KEY_ENTER || k->code == CZ_KEY_SPACE;
}

/* ---- drawing helpers ----------------------------------------------------------- */
static cz_rect_t centered(int w, int h)
{
    cz_rect_t a = ui_app_rect();
    int aw = a.x1 - a.x0, ah = a.y1 - a.y0;
    w = CZ_MIN(w, aw - 8);
    h = CZ_MIN(h, ah - 6);
    return cz_rect_xywh(a.x0 + (aw - w) / 2, a.y0 + (ah - h) / 2, w, h);
}

static int title_h(const char *title) { return title && title[0] ? 26 : 6; }

void ui_draw_panel(const cz_rect_t *r, const char *title)
{
    const cz_theme_t *t = cz_theme();
    int w = r->x1 - r->x0, h = r->y1 - r->y0;
    cz_gfx_round_rect(r->x0, r->y0, w, h, 7, t->border, true);
    cz_gfx_round_rect(r->x0 + 1, r->y0 + 1, w - 2, h - 2, 6, t->panel, true);
    if (title && title[0]) {
        cz_gfx_text_fit(r->x0 + 10, r->y0 + 5, title, w - 20, F, t->accent, t->accent);
        cz_gfx_hline(r->x0 + 8, r->y0 + 24, w - 16, t->border);
    }
}

static void draw_button(int x, int y, int w, const char *label, bool focus)
{
    const cz_theme_t *t = cz_theme();
    cz_gfx_fill_rect(x, y, w, BTN_H, t->panel);      /* anti-aliased corners blend with it */
    if (focus) {
        cz_gfx_round_rect(x, y, w, BTN_H, 5, t->sel_bg, true);
    } else {
        cz_gfx_round_rect(x, y, w, BTN_H, 5, t->panel, true);
        cz_gfx_round_rect(x, y, w, BTN_H, 5, t->border, false);
    }
    int tw = cz_gfx_text_width(label, F);
    cz_color_t c = focus ? t->sel_fg : t->fg;
    cz_gfx_text(x + (w - tw) / 2, y + 2, label, F, c, c);
}

/* ======================================================================
 * menu
 * ====================================================================== */
typedef struct {
    const char *title;
    const char *const *items;
    const char *const *values;
    int count, sel, top, vis;
    cz_rect_t r;
    int list_y, text_w;
    bool sb;
} menu_t;

static void menu_row(menu_t *mn, int i)
{
    const cz_theme_t *t = cz_theme();
    int row = i - mn->top;
    if (row < 0 || row >= mn->vis)
        return;
    int x = mn->r.x0 + 4, y = mn->list_y + row * ROW_H;
    int w = (mn->r.x1 - mn->r.x0) - 8 - (mn->sb ? 7 : 0);
    bool s = i == mn->sel;
    cz_gfx_fill_rect(x, y, w, ROW_H, t->panel);
    if (s)
        cz_gfx_round_rect(x, y, w, ROW_H, 4, t->sel_bg, true);
    cz_color_t fg = s ? t->sel_fg : t->fg;
    const char *v = mn->values ? mn->values[i] : NULL;
    int vw = v && v[0] ? cz_gfx_text_width(v, F) + 10 : 0;
    const char *label = mn->items[i] ? mn->items[i] : "";
    cz_gfx_text_fit(x + 8, y + 1, label, w - 16 - vw, F, fg, fg);
    if (vw) {
        cz_color_t vc = s ? t->sel_fg : t->dim;
        cz_gfx_text_fit(x + w - 8 - (vw - 10), y + 1, v, vw - 10, F, vc, vc);
    }
}

static void menu_scrollbar(menu_t *mn)
{
    if (!mn->sb)
        return;
    const cz_theme_t *t = cz_theme();
    int x = mn->r.x1 - 9, y = mn->list_y + 2, h = mn->vis * ROW_H - 4;
    cz_gfx_fill_rect(x - 1, y - 2, 5, h + 4, t->panel);
    cz_gfx_round_rect(x, y, 3, h, 1, cz_color_blend(t->border, t->panel, 160), true);
    int th = CZ_MAX(h * mn->vis / mn->count, 8);
    int ty = y + (h - th) * mn->top / CZ_MAX(mn->count - mn->vis, 1);
    cz_gfx_round_rect(x, ty, 3, th, 1, t->accent, true);
}

static void menu_draw_all(modal_t *m, menu_t *mn)
{
    modal_backdrop(m);
    ui_draw_panel(&mn->r, mn->title);
    for (int i = mn->top; i < mn->top + mn->vis && i < mn->count; i++)
        menu_row(mn, i);
    menu_scrollbar(mn);
    if (mn->count == 0) {
        const cz_theme_t *t = cz_theme();
        cz_gfx_state_t st;
        cz_gfx_save(&st);
        cz_gfx_set_clip(&mn->r);
        cz_gfx_text_center(mn->list_y + 1, "(empty)", F, t->dim, t->dim);
        cz_gfx_restore(&st);
    }
}

static int first_cp_lower(const char *s)
{
    u32 c = s ? cz_utf8_next(&s) : 0;
    if (c >= 'A' && c <= 'Z')
        c += 32;
    return (int)c;
}

int cz_ui_menu_ex(const char *title, const char *const *items, const char *const *values, int count, int initial)
{
    if (!ui_modal_ok())
        return -1;
    modal_t m;
    menu_t mn;
    memset(&mn, 0, sizeof(mn));
    mn.title = title;
    mn.items = items;
    mn.values = values;
    mn.count = count < 0 ? 0 : count;
    mn.sel = CZ_CLAMP(initial, 0, CZ_MAX(mn.count - 1, 0));

    cz_rect_t a = ui_app_rect();
    int aw = a.x1 - a.x0, ah = a.y1 - a.y0;
    int th = title_h(title);
    int maxv = (ah - 6 - th - 6) / ROW_H;
    mn.vis = CZ_MAX(CZ_MIN(mn.count, maxv), 1);
    mn.sb = mn.count > mn.vis;
    int wmax = title ? cz_gfx_text_width(title, F) + 24 : 0;
    for (int i = 0; i < mn.count; i++) {
        int w = cz_gfx_text_width(items[i] ? items[i] : "", F) + 28;
        if (values && values[i] && values[i][0])
            w += cz_gfx_text_width(values[i], F) + 10;
        wmax = CZ_MAX(wmax, w);
    }
    int w = CZ_CLAMP(wmax + (mn.sb ? 7 : 0), 180, aw - 8);
    mn.r = centered(w, th + mn.vis * ROW_H + 6);
    mn.list_y = mn.r.y0 + th;
    mn.top = CZ_CLAMP(mn.sel - mn.vis / 2, 0, CZ_MAX(mn.count - mn.vis, 0));

    modal_begin(&m);
    m.want_ptr = true;
    menu_draw_all(&m, &mn);
    cz_gfx_present();
    int result = -1, down_row = -1;
    for (;;) {
        cz_key_event_t k;
        int r = modal_key(&m, &k);
        if (r < 0)
            break;
        if (r == 0) {
            menu_draw_all(&m, &mn);
            cz_gfx_present();
            continue;
        }
        if (r == 2) {
            const cz_ui_pointer_t *p = &m.ptr;
            if (p->wheel) {
                k.code = p->wheel > 0 ? CZ_KEY_UP : CZ_KEY_DOWN;   /* one row per event */
            } else {
                int row = -1;
                if (p->x >= mn.r.x0 && p->x < mn.r.x1 && p->y >= mn.list_y && p->y < mn.list_y + mn.vis * ROW_H)
                    row = mn.top + (p->y - mn.list_y) / ROW_H;
                if (row >= mn.count)
                    row = -1;
                if (p->pressed == CZ_PTR_LEFT) {
                    bool inside = p->x >= mn.r.x0 && p->x < mn.r.x1 && p->y >= mn.r.y0 && p->y < mn.r.y1;
                    if (!inside)
                        break;                          /* a click outside cancels */
                    down_row = row;
                    if (row >= 0 && row != mn.sel) {
                        int old = mn.sel;
                        mn.sel = row;
                        menu_row(&mn, old);
                        menu_row(&mn, mn.sel);
                        cz_gfx_present();
                    }
                } else if (p->released == CZ_PTR_LEFT && row >= 0 && row == down_row) {
                    result = row;
                    break;
                }
                continue;
            }
        }
        if (is_back(&k))
            break;
        if (mn.count == 0)
            continue;
        if (is_ok(&k)) {
            result = mn.sel;
            break;
        }
        int old = mn.sel, oldtop = mn.top;
        switch (k.code) {
        case CZ_KEY_UP: mn.sel = mn.sel > 0 ? mn.sel - 1 : mn.count - 1; break;
        case CZ_KEY_DOWN: case CZ_KEY_TAB: mn.sel = mn.sel < mn.count - 1 ? mn.sel + 1 : 0; break;
        case CZ_KEY_PAGEUP: case CZ_KEY_LEFT: mn.sel = CZ_MAX(mn.sel - mn.vis, 0); break;
        case CZ_KEY_PAGEDOWN: case CZ_KEY_RIGHT: mn.sel = CZ_MIN(mn.sel + mn.vis, mn.count - 1); break;
        case CZ_KEY_END: mn.sel = mn.count - 1; break;
        default:
            if (k.ch > ' ' && k.ch < 0x7F && !(k.mods & (CZ_MOD_CTRL | CZ_MOD_ALT))) {
                int c = (int)k.ch;
                if (c >= 'A' && c <= 'Z')
                    c += 32;
                for (int n = 1; n <= mn.count; n++) {
                    int i = (mn.sel + n) % mn.count;
                    if (first_cp_lower(items[i]) == c) {
                        mn.sel = i;
                        break;
                    }
                }
            }
            break;
        }
        if (mn.sel < mn.top)
            mn.top = mn.sel;
        else if (mn.sel >= mn.top + mn.vis)
            mn.top = mn.sel - mn.vis + 1;
        if (mn.top != oldtop) {
            for (int i = mn.top; i < mn.top + mn.vis && i < mn.count; i++)
                menu_row(&mn, i);
            menu_scrollbar(&mn);
        } else if (mn.sel != old) {
            menu_row(&mn, old);
            menu_row(&mn, mn.sel);
        }
        cz_gfx_present();
    }
    modal_end(&m);
    return result;
}

int cz_ui_menu(const char *title, const char *const *items, int count, int initial)
{
    return cz_ui_menu_ex(title, items, NULL, count, initial);
}

/* ======================================================================
 * message / confirm
 * ====================================================================== */
static int dialog_layout(const char *title, const char *msg, cz_rect_t *r, cz_rect_t *text)
{
    cz_rect_t a = ui_app_rect();
    int aw = a.x1 - a.x0;
    int w = CZ_MIN(aw - 16, 296);
    int tw = cz_gfx_text_width(msg ? msg : "", F) + 28;
    if (!strchr(msg ? msg : "", '\n'))
        w = CZ_CLAMP(CZ_MAX(tw, title ? cz_gfx_text_width(title, F) + 28 : 0), 200, w);
    cz_rect_t probe = cz_rect_xywh(0, 0, w - 24, 1000);
    int lines = cz_gfx_text_box(&probe, msg ? msg : "", F, 0, 0, CZ_ALIGN_CENTER, 16, false);
    lines = CZ_MAX(lines, 1);
    int th = title_h(title);
    int h = th + 4 + lines * 16 + 8 + BTN_H + 8;
    *r = centered(w, h);
    int maxlines = ((r->y1 - r->y0) - th - 4 - 8 - BTN_H - 8) / 16;
    *text = cz_rect_xywh(r->x0 + 12, r->y0 + th + 4, w - 24, CZ_MAX(maxlines, 1) * 16);
    return lines;
}

static void draw_dialog(modal_t *m, const char *title, const char *msg, const char *const *btns,
                        int nb, int focus, cz_rect_t *r, cz_rect_t *text)
{
    const cz_theme_t *t = cz_theme();
    modal_backdrop(m);
    ui_draw_panel(r, title);
    cz_gfx_text_box(text, msg ? msg : "", F, t->fg, t->fg, CZ_ALIGN_CENTER, 16, true);
    int bw = 72, gap = 12;
    int total = nb * bw + (nb - 1) * gap;
    int x = r->x0 + ((r->x1 - r->x0) - total) / 2, y = r->y1 - 8 - BTN_H;
    for (int i = 0; i < nb; i++)
        draw_button(x + i * (bw + gap), y, bw, btns[i], i == focus);
}

/* the button of draw_dialog() at (x, y), or -1 */
static int dialog_button_at(const cz_rect_t *r, int nb, int x, int y)
{
    int bw = 72, gap = 12;
    int total = nb * bw + (nb - 1) * gap;
    int x0 = r->x0 + ((r->x1 - r->x0) - total) / 2, y0 = r->y1 - 8 - BTN_H;
    if (y < y0 || y >= y0 + BTN_H || x < x0)
        return -1;
    int i = (x - x0) / (bw + gap);
    return i < nb && x - x0 - i * (bw + gap) < bw ? i : -1;
}

void cz_ui_message(const char *title, const char *msg)
{
    static const char *const ok[] = { "OK" };
    if (!ui_modal_ok())
        return;
    modal_t m;
    cz_rect_t r, text;
    dialog_layout(title, msg, &r, &text);
    modal_begin(&m);
    m.want_ptr = true;
    draw_dialog(&m, title, msg, ok, 1, 0, &r, &text);
    cz_gfx_present();
    for (;;) {
        cz_key_event_t k;
        int rc = modal_key(&m, &k);
        if (rc < 0 || rc == 1)
            break;
        if (rc == 2) {                          /* a click on OK closes it */
            if (m.ptr.released == CZ_PTR_LEFT && dialog_button_at(&r, 1, m.ptr.x, m.ptr.y) == 0)
                break;
            continue;
        }
        dialog_layout(title, msg, &r, &text);   /* the window may have another size */
        draw_dialog(&m, title, msg, ok, 1, 0, &r, &text);
        cz_gfx_present();
    }
    modal_end(&m);
}

static bool ask(const char *title, const char *msg, int focus)
{
    static const char *const yn[] = { "No", "Yes" };
    if (!ui_modal_ok())
        return false;
    modal_t m;
    cz_rect_t r, text;
    dialog_layout(title, msg, &r, &text);
    int down = -1;
    bool result = false;
    modal_begin(&m);
    m.want_ptr = true;
    draw_dialog(&m, title, msg, yn, 2, focus, &r, &text);
    cz_gfx_present();
    for (;;) {
        cz_key_event_t k;
        int rc = modal_key(&m, &k);
        if (rc < 0)
            break;
        if (rc == 2) {                          /* press a button, act on release over it */
            int b = dialog_button_at(&r, 2, m.ptr.x, m.ptr.y);
            if (m.ptr.pressed == CZ_PTR_LEFT) {
                down = b;
                if (b < 0 || b == focus)
                    continue;
                focus = b;
            } else if (m.ptr.released == CZ_PTR_LEFT) {
                if (b >= 0 && b == down) {
                    result = b == 1;
                    break;
                }
                continue;
            } else {
                continue;
            }
        }
        if (rc == 1) {
            if (is_back(&k) || k.ch == 'n' || k.ch == 'N')
                break;
            if (k.ch == 'y' || k.ch == 'Y') {
                result = true;
                break;
            }
            if (k.code == CZ_KEY_ENTER || k.code == CZ_KEY_SPACE) {
                result = focus == 1;
                break;
            }
            if (k.code == CZ_KEY_LEFT || k.code == CZ_KEY_RIGHT || k.code == CZ_KEY_TAB ||
                k.code == CZ_KEY_UP || k.code == CZ_KEY_DOWN)
                focus ^= 1;
            else
                continue;
        }
        dialog_layout(title, msg, &r, &text);   /* the window may have another size */
        draw_dialog(&m, title, msg, yn, 2, focus, &r, &text);
        cz_gfx_present();
    }
    modal_end(&m);
    return result;
}

bool cz_ui_confirm(const char *title, const char *msg) { return ask(title, msg, 1); }
bool cz_ui_confirm_no(const char *title, const char *msg) { return ask(title, msg, 0); }

/* ======================================================================
 * line input
 * ====================================================================== */
typedef struct {
    const char *title, *prompt;
    char *buf;
    size_t cap, len, cur;      /* bytes */
    bool password, reveal;
    cz_rect_t r, field;
    int prompt_lines, scroll, caret_x, caret_y;
} input_t;

static const char *mask_str(void) { return cz_font_has(F, 0x2022) ? "\xE2\x80\xA2" : "*"; }

/* pixel offset of byte position pos in the displayed text */
static int input_px(input_t *in, size_t pos)
{
    if (in->password && !in->reveal) {
        int n = 0;
        const char *s = in->buf, *e = in->buf + pos;
        while (s < e && cz_utf8_next(&s))
            n++;
        return n * cz_gfx_text_width(mask_str(), F);
    }
    return cz_gfx_text_width_n(in->buf, pos, F);
}

static void input_draw_field(input_t *in)
{
    const cz_theme_t *t = cz_theme();
    cz_rect_t f = in->field;
    int fw = f.x1 - f.x0, fh = f.y1 - f.y0;
    cz_gfx_fill_rect(f.x0, f.y0, fw, fh, t->panel);   /* redrawn per key: clear the AA corners */
    cz_gfx_round_rect(f.x0, f.y0, fw, fh, 4, t->bg, true);
    cz_gfx_round_rect(f.x0, f.y0, fw, fh, 4, t->accent, false);
    int inner_w = fw - 12;
    int cx = input_px(in, in->cur);
    if (cx - in->scroll > inner_w - 2)
        in->scroll = cx - inner_w + 2;
    if (cx - in->scroll < 0)
        in->scroll = CZ_MAX(cx - inner_w / 3, 0);
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_rect_t clip = cz_rect_xywh(f.x0 + 4, f.y0 + 1, fw - 8, fh - 2);
    cz_gfx_set_clip(&clip);
    int x = f.x0 + 6 - in->scroll, y = f.y0 + (fh - 16) / 2;
    if (in->password && !in->reveal) {
        const char *s = in->buf;
        const char *mk = mask_str();
        while (cz_utf8_next(&s))
            x = cz_gfx_text(x, y, mk, F, t->fg, t->fg);
    } else {
        cz_gfx_text(x, y, in->buf, F, t->fg, t->fg);
    }
    in->caret_x = f.x0 + 6 - in->scroll + cx;
    in->caret_y = y;
    cz_gfx_fill_rect(in->caret_x, y, 2, 16, t->accent);
    cz_gfx_restore(&st);
}

static void input_draw(modal_t *m, input_t *in)
{
    const cz_theme_t *t = cz_theme();
    modal_backdrop(m);
    ui_draw_panel(&in->r, in->title);
    int th = title_h(in->title);
    if (in->prompt_lines) {
        cz_rect_t pr = cz_rect_xywh(in->r.x0 + 12, in->r.y0 + th + 2, (in->r.x1 - in->r.x0) - 24, in->prompt_lines * 16);
        cz_gfx_text_box(&pr, in->prompt, F, t->fg, t->fg, CZ_ALIGN_LEFT, 16, true);
    }
    input_draw_field(in);
    const char *hint = in->password ? "Enter OK \xC2\xB7 Esc cancel \xC2\xB7 Tab show" : "Enter OK \xC2\xB7 Esc cancel";
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_gfx_set_clip(&in->r);
    cz_gfx_text_center(in->r.y1 - 12, hint, &cz_font_6x8, t->dim, t->dim);
    cz_gfx_restore(&st);
}

static void input_insert(input_t *in, const char *s, size_t n)
{
    if (in->len + n + 1 > in->cap)
        return;
    memmove(in->buf + in->cur + n, in->buf + in->cur, in->len - in->cur + 1);
    memcpy(in->buf + in->cur, s, n);
    in->len += n;
    in->cur += n;
}

static void input_delete(input_t *in, size_t from, size_t to)
{
    if (to <= from)
        return;
    memmove(in->buf + from, in->buf + to, in->len - to + 1);
    in->len -= to - from;
    if (in->cur > to)
        in->cur -= to - from;
    else if (in->cur > from)
        in->cur = from;
}

static size_t next_pos(const char *s, size_t pos, size_t len)
{
    if (pos >= len)
        return len;
    const char *p = s + pos;
    cz_utf8_next(&p);
    return (size_t)(p - s);
}

static int input_run(const char *title, const char *prompt, char *buf, size_t buflen, bool password, bool kana)
{
    if (!buf || buflen == 0 || !ui_modal_ok())
        return -1;
    input_t in;
    memset(&in, 0, sizeof(in));
    in.title = title;
    in.prompt = prompt;
    in.buf = buf;
    in.cap = buflen;
    buf[buflen - 1] = 0;
    in.len = in.cur = strlen(buf);
    in.password = password;
    char *orig = cz_malloc(buflen);
    if (orig)
        memcpy(orig, buf, buflen);

    cz_rect_t a = ui_app_rect();
    int w = CZ_MIN((a.x1 - a.x0) - 12, 300);
    int th = title_h(title);
    if (prompt && prompt[0]) {
        cz_rect_t probe = cz_rect_xywh(0, 0, w - 24, 1000);
        in.prompt_lines = CZ_MIN(cz_gfx_text_box(&probe, prompt, F, 0, 0, CZ_ALIGN_LEFT, 16, false), 3);
    }
    int h = th + 2 + in.prompt_lines * 16 + 4 + 24 + 6 + 10 + 6;
    in.r = centered(w, h);
    int fy = in.r.y0 + th + 2 + in.prompt_lines * 16 + 4;
    in.field = cz_rect_xywh(in.r.x0 + 10, fy, w - 20, 24);

    modal_t m;
    modal_begin(&m);
    input_draw(&m, &in);
    cz_gfx_present();
    bool was_text = cz_ui_set_text_input(true);    /* F/Z/X/C type letters here */
#ifdef CZ_IME_SKK
    cz_ime_t *ime = NULL;
    cz_ime_overlay(NULL, NULL);
    if (kana)
        cz_ime_start(&ime);
    cz_ime_cursor(ime, in.caret_x, in.caret_y, 16);
#else
    (void)kana;
#endif
    int result = -1;
    for (;;) {
        cz_key_event_t k;
        int rc = modal_key(&m, &k);
        if (rc < 0)
            break;
        if (rc == 0) {
            input_draw(&m, &in);
            cz_gfx_present();
            continue;
        }
#ifdef CZ_IME_SKK
        if (!password) {
            char commit[CZ_IME_CAP];
            int n = cz_ime_filter(&ime, &k, commit);
            cz_ime_cursor(ime, in.caret_x, in.caret_y, 16);
            if (n == CZ_IME_PREEDIT) continue;
            if (n > 0) {
                if (in.len + (size_t)n >= in.cap) cz_ui_toast("Input full", 900);
                else input_insert(&in, commit, (size_t)n);
                input_draw_field(&in);
                cz_ime_cursor(ime, in.caret_x, in.caret_y, 16);
                cz_gfx_present();
                continue;
            }
        }
#endif
        bool ctrl = (k.mods & CZ_MOD_CTRL) != 0;
        if (ctrl && k.code == CZ_KEY_ENTER) continue;
        if (k.code == CZ_KEY_ESC)
            break;
        if (k.code == CZ_KEY_ENTER) {
            result = (int)in.len;
            break;
        }
        if (k.code == CZ_KEY_BACKSPACE || (ctrl && k.ch == 'h')) {
            input_delete(&in, cz_utf8_prev(in.buf, in.cur), in.cur);
        } else if (k.code == CZ_KEY_DELETE || (ctrl && k.ch == 'd')) {
            input_delete(&in, in.cur, next_pos(in.buf, in.cur, in.len));
        } else if (k.code == CZ_KEY_LEFT || (ctrl && k.ch == 'b')) {
            in.cur = cz_utf8_prev(in.buf, in.cur);
        } else if (k.code == CZ_KEY_RIGHT || (ctrl && k.ch == 'f')) {
            in.cur = next_pos(in.buf, in.cur, in.len);
        } else if (k.code == CZ_KEY_UP || k.code == CZ_KEY_PAGEUP || (ctrl && k.ch == 'a')) {
            in.cur = 0;
        } else if (k.code == CZ_KEY_DOWN || k.code == CZ_KEY_END || k.code == CZ_KEY_PAGEDOWN || (ctrl && k.ch == 'e')) {
            in.cur = in.len;
        } else if (ctrl && k.ch == 'u') {
            input_delete(&in, 0, in.cur);
        } else if (ctrl && k.ch == 'k') {
            input_delete(&in, in.cur, in.len);
        } else if (ctrl && k.ch == 'w') {
            size_t p = in.cur;
            while (p > 0 && in.buf[p - 1] == ' ')
                p--;
            while (p > 0 && in.buf[p - 1] != ' ')
                p = cz_utf8_prev(in.buf, p);
            input_delete(&in, p, in.cur);
        } else if (k.code == CZ_KEY_TAB && password) {
            in.reveal = !in.reveal;
        } else if (!ctrl && !(k.mods & CZ_MOD_ALT) && k.ch >= 0x20 && k.ch != 0x7F) {
            char enc[4];
            int n = cz_utf8_encode(k.ch, enc);
            if (n > 0)
                input_insert(&in, enc, (size_t)n);
        } else {
            continue;
        }
        input_draw_field(&in);
#ifdef CZ_IME_SKK
        cz_ime_cursor(ime, in.caret_x, in.caret_y, 16);
#endif
        cz_gfx_present();
    }
#ifdef CZ_IME_SKK
    cz_ime_close(&ime);
#endif
    cz_ui_set_text_input(was_text);
    if (result < 0 && orig)
        memcpy(buf, orig, buflen);
    cz_free(orig);
    modal_end(&m);
    return result;
}

int cz_ui_input(const char *title, const char *prompt, char *buf, size_t buflen, bool password)
{
    return input_run(title, prompt, buf, buflen, password, false);
}

int cz_ui_input_kana(const char *title, const char *prompt, char *buf, size_t buflen)
{
    return input_run(title, prompt, buf, buflen, false, true);
}

/* ======================================================================
 * progress (non blocking)
 * ====================================================================== */
static struct {
    bool active;
    cz_thread_t *owner;
    u64 last;
    modal_t m;
} prog;

void cz_ui_progress(const char *title, const char *msg, int percent)
{
    const cz_theme_t *t = cz_theme();
    u64 now = cz_time_ms();
    if (!cz_ui_running())
        return;
    if (prog.active && (prog.owner != cz_thread_self() || now - prog.last > 3000)) {
        /* stale session (app repainted itself meanwhile): forget it */
        cz_gfx_pixels_free(prog.m.pix);
        prog.active = false;
    }
    cz_gfx_state_t st;
    bool update = prog.active;
    if (!prog.active) {
        modal_begin(&prog.m);
        st = prog.m.gs;
        modal_backdrop(&prog.m);
        prog.active = true;
        prog.owner = cz_thread_self();
    } else {
        cz_gfx_save(&st);
        cz_gfx_set_target(NULL);
        cz_gfx_set_clip(&prog.m.area);
    }
    prog.last = now;
    int th = title_h(title);
    cz_rect_t r = centered(264, th + 4 + 16 + 8 + 10 + 10);
    if (update && prog.m.pix) {
        /* updates draw over the previous box: put the dimmed backdrop back
         * under it first, or the anti-aliased corners would build up */
        cz_rect_t keep;
        cz_gfx_get_clip(&keep);
        cz_gfx_set_clip(&r);
        modal_backdrop(&prog.m);
        cz_gfx_set_clip(&keep);
    }
    ui_draw_panel(&r, title);
    int w = r.x1 - r.x0;
    cz_gfx_text_fit(r.x0 + 12, r.y0 + th + 2, msg ? msg : "", w - 24, F, t->fg, t->fg);
    int bx = r.x0 + 12, by = r.y1 - 18, bw = w - 24 - (percent >= 0 ? 40 : 0);
    cz_color_t track = cz_color_blend(t->dim, t->panel, 80);
    cz_gfx_round_rect(bx, by, bw, 8, 4, track, true);
    if (percent >= 0) {
        int p = CZ_CLAMP(percent, 0, 100);
        int fw = bw * p / 100;
        if (fw > 0)
            cz_gfx_round_rect(bx, by, CZ_MAX(fw, 8), 8, 4, t->accent, true);
        char pc[8];
        snprintf(pc, sizeof(pc), "%d%%", p);
        cz_gfx_text_right(r.x1 - 12, by - 4, pc, F, t->fg, t->fg);
    } else {
        int seg = bw / 4, span = bw - seg;
        int pos = (int)((now / 12) % (u64)(2 * span));
        if (pos > span)
            pos = 2 * span - pos;
        cz_gfx_round_rect(bx + pos, by, seg, 8, 4, t->accent, true);
    }
    cz_gfx_restore(&st);
    cz_gfx_present();
}

void cz_ui_progress_done(void)
{
    if (!prog.active)
        return;
    prog.active = false;
    if (prog.owner != cz_thread_self()) {
        cz_gfx_pixels_free(prog.m.pix);
        return;
    }
    modal_end(&prog.m);
}
