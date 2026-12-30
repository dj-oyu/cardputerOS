/* appkit device part: drawing helpers, list pages, busy dialogs, modal
 * wrappers.  Used by the launcher, settings, files and about apps.         */
#include "appkit.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

extern const u8 *const ak_icon_masks[];
extern const int ak_icon_mask_count;

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT

static const cz_theme_t *th(void)
{
    static const cz_theme_t fallback = {
        .bg = CZ_RGB(16, 20, 28), .fg = CZ_RGB(230, 232, 236), .accent = CZ_RGB(64, 160, 255),
        .dim = CZ_RGB(130, 138, 150), .sel_bg = CZ_RGB(44, 92, 160), .sel_fg = CZ_RGB(255, 255, 255),
        .bar_bg = CZ_RGB(0, 0, 0), .bar_fg = CZ_RGB(220, 220, 220), .warn = CZ_RGB(255, 96, 64),
    };
    if (AK_HAVE(cz_theme)) {
        const cz_theme_t *t = cz_theme();
        if (t)
            return t;
    }
    return &fallback;
}

/* ================================================================ drawing == */
cz_color_t ak_blend(cz_color_t fg, cz_color_t bg, u8 a)
{
    if (a == 0)
        return bg;
    if (a == 255)
        return fg;
    u32 ia = 255 - a;
    u32 r = (((fg >> 11) & 31) * a + ((bg >> 11) & 31) * ia + 127) / 255;
    u32 g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * ia + 127) / 255;
    u32 b = ((fg & 31) * a + (bg & 31) * ia + 127) / 255;
    return (cz_color_t)((r << 11) | (g << 5) | b);
}

static u16 blend_buf[64 * 64];

void ak_draw_alpha(int x, int y, int w, int h, const u8 *alpha, cz_color_t fg, cz_color_t bg)
{
    if (w <= 0 || h <= 0 || w * h > (int)CZ_ARRAY_SIZE(blend_buf))
        return;
    for (int i = 0; i < w * h; i++)
        blend_buf[i] = ak_blend(fg, bg, alpha[i]);
    cz_gfx_blit(x, y, w, h, blend_buf);
}

void ak_draw_battery(int x, int y, int pct, bool charging, cz_color_t fg, cz_color_t bg)
{
    const cz_theme_t *t = th();
    cz_gfx_round_rect(x, y, 19, 11, 2, fg, false);
    cz_gfx_fill_rect(x + 19, y + 3, 2, 5, fg);
    cz_gfx_fill_rect(x + 1, y + 1, 17, 9, bg);
    if (pct >= 0) {
        int w = (CZ_CLAMP(pct, 0, 100) * 15 + 50) / 100;
        cz_color_t c = charging ? CZ_RGB(80, 200, 120) : pct <= 15 ? t->warn : fg;
        if (w > 0)
            cz_gfx_fill_rect(x + 2, y + 2, w, 7, c);
    }
    if (charging) {
        /* small lightning bolt over the gauge */
        static const u8 bolt[7] = { 0x0C, 0x18, 0x30, 0x7C, 0x18, 0x30, 0x20 };
        for (int r = 0; r < 7; r++)
            for (int c = 0; c < 7; c++)
                if (bolt[r] & (0x40 >> c))
                    cz_gfx_pixel(x + 6 + c, y + 2 + r, bg);
    }
}

void ak_draw_bars(int x, int y, int bars, cz_color_t on, cz_color_t off)
{
    for (int i = 0; i < 4; i++) {
        int h = 3 + i * 8 / 3;
        cz_gfx_fill_rect(x + i * 4, y + 11 - h, 3, h, i < bars ? on : off);
    }
}

/* three boxes on a line: a wired network */
void ak_draw_wired(int x, int y, cz_color_t c)
{
    cz_gfx_fill_rect(x + 5, y, 5, 4, c);
    cz_gfx_fill_rect(x + 7, y + 4, 1, 1, c);
    cz_gfx_fill_rect(x + 2, y + 5, 11, 1, c);
    cz_gfx_fill_rect(x + 2, y + 6, 1, 1, c);
    cz_gfx_fill_rect(x + 12, y + 6, 1, 1, c);
    cz_gfx_fill_rect(x, y + 7, 5, 4, c);
    cz_gfx_fill_rect(x + 10, y + 7, 5, 4, c);
}

void ak_draw_lock(int x, int y, cz_color_t c)
{
    cz_gfx_round_rect(x + 1, y, 6, 6, 2, c, false);
    cz_gfx_rect(x + 2, y + 1, 4, 4, c);
    cz_gfx_fill_rect(x, y + 4, 8, 6, c);
}

void ak_draw_toggle(int x, int y, bool on, cz_color_t bg)
{
    const cz_theme_t *t = th();
    cz_color_t track = on ? t->accent : ak_blend(t->dim, bg, 110);
    cz_gfx_round_rect(x, y, 26, 14, 7, track, true);
    int kx = on ? x + 19 : x + 6;
    cz_gfx_circle(kx, y + 6, 5, on ? CZ_WHITE : ak_blend(CZ_WHITE, track, 200), true);
}

void ak_draw_meter(int x, int y, int w, int h, int pct, cz_color_t fill, cz_color_t track)
{
    int r = h / 2;
    cz_gfx_round_rect(x, y, w, h, r, track, true);
    int fw = (CZ_CLAMP(pct, 0, 100) * w + 50) / 100;
    if (fw > 0)
        cz_gfx_round_rect(x, y, CZ_MAX(fw, h), h, r, fill, true);
}

void ak_draw_tri(int x, int y, int dir, cz_color_t c)
{
    for (int i = 0; i < 5; i++) {
        if (dir > 0 && dir != 2)
            cz_gfx_vline(x + i, y + i, 9 - 2 * i, c);
        else if (dir < 0)
            cz_gfx_vline(x + 4 - i, y + i, 9 - 2 * i, c);
        else
            cz_gfx_hline(x + i, y + i, 9 - 2 * i, c);
    }
}

void ak_draw_check(int x, int y, cz_color_t c)
{
    for (int d = 0; d < 2; d++) {
        cz_gfx_line(x, y + 4 + d, x + 3, y + 7 + d, c);
        cz_gfx_line(x + 3, y + 7 + d, x + 9, y + 1 + d, c);
    }
}

void ak_draw_icon(int x, int y, int icon, cz_color_t c, cz_color_t bg)
{
    if (icon <= 0 || icon >= ak_icon_mask_count)
        return;
    ak_draw_alpha(x, y, 12, 12, ak_icon_masks[icon], c, bg);
}

void ak_draw_icon_scaled(int x, int y, int icon, int scale, cz_color_t c, cz_color_t bg)
{
    if (icon <= 0 || icon >= ak_icon_mask_count || scale < 1)
        return;
    const u8 *m = ak_icon_masks[icon];
    for (int r = 0; r < 12; r++)
        for (int col = 0; col < 12; col++) {
            u8 a = m[r * 12 + col];
            if (a)
                cz_gfx_fill_rect(x + col * scale, y + r * scale, scale, scale, ak_blend(c, bg, a));
        }
}

int ak_text_fit(int x, int y, const char *s, int max_w, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    if (max_w <= 0)
        return x;
    if (cz_gfx_text_width(s, f) <= max_w)
        return cz_gfx_text(x, y, s, f, fg, bg);
    char buf[128];
    int chars = f->width ? max_w / f->width : 0;
    ak_fit(buf, sizeof buf, s, chars);
    /* proportional fonts: shrink until it fits */
    while (chars > 2 && cz_gfx_text_width(buf, f) > max_w)
        ak_fit(buf, sizeof buf, s, --chars);
    return cz_gfx_text(x, y, buf, f, fg, bg);
}

int ak_text_right(int x_right, int y, const char *s, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    int w = cz_gfx_text_width(s, f);
    cz_gfx_text(x_right - w, y, s, f, fg, bg);
    return x_right - w;
}

/* ================================================================= modals == */
bool ak_key_is_back(const cz_key_event_t *k)
{
    return k->code == CZ_KEY_ESC || k->code == CZ_KEY_BACKSPACE;
}

bool ak_key_is_enter(const cz_key_event_t *k)
{
    return k->code == CZ_KEY_ENTER || (k->code == CZ_KEY_SPACE && !(k->mods & (CZ_MOD_FN | CZ_MOD_SYM)));
}

int ak_menu(const char *title, const char *const *items, int count, int initial)
{
    if (AK_HAVE(cz_ui_menu))
        return cz_ui_menu(title, items, count, initial);
    return -1;
}

bool ak_confirm(const char *title, const char *msg)
{
    if (AK_HAVE(cz_ui_confirm))
        return cz_ui_confirm(title, msg);
    return false;     /* never do something destructive without a real confirmation */
}

void ak_message(const char *title, const char *msg)
{
    if (AK_HAVE(cz_ui_message))
        cz_ui_message(title, msg);
    else
        cz_ui_toast(msg, 2000);
}

int ak_input(const char *title, const char *prompt, char *buf, size_t len, bool password)
{
    if (AK_HAVE(cz_ui_input))
        return cz_ui_input(title, prompt, buf, len, password);
    cz_ui_toast("Text input not available", 1500);
    return -1;
}

void ak_toast(const char *msg)
{
    cz_ui_toast(msg, 1800);
}

/* ================================================================== pages == */
void ak_page_clear(ak_page_t *p)
{
    p->nrows = 0;
}

ak_row_t *ak_row_add(ak_page_t *p, int kind, int id, const char *label)
{
    static ak_row_t dummy;
    if (p->nrows >= AK_MAX_ROWS) {
        memset(&dummy, 0, sizeof dummy);
        return &dummy;
    }
    ak_row_t *r = &p->rows[p->nrows++];
    memset(r, 0, sizeof *r);
    r->kind = (u8)kind;
    r->id = id;
    r->bars = -1;
    r->pct = -1;
    if (label)
        snprintf(r->label, sizeof r->label, "%s", label);
    return r;
}

void ak_row_value(ak_row_t *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->value, sizeof r->value, fmt, ap);
    va_end(ap);
}

ak_row_t *ak_page_row(ak_page_t *p, int id)
{
    for (int i = 0; i < p->nrows; i++)
        if (p->rows[i].id == id)
            return &p->rows[i];
    return NULL;
}

void ak_page_select(ak_page_t *p, int id)
{
    for (int i = 0; i < p->nrows; i++)
        if (p->rows[i].id == id && p->rows[i].kind != AK_ROW_HEADER) {
            p->sel = i;
            return;
        }
}

void ak_page_invalidate(ak_page_t *p)
{
    p->need_full = true;
}

static u32 row_hash(const ak_row_t *r, bool sel)
{
    u32 h = 2166136261u ^ (sel ? 0x5A : 0);
    const u8 *b = (const u8 *)r;
    for (size_t i = 0; i < sizeof *r; i++)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

static bool selectable(const ak_row_t *r)
{
    return r->kind != AK_ROW_HEADER;
}

static void fix_selection(ak_page_t *p)
{
    if (p->nrows == 0) {
        p->sel = p->top = 0;
        return;
    }
    if (p->sel >= p->nrows)
        p->sel = p->nrows - 1;
    if (p->sel < 0)
        p->sel = 0;
    if (!selectable(&p->rows[p->sel])) {
        int i;
        for (i = p->sel; i < p->nrows && !selectable(&p->rows[i]); i++)
            ;
        if (i >= p->nrows)
            for (i = p->sel; i > 0 && !selectable(&p->rows[i]); i--)
                ;
        p->sel = i;
    }
    if (p->sel < p->top)
        p->top = p->sel;
    if (p->sel >= p->top + AK_ROWS_VISIBLE)
        p->top = p->sel - AK_ROWS_VISIBLE + 1;
    /* show the section header above the first selectable row */
    if (p->top > 0 && p->top == p->sel && p->rows[p->top - 1].kind == AK_ROW_HEADER)
        p->top--;
    if (p->top > p->nrows - AK_ROWS_VISIBLE)
        p->top = CZ_MAX(0, p->nrows - AK_ROWS_VISIBLE);
}

static void move_sel(ak_page_t *p, int dir, bool wrap)
{
    if (!p->nrows)
        return;
    int i = p->sel;
    for (int n = 0; n < p->nrows; n++) {
        i += dir;
        if (i < 0) {
            if (!wrap)
                return;
            i = p->nrows - 1;
        } else if (i >= p->nrows) {
            if (!wrap)
                return;
            i = 0;
        }
        if (selectable(&p->rows[i])) {
            p->sel = i;
            return;
        }
    }
}

void ak_draw_footer(const char *hint)
{
    const cz_theme_t *t = th();
    const int w = cz_gfx()->width, y = cz_gfx()->height - (H - AK_FOOTER_Y);      /* more than W x H with cz_ui_set_reflow */
    cz_gfx_fill_rect(0, y, w, H - AK_FOOTER_Y, t->bg);
    cz_gfx_hline(0, y, w, ak_blend(t->dim, t->bg, 70));
    if (hint)
        ak_text_fit(6, y + 2, hint, w - 12, &cz_font_6x8, t->dim, t->bg);
}

static void draw_row(ak_page_t *p, int slot, bool has_scroll)
{
    const cz_theme_t *t = th();
    const cz_font_t *f = &cz_font_8x16;
    int y = AK_LIST_Y + slot * AK_ROW_H;
    int idx = p->top + slot;
    int xr = has_scroll ? 309 : 313;           /* right edge of row content */
    cz_gfx_fill_rect(0, y, has_scroll ? 315 : W, AK_ROW_H, t->bg);
    if (idx >= p->nrows)
        return;
    ak_row_t *r = &p->rows[idx];
    bool sel = idx == p->sel;
    cz_color_t bg = t->bg;

    if (r->kind == AK_ROW_HEADER) {
        int ty = y + 6;
        int tx = cz_gfx_text(6, ty, r->label, &cz_font_6x8, t->accent, bg);
        cz_gfx_hline(tx + 6, ty + 4, xr - tx - 6, ak_blend(t->accent, bg, 70));
        return;
    }
    if (sel) {
        bg = t->sel_bg;
        cz_gfx_round_rect(2, y, (has_scroll ? 313 : 316) - 2, AK_ROW_H, 4, bg, true);
    }
    cz_color_t fg = r->disabled ? t->dim : sel ? t->sel_fg : t->fg;
    cz_color_t vfg = sel ? t->sel_fg : t->dim;
    if (sel && r->disabled)
        fg = ak_blend(t->sel_fg, bg, 150);

    int lx = 8;
    if (r->icon) {
        ak_draw_icon(7, y + 3, r->icon, sel ? t->sel_fg : t->accent, bg);
        lx = 24;
    }
    /* right side widgets */
    int vx = xr;                     /* value text right edge */
    switch (r->kind) {
    case AK_ROW_NAV:
        ak_draw_tri(xr - 4, y + 5, 1, vfg);
        vx = xr - 10;
        break;
    case AK_ROW_TOGGLE:
        ak_draw_toggle(xr - 26, y + 2, r->on, bg);
        vx = xr - 32;
        break;
    case AK_ROW_RANGE:
    case AK_ROW_METER: {
        int mw = r->kind == AK_ROW_RANGE ? 56 : 64;
        cz_color_t fill = sel ? t->sel_fg : t->accent;
        if (r->kind == AK_ROW_METER) {
            if (r->meter == AK_METER_CHARGING)
                fill = t->ok;
            else if (r->meter == AK_METER_LEVEL ? r->pct <= 15 : r->pct >= 90)
                fill = t->warn;
        }
        ak_draw_meter(xr - mw, y + 6, mw, 6, r->pct, fill, ak_blend(t->dim, bg, 90));
        vx = xr - mw - 6;
        break;
    }
    case AK_ROW_CHOICE:
        if (sel) {
            ak_draw_tri(xr - 4, y + 5, 1, vfg);
            vx = xr - 9;
        }
        break;
    case AK_ROW_ACTION:
        if (r->on) {
            ak_draw_check(xr - 10, y + 5, sel ? t->sel_fg : t->accent);
            vx = xr - 16;
        }
        break;
    default:
        break;
    }
    if (r->lock) {
        ak_draw_lock(vx - 8, y + 4, vfg);
        vx -= 12;
    }
    if (r->bars >= 0) {
        ak_draw_bars(vx - 15, y + 3, r->bars, sel ? t->sel_fg : t->fg, ak_blend(t->dim, bg, 110));
        vx -= 19;
    }
    /* value text: may use the space the label does not need, label first */
    int lw_nat = cz_gfx_text_width(r->label, f);
    int room = vx - lx - 8;
    int vmax = room - CZ_MIN(lw_nat, 112);
    if (vmax < 24)
        vmax = 24;
    int vstart = vx;
    if (r->value[0]) {
        int vw = cz_gfx_text_width(r->value, f);
        if (vw > vmax)
            vw = vmax;
        vstart = vx - vw;
        ak_text_fit(vstart, y + 1, r->value, vw, f, r->kind == AK_ROW_INFO && !sel ? t->dim : vfg, bg);
        if (r->kind == AK_ROW_CHOICE && sel)
            ak_draw_tri(vstart - 9, y + 5, -1, vfg);
    }
    int lmax = vstart - lx - (r->value[0] ? (r->kind == AK_ROW_CHOICE && sel ? 14 : 8) : 0);
    ak_text_fit(lx, y + 1, r->label, lmax, f, fg, bg);
}

static void draw_scrollbar(ak_page_t *p)
{
    const cz_theme_t *t = th();
    int y0 = AK_LIST_Y, hh = AK_ROWS_VISIBLE * AK_ROW_H;
    cz_gfx_fill_rect(315, y0, 5, hh, t->bg);
    if (p->nrows <= AK_ROWS_VISIBLE)
        return;
    cz_gfx_fill_rect(317, y0 + 1, 2, hh - 2, ak_blend(t->dim, t->bg, 60));
    int th_h = CZ_MAX(10, (hh - 2) * AK_ROWS_VISIBLE / p->nrows);
    int th_y = y0 + 1 + (hh - 2 - th_h) * p->top / (p->nrows - AK_ROWS_VISIBLE);
    cz_gfx_fill_rect(316, th_y, 4, th_h, t->dim);
}

void ak_page_draw(ak_page_t *p, bool full)
{
    const cz_theme_t *t = th();
    bool scroll = p->nrows > AK_ROWS_VISIBLE;
    if (full) {
        cz_gfx_fill_rect(0, CZ_UI_APP_Y, W, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
        ak_draw_footer(p->hint);
    }
    if (p->nrows == 0) {
        if (full || p->drawn_n != 0) {
            cz_gfx_fill_rect(0, CZ_UI_APP_Y, W, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
            const char *e = p->empty_text ? p->empty_text : "Nothing here";
            cz_gfx_text_center(CZ_UI_APP_Y + 60, e, &cz_font_8x16, t->dim, t->bg);
        }
        p->drawn_n = 0;
        return;
    }
    if (p->drawn_n == 0 && !full)
        cz_gfx_fill_rect(0, CZ_UI_APP_Y, W, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
    bool scroll_changed = full || p->drawn_top != p->top || p->drawn_n != p->nrows;
    for (int s = 0; s < AK_ROWS_VISIBLE; s++) {
        int idx = p->top + s;
        u32 h = idx < p->nrows ? row_hash(&p->rows[idx], idx == p->sel) : 0;
        if (scroll_changed || h != p->drawn_hash[s]) {
            draw_row(p, s, scroll);
            p->drawn_hash[s] = h;
        }
    }
    if (scroll_changed)
        draw_scrollbar(p);
    p->drawn_top = p->top;
    p->drawn_sel = p->sel;
    p->drawn_n = p->nrows;
}

static void rebuild(ak_page_t *p)
{
    if (!p->build)
        return;
    int sel_id = p->nrows && p->sel < p->nrows ? p->rows[p->sel].id : -1;
    int old_sel = p->sel;
    p->build(p);
    /* keep the selection on the same row id when rows move */
    if (sel_id >= 0 && (p->sel >= p->nrows || p->rows[p->sel].id != sel_id)) {
        for (int i = 0; i < p->nrows; i++)
            if (p->rows[i].id == sel_id) {
                p->sel = i;
                break;
            }
        if (p->sel >= p->nrows)
            p->sel = old_sel;
    }
    fix_selection(p);
}

/* One key on a list page: AK_STAY, or AK_BACK / AK_QUIT to leave it. */
static int page_key(ak_page_t *p, const cz_key_event_t *k)
{
    ak_row_t *r = p->nrows ? &p->rows[p->sel] : NULL;
    int res = AK_STAY;
    if (p->on_key && p->on_key(p, r, k, &res)) {
        if (res == AK_BACK || res == AK_QUIT)
            return res;
        rebuild(p);
        return AK_STAY;
    }
    switch (k->code) {
    case CZ_KEY_UP:
        move_sel(p, -1, k->action == CZ_KEY_PRESSED);
        break;
    case CZ_KEY_DOWN:
        move_sel(p, 1, k->action == CZ_KEY_PRESSED);
        break;
    case CZ_KEY_PAGEUP:
        for (int i = 0; i < AK_ROWS_VISIBLE - 1; i++)
            move_sel(p, -1, false);
        break;
    case CZ_KEY_PAGEDOWN:
        for (int i = 0; i < AK_ROWS_VISIBLE - 1; i++)
            move_sel(p, 1, false);
        break;
    case CZ_KEY_HOME:
        p->sel = 0;
        break;
    case CZ_KEY_END:
        p->sel = p->nrows - 1;
        break;
    case CZ_KEY_LEFT:
    case CZ_KEY_RIGHT: {
        int dir = k->code == CZ_KEY_LEFT ? -1 : 1;
        if (r && !r->disabled && p->on_adjust &&
            (r->kind == AK_ROW_RANGE || r->kind == AK_ROW_CHOICE || r->kind == AK_ROW_TOGGLE)) {
            p->on_adjust(p, r, dir);
            rebuild(p);
        } else if (dir < 0 && k->action == CZ_KEY_PRESSED) {
            return AK_BACK;
        } else if (dir > 0 && r && r->kind == AK_ROW_NAV && !r->disabled && p->on_enter) {
            res = p->on_enter(p, r);
            if (res == AK_BACK || res == AK_QUIT)
                return res;
            p->need_full = true;
            rebuild(p);
        }
        break;
    }
    default:
        if (ak_key_is_back(k)) {
            if (k->action == CZ_KEY_PRESSED)
                return AK_BACK;
            break;
        }
        if (ak_key_is_enter(k)) {
            if (!r || r->disabled || k->action != CZ_KEY_PRESSED)
                break;
            if (r->kind == AK_ROW_TOGGLE && p->on_adjust) {
                p->on_adjust(p, r, 0);
                rebuild(p);
                break;
            }
            if (p->on_enter) {
                res = p->on_enter(p, r);
                if (res == AK_BACK || res == AK_QUIT)
                    return res;
                p->need_full = true;
                rebuild(p);
            }
            break;
        }
        /* letter: jump to the next row starting with it */
        if (k->ch > ' ' && k->ch < 0x7f && !(k->mods & (CZ_MOD_CTRL | CZ_MOD_ALT))) {
            char c = (char)k->ch;
            if (c >= 'A' && c <= 'Z')
                c += 32;
            for (int n = 1; n <= p->nrows; n++) {
                int i = (p->sel + n) % p->nrows;
                char l = p->rows[i].label[0];
                if (l >= 'A' && l <= 'Z')
                    l += 32;
                if (l == c && selectable(&p->rows[i])) {
                    p->sel = i;
                    break;
                }
            }
        }
        break;
    }
    return AK_STAY;
}

/* The mouse on a list page: a click on a row selects it and acts as Enter
 * (opens it, flips a toggle); on a slider or choice row, a click on its
 * right end steps the value up, on the rest of the value down.  The wheel
 * moves the selection; the right button and the "back" button go back. */
static int page_pointer(ak_page_t *p, const cz_ui_pointer_t *e)
{
    cz_key_event_t k = { .action = CZ_KEY_PRESSED };
    if (e->wheel) {
        for (int i = 0; i < CZ_MIN(e->wheel < 0 ? -e->wheel : e->wheel, 8); i++)
            move_sel(p, e->wheel > 0 ? -1 : 1, false);
        return AK_STAY;
    }
    if (e->pressed == CZ_PTR_RIGHT || e->pressed == CZ_PTR_BACK) {
        k.code = CZ_KEY_ESC;
        return page_key(p, &k);
    }
    int slot = cz_ui_pointer_row(e, AK_LIST_Y, AK_ROW_H, AK_ROWS_VISIBLE);
    int i = slot < 0 ? -1 : p->top + slot;
    if (i >= p->nrows || (i >= 0 && !selectable(&p->rows[i])))
        i = -1;
    if (e->pressed == CZ_PTR_LEFT) {
        p->ptr_row = i + 1;                     /* acts on release over the same row */
        if (i >= 0)
            p->sel = i;
        return AK_STAY;
    }
    if (e->released != CZ_PTR_LEFT)
        return AK_STAY;
    int was = p->ptr_row - 1;
    p->ptr_row = 0;
    if (i < 0 || i != was)
        return AK_STAY;
    const ak_row_t *r = &p->rows[i];
    k.code = CZ_KEY_ENTER;
    if ((r->kind == AK_ROW_RANGE || r->kind == AK_ROW_CHOICE) && e->x >= CZ_LCD_WIDTH / 2)
        k.code = e->x >= CZ_LCD_WIDTH - 36 ? CZ_KEY_RIGHT : CZ_KEY_LEFT;
    return page_key(p, &k);
}

static int page_run(ak_page_t *p);

int ak_page_run(ak_page_t *p)
{
    bool was = cz_ui_set_pointer(true);
    int r = page_run(p);
    cz_ui_set_pointer(was);
    return r;
}

static int page_run(ak_page_t *p)
{
    p->ptr_row = 0;
    p->need_full = true;
    p->nrows = 0;
    rebuild(p);
    for (;;) {
        if (cz_ui_should_quit())
            return AK_QUIT;
        fix_selection(p);
        if (p->need_full && p->title)
            cz_ui_set_title(p->title);
        ak_page_draw(p, p->need_full);
        p->need_full = false;
        cz_gfx_present();

        cz_ui_event_t ev;
        int to = p->tick_ms > 0 ? p->tick_ms : -1;
        if (p->tick_on_second)
            to = ak_ms_to_next(1);
        /* display off: nothing to refresh (the UI sends REDRAW on wake).
         * On the HDMI desktop every open window would poll otherwise. */
        bool dark = !cz_display_is_on();
        if (dark)
            to = -1;
        int type = cz_ui_get_event(&ev, to);
        if (type == CZ_UI_EV_QUIT)
            return AK_QUIT;
        if (type == CZ_UI_EV_REDRAW) {
            if (dark && p->tick_ms > 0)
                rebuild(p);              /* values went stale while asleep */
            p->need_full = true;
            continue;
        }
        if (type == CZ_UI_EV_NONE || type == CZ_UI_EV_TICK) {
            rebuild(p);
            continue;
        }
        if (type == CZ_UI_EV_POINTER) {
            int res = page_pointer(p, &ev.ptr);
            if (res == AK_BACK || res == AK_QUIT)
                return res;
            continue;
        }
        if (!ak_key_down(&ev))
            continue;
        int res = page_key(p, &ev.key);
        if (res == AK_BACK || res == AK_QUIT)
            return res;
    }
}

/* =================================================================== busy == */
void ak_busy(const char *title, const char *msg, int pct, int frame)
{
    const cz_theme_t *t = th();
    int bw = 260, bh = 70, bx = (cz_gfx()->width - bw) / 2, by = CZ_UI_APP_Y + (cz_gfx()->height - CZ_UI_APP_Y - bh) / 2;
    cz_color_t panel = ak_blend(t->fg, t->bg, 24);
    if (frame <= 0) {
        cz_gfx_round_rect(bx, by, bw, bh, 6, panel, true);
        cz_gfx_round_rect(bx, by, bw, bh, 6, t->accent, false);
    } else {
        /* the box is already there: repaint only its inside, so the
         * anti-aliased frame is not drawn over itself again and again */
        cz_gfx_fill_rect(bx + 6, by + 3, bw - 12, bh - 6, panel);
    }
    ak_text_fit(bx + 12, by + 8, title ? title : "", bw - 24, &cz_font_8x16, t->fg, panel);
    ak_text_fit(bx + 12, by + 28, msg ? msg : "", bw - 24, &cz_font_6x8, t->dim, panel);
    int mx = bx + 12, my = by + 48, mw = bw - 24;
    cz_gfx_fill_rect(mx, my, mw, 8, panel);
    if (pct >= 0) {
        ak_draw_meter(mx, my, mw, 8, pct, t->accent, ak_blend(t->dim, panel, 90));
    } else {
        /* indeterminate: sliding block */
        cz_gfx_round_rect(mx, my, mw, 8, 4, ak_blend(t->dim, panel, 90), true);
        int seg = 48, pos = (frame * 8) % (mw + seg) - seg;
        int x0 = CZ_MAX(mx, mx + pos), x1 = CZ_MIN(mx + mw, mx + pos + seg);
        if (x1 > x0)
            cz_gfx_round_rect(x0, my, x1 - x0, 8, 4, t->accent, true);
    }
    cz_gfx_present();
}

/* Full-screen read-only text (6x8 font, hard-wrapped, scrollable): for keys,
 * fingerprints and other long unbreakable strings that dialogs would cut. */
void ak_text_screen(const char *title, const char *text)
{
    enum { MAXL = 64, LH = 10, COLS = (W - 12) / 6 };
    const cz_theme_t *t = th();
    u32 starts[MAXL];
    u16 lens[MAXL];
    size_t len = strlen(text);
    int n = ak_wrap_lines(text, len, COLS, starts, lens, MAXL);
    int y0 = cz_ui_app_y() + 22, vis = (AK_FOOTER_Y - y0 - 2) / LH, top = 0;
    bool redraw = true;
    while (!cz_ui_should_quit()) {
        if (redraw) {
            int ay = cz_ui_app_y();
            cz_gfx_fill_rect(0, ay, W, AK_FOOTER_Y - ay, t->bg);
            ak_text_fit(6, ay + 3, title, W - 12, &cz_font_8x16, t->accent, t->bg);
            cz_gfx_hline(6, ay + 20, W - 12, ak_blend(t->dim, t->bg, 70));
            for (int i = 0; i < vis && top + i < n; i++) {
                char line[COLS + 1];
                int l = CZ_MIN((int)lens[top + i], COLS);
                memcpy(line, text + starts[top + i], (size_t)l);
                line[l] = 0;
                for (int k = 0; k < l; k++)
                    if (line[k] == '\t')
                        line[k] = ' ';
                cz_gfx_text(6, y0 + i * LH, line, &cz_font_6x8, t->fg, t->bg);
            }
            ak_draw_footer(n > vis ? "Up/Down: scroll   Esc/Enter: close" : "Esc/Enter: close");
            cz_gfx_present();
            redraw = false;
        }
        cz_ui_event_t ev;
        if (cz_ui_get_event(&ev, -1) <= 0)
            continue;
        if (ev.type == CZ_UI_EV_REDRAW) {
            redraw = true;
            continue;
        }
        if (!ak_key_down(&ev))
            continue;
        if (ak_key_is_back(&ev.key) || ak_key_is_enter(&ev.key))
            break;
        int old = top;
        if (ev.key.code == CZ_KEY_UP)
            top--;
        else if (ev.key.code == CZ_KEY_DOWN)
            top++;
        top = CZ_CLAMP(top, 0, CZ_MAX(0, n - vis));
        redraw = top != old;
    }
}

typedef struct {
    int (*fn)(void *);
    void *arg;
    volatile bool done;
    int result;
} ak_job_t;

static void job_thread(void *a)
{
    ak_job_t *j = a;
    j->result = j->fn(j->arg);
    j->done = true;
}

static int job_loop(const char *title, const char *msg, int (*fn)(void *arg), void *arg, int expect_ms,
                    const volatile int *live_pct)
{
    ak_job_t j = { .fn = fn, .arg = arg };
    cz_thread_t *thr = cz_thread_create("app-job", job_thread, &j, 0, CZ_PRIO_NORMAL);
    if (!thr) {
        ak_busy(title, msg, -1, 0);
        return fn(arg);
    }
    u64 t0 = cz_time_ms();
    int frame = 0;
    bool use_ui = AK_HAVE(cz_ui_progress);
    while (!j.done) {
        u64 el = cz_time_ms() - t0;
        /* asymptotic progress: 50% at expect_ms, never reaches 100 */
        int pct = expect_ms > 0 ? (int)(el * 100 / (el + (u64)expect_ms)) : -1;
        if (live_pct && *live_pct >= 0)
            pct = CZ_MIN(*live_pct, 100);
        if (use_ui && pct >= 0)
            cz_ui_progress(title, msg, pct);
        else
            ak_busy(title, msg, pct, frame);
        frame++;
        cz_ui_event_t ev;
        cz_ui_get_event(&ev, 80);    /* swallow keys, keep the UI alive */
    }
    cz_thread_join(thr);
    return j.result;
}

int ak_job_run(const char *title, const char *msg, int (*fn)(void *arg), void *arg, int expect_ms)
{
    return job_loop(title, msg, fn, arg, expect_ms, NULL);
}

int ak_job_run_pct(const char *title, const char *msg, int (*fn)(void *arg), void *arg, const volatile int *pct)
{
    return job_loop(title, msg, fn, arg, 0, pct);
}
