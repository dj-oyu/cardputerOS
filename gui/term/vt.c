/* VT100 / xterm subset terminal emulator core (portable, no kernel deps).
 *
 * Parser: UTF-8 decoder feeding a state machine modelled on the DEC ANSI
 * parser (vt100.net/emu/dec_ansi_parser): GROUND, ESCAPE(+intermediate),
 * CSI (params/intermediate/ignore), OSC string, ignored DCS/SOS/PM/APC
 * strings.  C0 controls execute in every non-string state, CAN/SUB abort.
 *
 * Screen: two row-pointer grids (main + alternate) so scrolling is a pointer
 * rotation; a ring buffer of scrollback lines above the main screen.
 * Colours are resolved to RGB565 when a cell is written; reverse/dim/
 * invisible are applied by the renderer.                                    */
#include <cz/term_vt.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define MAX_PARAMS 16
#define OSC_MAX    256
#define PARAM_MAX  65535

enum { ST_GROUND, ST_ESC, ST_ESC_INT, ST_CSI, ST_CSI_INT, ST_CSI_IGNORE,
       ST_OSC, ST_OSC_ESC, ST_STR, ST_STR_ESC };
enum { CS_ASCII = 0, CS_DEC = 1, CS_UK = 2 };
enum { COL_DEFAULT = 0, COL_INDEX = 1, COL_RGB = 2 };

typedef struct {
    u16 attr;
    u8  fg_type, bg_type;
    u16 fg, bg;            /* palette index or RGB565 */
} pen_t;

typedef struct {
    int   cx, cy;
    pen_t pen;
    bool  wrapnext, origin;
    u8    charset[4];
    u8    gl;
    bool  valid;
} saved_t;

struct cz_vt {
    int cols, rows;
    cz_vt_cell_t **screen;              /* = main_rows or alt_rows */
    cz_vt_cell_t **main_rows, **alt_rows;
    cz_vt_cell_t *main_buf, *alt_buf;
    /* scrollback ring */
    cz_vt_cell_t *sb;
    int sb_max, sb_count, sb_head, sb_cols;
    u32 scrolled;
    /* cursor & state */
    int  cx, cy;
    bool wrapnext;
    int  top, bot;                      /* scroll region, inclusive */
    pen_t pen;
    u16  def_fg, def_bg;
    u32  modes;
    int  cursor_style;
    u8   charset[4];
    u8   gl;
    u8  *tabs;
    saved_t saved[2];                   /* [0] main screen, [1] alt screen */
    u32  last_cp;
    /* parser */
    int  state;
    u32  ucp;
    int  uneed;
    u32  umin;
    int  params[MAX_PARAMS];
    u8   subp[MAX_PARAMS];              /* 1 = parameter was introduced by ':' */
    int  nparams;
    char priv;
    char inter[2];
    int  ninter;
    char osc[OSC_MAX];
    int  osc_len;
    char title[64];
    cz_vt_reply_fn reply;
    void *reply_ctx;
    cz_vt_clip_fn clip;                 /* OSC 52; NULL: ignored */
    void *clip_ctx;
    char *clip_buf;                     /* "c;BASE64" while one arrives */
    size_t clip_len, clip_cap;
    bool clip_bad;                      /* too long, or no memory */
    u32  gen, bells;
};

/* ---- palette ------------------------------------------------------------- */
#define RGB565(r, g, b) ((u16)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

/* 16 base colours tuned for a small LCD on black (VS Code-like; xterm's dark
 * blue is unreadable at this size). */
static const u16 base16[16] = {
    RGB565(0x00, 0x00, 0x00), RGB565(0xE0, 0x40, 0x40), RGB565(0x30, 0xC8, 0x60), RGB565(0xE0, 0xC8, 0x30),
    RGB565(0x40, 0x80, 0xF0), RGB565(0xC8, 0x50, 0xC8), RGB565(0x30, 0xB8, 0xD0), RGB565(0xD0, 0xD0, 0xD0),
    RGB565(0x70, 0x70, 0x70), RGB565(0xFF, 0x60, 0x60), RGB565(0x50, 0xF0, 0x90), RGB565(0xFF, 0xF0, 0x60),
    RGB565(0x70, 0xA8, 0xFF), RGB565(0xF0, 0x80, 0xF0), RGB565(0x60, 0xE8, 0xF8), RGB565(0xFF, 0xFF, 0xFF),
};

u16 cz_vt_palette(int i)
{
    if (i < 0 || i > 255)
        return base16[7];
    if (i < 16)
        return base16[i];
    if (i < 232) {
        static const u8 lv[6] = { 0, 95, 135, 175, 215, 255 };
        i -= 16;
        return RGB565(lv[(i / 36) % 6], lv[(i / 6) % 6], lv[i % 6]);
    }
    int g = 8 + (i - 232) * 10;
    return RGB565(g, g, g);
}

/* ---- wcwidth --------------------------------------------------------------- */
typedef struct { u32 lo, hi; } urange_t;

static const urange_t zero_width[] = {
    { 0x0300, 0x036F }, { 0x0483, 0x0489 }, { 0x0591, 0x05BD }, { 0x05BF, 0x05BF },
    { 0x05C1, 0x05C2 }, { 0x05C4, 0x05C5 }, { 0x05C7, 0x05C7 }, { 0x0610, 0x061A },
    { 0x064B, 0x065F }, { 0x0670, 0x0670 }, { 0x06D6, 0x06DC }, { 0x06DF, 0x06E4 },
    { 0x06E7, 0x06E8 }, { 0x06EA, 0x06ED }, { 0x0E31, 0x0E31 }, { 0x0E34, 0x0E3A },
    { 0x0E47, 0x0E4E }, { 0x1AB0, 0x1AFF }, { 0x1DC0, 0x1DFF }, { 0x200B, 0x200F },
    { 0x202A, 0x202E }, { 0x2060, 0x2064 }, { 0x20D0, 0x20FF }, { 0xFE00, 0xFE0F },
    { 0xFE20, 0xFE2F }, { 0xFEFF, 0xFEFF }, { 0x1F3FB, 0x1F3FF }, { 0xE0001, 0xE007F },
    { 0xE0100, 0xE01EF },
};

static const urange_t wide[] = {
    { 0x1100, 0x115F }, { 0x231A, 0x231B }, { 0x2329, 0x232A }, { 0x23E9, 0x23EC },
    { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 }, { 0x25FD, 0x25FE }, { 0x2614, 0x2615 },
    { 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
    { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE },
    { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 },
    { 0x26FA, 0x26FA }, { 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B },
    { 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E }, { 0x2753, 0x2755 },
    { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
    { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 }, { 0x2E80, 0x303E },
    { 0x3041, 0x33FF }, { 0x3400, 0x4DBF }, { 0x4E00, 0x9FFF }, { 0xA000, 0xA4CF },
    { 0xA960, 0xA97F }, { 0xAC00, 0xD7A3 }, { 0xF900, 0xFAFF }, { 0xFE10, 0xFE19 },
    { 0xFE30, 0xFE6F }, { 0xFF00, 0xFF60 }, { 0xFFE0, 0xFFE6 }, { 0x16FE0, 0x16FE4 },
    { 0x17000, 0x18AFF }, { 0x1B000, 0x1B2FF }, { 0x1F004, 0x1F004 }, { 0x1F0CF, 0x1F0CF },
    { 0x1F18E, 0x1F18E }, { 0x1F191, 0x1F19A }, { 0x1F200, 0x1F251 }, { 0x1F300, 0x1F64F },
    { 0x1F680, 0x1F6FF }, { 0x1F7E0, 0x1F7EB }, { 0x1F90C, 0x1F9FF }, { 0x1FA70, 0x1FAFF },
    { 0x20000, 0x2FFFD }, { 0x30000, 0x3FFFD },
};

static bool in_table(u32 c, const urange_t *t, int n)
{
    int lo = 0, hi = n - 1;
    if (c < t[0].lo || c > t[n - 1].hi)
        return false;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (c > t[mid].hi)
            lo = mid + 1;
        else if (c < t[mid].lo)
            hi = mid - 1;
        else
            return true;
    }
    return false;
}

int cz_vt_wcwidth(u32 c)
{
    if (c < 0x300)
        return 1;
    if (in_table(c, zero_width, CZ_ARRAY_SIZE(zero_width)))
        return 0;
    if (in_table(c, wide, CZ_ARRAY_SIZE(wide)))
        return 2;
    return 1;
}

/* DEC special graphics, 0x5f..0x7e */
static const u16 dec_graphics[32] = {
    0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0,
    0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
    0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
    0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
};

/* ---- helpers ------------------------------------------------------------- */
static void reply(cz_vt_t *vt, const char *s, size_t n)
{
    if (vt->reply)
        vt->reply(vt->reply_ctx, s, n);
}

static void replyf(cz_vt_t *vt, const char *fmt, ...) CZ_PRINTF(2, 3);
static void replyf(cz_vt_t *vt, const char *fmt, ...)
{
    char buf[64];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
        reply(vt, buf, CZ_MIN((size_t)n, sizeof(buf) - 1));
}

static u16 pen_fg(const cz_vt_t *vt, const pen_t *p)
{
    switch (p->fg_type) {
    case COL_INDEX: {
        int i = p->fg;
        if ((p->attr & CZ_VT_A_BOLD) && i < 8)
            i += 8;
        return cz_vt_palette(i);
    }
    case COL_RGB: return p->fg;
    default:
        return (p->attr & CZ_VT_A_BOLD) ? base16[15] : vt->def_fg;
    }
}

static u16 pen_bg(const cz_vt_t *vt, const pen_t *p)
{
    switch (p->bg_type) {
    case COL_INDEX: return cz_vt_palette(p->bg);
    case COL_RGB: return p->bg;
    default: return vt->def_bg;
    }
}

/* Blank cell using the current background colour (BCE). */
static cz_vt_cell_t blank(const cz_vt_t *vt)
{
    cz_vt_cell_t c;
    c.cp = 0;
    c.attr = 0;
    c.fg = vt->def_fg;
    c.bg = pen_bg(vt, &vt->pen);
    return c;
}

static void fill(cz_vt_cell_t *row, int from, int to, cz_vt_cell_t c)
{
    for (int i = from; i < to; i++)
        row[i] = c;
}

static void clear_rows(cz_vt_t *vt, int from, int to)
{
    cz_vt_cell_t b = blank(vt);
    for (int r = from; r < to; r++)
        fill(vt->screen[r], 0, vt->cols, b);
}

static bool on_alt(const cz_vt_t *vt) { return vt->screen == vt->alt_rows; }

static void sb_push(cz_vt_t *vt, const cz_vt_cell_t *row)
{
    if (!vt->sb || vt->sb_max <= 0)
        return;
    memcpy(vt->sb + (size_t)vt->sb_head * vt->sb_cols, row, sizeof(cz_vt_cell_t) * vt->sb_cols);
    vt->sb_head = (vt->sb_head + 1) % vt->sb_max;
    if (vt->sb_count < vt->sb_max)
        vt->sb_count++;
    vt->scrolled++;
}

/* Scroll lines [top, bot] up by n.  save: lines leaving the top of the main
 * screen go to the scrollback. */
static void scroll_up(cz_vt_t *vt, int top, int bot, int n, bool save)
{
    int h = bot - top + 1;
    if (n <= 0 || h <= 0)
        return;
    if (n > h)
        n = h;
    cz_vt_cell_t *tmp[n > 0 ? n : 1];
    for (int i = 0; i < n; i++) {
        tmp[i] = vt->screen[top + i];
        if (save && top == 0 && !on_alt(vt))
            sb_push(vt, tmp[i]);
    }
    memmove(&vt->screen[top], &vt->screen[top + n], sizeof(cz_vt_cell_t *) * (h - n));
    cz_vt_cell_t b = blank(vt);
    for (int i = 0; i < n; i++) {
        vt->screen[bot - n + 1 + i] = tmp[i];
        fill(tmp[i], 0, vt->cols, b);
    }
}

static void scroll_down(cz_vt_t *vt, int top, int bot, int n)
{
    int h = bot - top + 1;
    if (n <= 0 || h <= 0)
        return;
    if (n > h)
        n = h;
    cz_vt_cell_t *tmp[n > 0 ? n : 1];
    for (int i = 0; i < n; i++)
        tmp[i] = vt->screen[bot - n + 1 + i];
    memmove(&vt->screen[top + n], &vt->screen[top], sizeof(cz_vt_cell_t *) * (h - n));
    cz_vt_cell_t b = blank(vt);
    for (int i = 0; i < n; i++) {
        vt->screen[top + i] = tmp[i];
        fill(tmp[i], 0, vt->cols, b);
    }
}

static void linefeed(cz_vt_t *vt)
{
    if (vt->cy == vt->bot)
        scroll_up(vt, vt->top, vt->bot, 1, true);
    else if (vt->cy < vt->rows - 1)
        vt->cy++;
}

static void reverse_index(cz_vt_t *vt)
{
    if (vt->cy == vt->top)
        scroll_down(vt, vt->top, vt->bot, 1);
    else if (vt->cy > 0)
        vt->cy--;
}

static void move_to(cz_vt_t *vt, int x, int y)
{
    vt->cx = CZ_CLAMP(x, 0, vt->cols - 1);
    vt->cy = CZ_CLAMP(y, 0, vt->rows - 1);
    vt->wrapnext = false;
}

/* CUP/HVP/VPA aware of origin mode */
static void move_to_origin(cz_vt_t *vt, int x, int y)
{
    if (vt->modes & CZ_VT_M_ORIGIN) {
        y += vt->top;
        y = CZ_CLAMP(y, vt->top, vt->bot);
    }
    move_to(vt, x, y);
}

static void tab_forward(cz_vt_t *vt, int n)
{
    while (n-- > 0) {
        int x = vt->cx + 1;
        while (x < vt->cols - 1 && !vt->tabs[x])
            x++;
        vt->cx = CZ_MIN(x, vt->cols - 1);
    }
    vt->wrapnext = false;
}

static void tab_back(cz_vt_t *vt, int n)
{
    while (n-- > 0 && vt->cx > 0) {
        int x = vt->cx - 1;
        while (x > 0 && !vt->tabs[x])
            x--;
        vt->cx = x;
    }
    vt->wrapnext = false;
}

static void reset_tabs(cz_vt_t *vt)
{
    for (int i = 0; i < vt->cols; i++)
        vt->tabs[i] = (i % 8 == 0) && i;
}

/* Writing over half of a wide character blanks the other half. */
static void fix_wide(cz_vt_t *vt, cz_vt_cell_t *row, int x)
{
    if (x < 0 || x >= vt->cols)
        return;
    if ((row[x].attr & CZ_VT_A_WIDE_CONT) && x > 0 && (row[x - 1].attr & CZ_VT_A_WIDE)) {
        row[x - 1].cp = 0;
        row[x - 1].attr &= ~CZ_VT_A_WIDE;
    }
    if ((row[x].attr & CZ_VT_A_WIDE) && x + 1 < vt->cols) {
        row[x + 1].cp = 0;
        row[x + 1].attr &= ~CZ_VT_A_WIDE_CONT;
    }
}

static void insert_blanks(cz_vt_t *vt, int n)
{
    cz_vt_cell_t *row = vt->screen[vt->cy];
    int x = vt->cx;
    n = CZ_MIN(n, vt->cols - x);
    if (n <= 0)
        return;
    fix_wide(vt, row, x);
    memmove(&row[x + n], &row[x], sizeof(cz_vt_cell_t) * (vt->cols - x - n));
    fill(row, x, x + n, blank(vt));
    /* a wide char pushed half off the right edge */
    if (row[vt->cols - 1].attr & CZ_VT_A_WIDE) {
        row[vt->cols - 1].cp = 0;
        row[vt->cols - 1].attr &= ~CZ_VT_A_WIDE;
    }
}

static void delete_chars(cz_vt_t *vt, int n)
{
    cz_vt_cell_t *row = vt->screen[vt->cy];
    int x = vt->cx;
    n = CZ_MIN(n, vt->cols - x);
    if (n <= 0)
        return;
    fix_wide(vt, row, x);
    if (x + n < vt->cols)
        fix_wide(vt, row, x + n);
    memmove(&row[x], &row[x + n], sizeof(cz_vt_cell_t) * (vt->cols - x - n));
    fill(row, vt->cols - n, vt->cols, blank(vt));
}

static void put_char(cz_vt_t *vt, u32 c)
{
    if (c < 0x80) {
        u8 cs = vt->charset[vt->gl & 3];
        if (cs == CS_DEC && c >= 0x5f && c <= 0x7e)
            c = dec_graphics[c - 0x5f];
        else if (cs == CS_UK && c == '#')
            c = 0xA3;
    }
    int w = cz_vt_wcwidth(c);
    if (w == 0)
        return;                         /* combining marks: not rendered */
    if (w == 2 && vt->cols < 2)
        w = 1;
    bool aw = vt->modes & CZ_VT_M_AUTOWRAP;
    if (vt->wrapnext && aw) {
        vt->screen[vt->cy][vt->cols - 1].attr |= CZ_VT_A_WRAP;
        vt->cx = 0;
        linefeed(vt);
    }
    vt->wrapnext = false;
    if (w == 2 && vt->cx == vt->cols - 1) {
        if (!aw)
            return;
        cz_vt_cell_t *row = vt->screen[vt->cy];
        fix_wide(vt, row, vt->cx);
        row[vt->cx] = blank(vt);
        row[vt->cx].attr |= CZ_VT_A_WRAP;
        vt->cx = 0;
        linefeed(vt);
    }
    if (vt->modes & CZ_VT_M_INSERT)
        insert_blanks(vt, w);
    cz_vt_cell_t *row = vt->screen[vt->cy];
    int x = vt->cx;
    fix_wide(vt, row, x);
    if (w == 2)
        fix_wide(vt, row, x + 1);
    cz_vt_cell_t cell;
    cell.cp = c;
    cell.attr = (vt->pen.attr & 0xff) | (w == 2 ? CZ_VT_A_WIDE : 0);
    cell.fg = pen_fg(vt, &vt->pen);
    cell.bg = pen_bg(vt, &vt->pen);
    row[x] = cell;
    if (w == 2) {
        cell.cp = 0;
        cell.attr = (vt->pen.attr & 0xff) | CZ_VT_A_WIDE_CONT;
        row[x + 1] = cell;
    }
    vt->last_cp = c;
    if (x + w >= vt->cols) {
        vt->cx = vt->cols - 1;
        vt->wrapnext = aw;
    } else {
        vt->cx = x + w;
    }
}

/* ---- cursor save/restore ------------------------------------------------- */
static void save_cursor(cz_vt_t *vt)
{
    saved_t *s = &vt->saved[on_alt(vt)];
    s->cx = vt->cx;
    s->cy = vt->cy;
    s->pen = vt->pen;
    s->wrapnext = vt->wrapnext;
    s->origin = vt->modes & CZ_VT_M_ORIGIN;
    memcpy(s->charset, vt->charset, 4);
    s->gl = vt->gl;
    s->valid = true;
}

static void restore_cursor(cz_vt_t *vt)
{
    saved_t *s = &vt->saved[on_alt(vt)];
    if (!s->valid) {
        /* DECRC without DECSC: home, default attributes */
        memset(&vt->pen, 0, sizeof(vt->pen));
        vt->modes &= ~CZ_VT_M_ORIGIN;
        memset(vt->charset, CS_ASCII, 4);
        vt->gl = 0;
        move_to(vt, 0, 0);
        return;
    }
    vt->pen = s->pen;
    if (s->origin)
        vt->modes |= CZ_VT_M_ORIGIN;
    else
        vt->modes &= ~CZ_VT_M_ORIGIN;
    memcpy(vt->charset, s->charset, 4);
    vt->gl = s->gl;
    move_to(vt, s->cx, s->cy);
    vt->wrapnext = s->wrapnext && s->cx == vt->cols - 1;
}

static void set_alt(cz_vt_t *vt, bool alt)
{
    if (alt == on_alt(vt))
        return;
    vt->screen = alt ? vt->alt_rows : vt->main_rows;
    if (alt)
        vt->modes |= CZ_VT_M_ALTSCREEN;
    else
        vt->modes &= ~CZ_VT_M_ALTSCREEN;
}

/* ---- reset ------------------------------------------------------------------ */
static void soft_reset(cz_vt_t *vt)
{
    vt->modes &= ~(CZ_VT_M_APP_CURSOR | CZ_VT_M_APP_KEYPAD | CZ_VT_M_ORIGIN | CZ_VT_M_INSERT |
                   CZ_VT_M_NEWLINE | CZ_VT_M_SYNC);
    vt->modes |= CZ_VT_M_AUTOWRAP | CZ_VT_M_CURSOR_VIS;
    memset(&vt->pen, 0, sizeof(vt->pen));
    memset(vt->charset, CS_ASCII, 4);
    vt->gl = 0;
    vt->top = 0;
    vt->bot = vt->rows - 1;
    vt->wrapnext = false;
    memset(vt->saved, 0, sizeof(vt->saved));
    vt->cursor_style = CZ_VT_CURSOR_BLOCK;
}

void cz_vt_reset(cz_vt_t *vt)
{
    set_alt(vt, true);
    soft_reset(vt);
    clear_rows(vt, 0, vt->rows);
    set_alt(vt, false);
    vt->modes = 0;
    soft_reset(vt);
    clear_rows(vt, 0, vt->rows);
    reset_tabs(vt);
    move_to(vt, 0, 0);
    vt->title[0] = 0;
    vt->last_cp = 0;
    vt->state = ST_GROUND;
    vt->uneed = 0;
    vt->gen++;
}

/* ---- creation ---------------------------------------------------------------- */
static int alloc_grid(cz_vt_t *vt, int cols, int rows, cz_vt_cell_t **buf, cz_vt_cell_t ***rp)
{
    *buf = calloc((size_t)cols * rows, sizeof(cz_vt_cell_t));
    *rp = calloc(rows, sizeof(cz_vt_cell_t *));
    if (!*buf || !*rp) {
        free(*buf);
        free(*rp);
        *buf = NULL;
        *rp = NULL;
        return -CZ_ENOMEM;
    }
    for (int r = 0; r < rows; r++)
        (*rp)[r] = *buf + (size_t)r * cols;
    return 0;
}

static void free_grids(cz_vt_t *vt)
{
    free(vt->main_buf);
    free(vt->main_rows);
    free(vt->alt_buf);
    free(vt->alt_rows);
    free(vt->tabs);
    vt->main_buf = vt->alt_buf = NULL;
    vt->main_rows = vt->alt_rows = NULL;
    vt->tabs = NULL;
}

cz_vt_t *cz_vt_create(int cols, int rows, int scrollback_lines)
{
    if (cols < 1 || rows < 1)
        return NULL;
    cz_vt_t *vt = calloc(1, sizeof(*vt));
    if (!vt)
        return NULL;
    vt->cols = cols;
    vt->rows = rows;
    vt->def_fg = base16[7];
    vt->def_bg = base16[0];
    if (alloc_grid(vt, cols, rows, &vt->main_buf, &vt->main_rows) ||
        alloc_grid(vt, cols, rows, &vt->alt_buf, &vt->alt_rows) ||
        !(vt->tabs = calloc(cols, 1))) {
        free_grids(vt);
        free(vt);
        return NULL;
    }
    if (scrollback_lines > 0) {
        vt->sb = calloc((size_t)scrollback_lines * cols, sizeof(cz_vt_cell_t));
        if (vt->sb) {
            vt->sb_max = scrollback_lines;
            vt->sb_cols = cols;
        }
    }
    vt->screen = vt->main_rows;
    cz_vt_reset(vt);
    return vt;
}

void cz_vt_destroy(cz_vt_t *vt)
{
    if (!vt)
        return;
    free_grids(vt);
    free(vt->sb);
    free(vt->clip_buf);
    free(vt);
}

/* ---- resizing -----------------------------------------------------------------
 * The main screen and its scrollback are one text: rows that autowrap
 * continued (CZ_VT_A_WRAP) are joined and broken again at the new width.
 * flow_t takes the cells one by one and makes the new rows; the first pass
 * (no destination) only counts them and finds the cursor.                    */
typedef struct {
    int cols, rows;                      /* the new grid */
    cz_vt_cell_t **screen;               /* NULL: count only */
    cz_vt_cell_t *sb;                    /* new scrollback, sb_max rows; NULL: none */
    int sb_max;
    int start;                           /* the new row at the top of the screen */
    int row, col;                        /* where the next cell goes */
} flow_t;

/* new row r, or NULL when it is on neither the screen nor in the scrollback */
static cz_vt_cell_t *flow_row(flow_t *f, int r)
{
    if (!f->screen)
        return NULL;
    if (r >= f->start)
        return r - f->start < f->rows ? f->screen[r - f->start] : NULL;
    int first = CZ_MAX(0, f->start - f->sb_max);
    return f->sb && r >= first ? f->sb + (size_t)(r - first) * f->cols : NULL;
}

static void flow_break(flow_t *f, bool wrap)
{
    cz_vt_cell_t *d = flow_row(f, f->row);
    if (d && wrap)
        d[f->cols - 1].attr |= CZ_VT_A_WRAP;
    f->row++;
    f->col = 0;
}

static void flow_cell(flow_t *f, cz_vt_cell_t c)
{
    bool wide = (c.attr & CZ_VT_A_WIDE) && f->cols > 1;
    if (f->col >= f->cols || (wide && f->col == f->cols - 1))
        flow_break(f, true);
    cz_vt_cell_t *d = flow_row(f, f->row);
    if (d) {
        c.attr &= ~CZ_VT_A_WRAP;
        d[f->col] = c;
    }
    f->col++;
}

static bool plain_blank(const cz_vt_t *vt, const cz_vt_cell_t *c)
{
    return (c->cp == 0 || c->cp == ' ') && c->bg == vt->def_bg &&
           !(c->attr & (CZ_VT_A_UNDERLINE | CZ_VT_A_REVERSE | CZ_VT_A_STRIKE | CZ_VT_A_WIDE_CONT));
}

/* row i of the old text: scrollback, then the main screen */
static const cz_vt_cell_t *text_row(const cz_vt_t *vt, int i)
{
    if (i >= vt->sb_count)
        return vt->main_rows[i - vt->sb_count];
    return vt->sb + (size_t)((vt->sb_head - vt->sb_count + i + vt->sb_max) % vt->sb_max) * vt->sb_cols;
}

/* All n old rows through f.  Out: the new row of old row `top`, and where the
 * position (cr, cx) went (cx = cols: behind the last cell). */
static void flow_text(cz_vt_t *vt, flow_t *f, int n, int top, int cr, int cx, int *ntop, int *nr, int *nc)
{
    int cols = vt->cols;
    f->row = f->col = 0;
    for (int i = 0; i < n; i++) {
        const cz_vt_cell_t *s = text_row(vt, i);
        bool wrap = i + 1 < n && (s[cols - 1].attr & CZ_VT_A_WRAP);
        int len = cols;
        if (!wrap) {
            while (len > 0 && plain_blank(vt, &s[len - 1]))
                len--;
        } else if (s[cols - 1].cp == 0 && !(s[cols - 1].attr & CZ_VT_A_WIDE_CONT) &&
                   (text_row(vt, i + 1)[0].attr & CZ_VT_A_WIDE)) {
            len--;                       /* the gap before a wide character */
        }
        if (i == cr)
            len = CZ_MAX(len, cx);
        if (i == top)
            *ntop = f->row;
        for (int x = 0; x < len; x++) {
            if (i == cr && x == cx) {
                bool brk = f->col >= f->cols || ((s[x].attr & CZ_VT_A_WIDE) && f->col == f->cols - 1);
                *nr = f->row + brk;
                *nc = brk ? 0 : f->col;
            }
            flow_cell(f, s[x]);
        }
        if (i == cr && cx >= len) {
            *nr = f->row;
            *nc = f->col;
        }
        if (!wrap)
            flow_break(f, false);
    }
}

int cz_vt_resize(cz_vt_t *vt, int cols, int rows)
{
    if (cols < 1 || rows < 1)
        return -CZ_EINVAL;
    if (cols == vt->cols && rows == vt->rows)
        return 0;
    cz_vt_cell_t *mb, *ab, **mr, **ar;
    u8 *tabs = calloc(cols, 1);
    if (!tabs)
        return -CZ_ENOMEM;
    if (alloc_grid(vt, cols, rows, &mb, &mr)) {
        free(tabs);
        return -CZ_ENOMEM;
    }
    if (alloc_grid(vt, cols, rows, &ab, &ar)) {
        free(mb);
        free(mr);
        free(tabs);
        return -CZ_ENOMEM;
    }
    bool alt = on_alt(vt);
    cz_vt_cell_t b = { 0, 0, vt->def_fg, vt->def_bg };
    for (int r = 0; r < rows; r++) {
        fill(mr[r], 0, cols, b);
        fill(ar[r], 0, cols, b);
    }

    /* the alternate screen: its program repaints it; keep the cursor line
     * visible until then */
    int shift = alt && vt->cy >= rows ? vt->cy - rows + 1 : 0;
    for (int r = 0; r < rows && r + shift < vt->rows; r++)
        memcpy(ar[r], vt->alt_rows[r + shift], sizeof(cz_vt_cell_t) * CZ_MIN(cols, vt->cols));

    /* the main screen (its cursor was saved when the alternate one came up) */
    saved_t *sv = &vt->saved[0];
    int cx = alt ? sv->cx : vt->cx, cy = CZ_MIN(alt ? sv->cy : vt->cy, vt->rows - 1);
    if (alt ? sv->wrapnext : vt->wrapnext)
        cx = vt->cols;
    int used = vt->rows;
    for (bool empty = true; empty && used > cy + 1; used -= empty)
        for (int x = 0; empty && x < vt->cols; x++)
            empty = plain_blank(vt, &vt->main_rows[used - 1][x]);
    int n = vt->sb_count + used, top = 0, nr = 0, nc = 0;
    flow_t f = { .cols = cols, .rows = rows };
    flow_text(vt, &f, n, vt->sb_count, vt->sb_count + cy, cx, &top, &nr, &nc);
    /* The same line stays at the top while the text fits below it; a screen
     * that was full keeps its last line at the bottom, so more rows show more
     * of the scrollback. */
    int total = f.row, start = used == vt->rows ? CZ_MAX(0, total - rows) : CZ_MAX(top, total - rows);
    start = CZ_MIN(start, nr);
    f.start = start;
    f.screen = mr;
    f.sb_max = vt->sb_max;
    f.sb = vt->sb_max ? malloc((size_t)vt->sb_max * cols * sizeof(cz_vt_cell_t)) : NULL;
    int keep = f.sb ? CZ_MIN(start, vt->sb_max) : 0;
    for (int r = 0; r < keep; r++)
        fill(f.sb + (size_t)r * cols, 0, cols, b);
    flow_text(vt, &f, n, vt->sb_count, vt->sb_count + cy, cx, &top, &nr, &nc);

    free_grids(vt);
    free(vt->sb);
    vt->main_buf = mb;
    vt->main_rows = mr;
    vt->alt_buf = ab;
    vt->alt_rows = ar;
    vt->tabs = tabs;
    vt->screen = alt ? ar : mr;
    vt->sb = f.sb;
    vt->sb_max = f.sb ? vt->sb_max : 0;  /* no memory: go on without */
    vt->sb_cols = cols;
    vt->sb_count = keep;
    vt->sb_head = vt->sb_max ? keep % vt->sb_max : 0;
    vt->scrolled = CZ_MAX(vt->scrolled, (u32)keep);
    vt->cols = cols;
    vt->rows = rows;
    vt->top = 0;
    vt->bot = rows - 1;
    reset_tabs(vt);
    nr = CZ_CLAMP(nr - start, 0, rows - 1);
    bool pending = nc >= cols;
    nc = CZ_MIN(nc, cols - 1);
    if (alt) {
        sv->cx = nc;
        sv->cy = nr;
        sv->wrapnext = pending;
        move_to(vt, vt->cx, vt->cy - shift);
    } else {
        move_to(vt, nc, nr);
        vt->wrapnext = pending && (vt->modes & CZ_VT_M_AUTOWRAP);
        sv->cx = CZ_MIN(sv->cx, cols - 1);
        sv->cy = CZ_MIN(sv->cy, rows - 1);
    }
    vt->saved[1].cx = CZ_MIN(vt->saved[1].cx, cols - 1);
    vt->saved[1].cy = CZ_MIN(vt->saved[1].cy, rows - 1);
    vt->gen++;
    return 0;
}

/* ---- SGR -------------------------------------------------------------------- */
/* Parses an extended colour starting at params[*i] (38/48/58).  Handles
 * 38;5;n  38;2;r;g;b  38:5:n  38:2:r:g:b  38:2::r:g:b.  Advances *i. */
static bool sgr_ext_color(cz_vt_t *vt, int *i, u8 *type, u16 *val)
{
    int k = *i + 1;
    int n = vt->nparams;
    if (k >= n)
        return false;
    int mode = vt->params[k];
    bool colon = vt->subp[k];
    if (mode == 5) {
        if (k + 1 >= n) {
            *i = n;
            return false;
        }
        *type = COL_INDEX;
        *val = (u16)CZ_CLAMP(vt->params[k + 1], 0, 255);
        *i = k + 1;
        return true;
    }
    if (mode == 2) {
        int first = k + 1;
        /* colon form with colour space id: 38:2:<cs>:r:g:b */
        if (colon) {
            int cnt = 0;
            while (first + cnt < n && vt->subp[first + cnt])
                cnt++;
            if (cnt >= 4)
                first++;
        }
        if (first + 2 >= n) {
            *i = n;
            return false;
        }
        int r = CZ_CLAMP(vt->params[first], 0, 255);
        int g = CZ_CLAMP(vt->params[first + 1], 0, 255);
        int b = CZ_CLAMP(vt->params[first + 2], 0, 255);
        *type = COL_RGB;
        *val = RGB565(r, g, b);
        *i = first + 2;
        return true;
    }
    /* unknown: skip remaining sub-parameters */
    while (k + 1 < n && vt->subp[k + 1])
        k++;
    *i = k;
    return false;
}

static void sgr(cz_vt_t *vt)
{
    pen_t *p = &vt->pen;
    if (vt->nparams == 0) {
        memset(p, 0, sizeof(*p));
        return;
    }
    for (int i = 0; i < vt->nparams; i++) {
        int a = vt->params[i];
        switch (a) {
        case 0: memset(p, 0, sizeof(*p)); break;
        case 1: p->attr |= CZ_VT_A_BOLD; break;
        case 2: p->attr |= CZ_VT_A_DIM; break;
        case 3: p->attr |= CZ_VT_A_ITALIC; break;
        case 4:
            if (i + 1 < vt->nparams && vt->subp[i + 1]) {      /* 4:x underline style */
                if (vt->params[++i])
                    p->attr |= CZ_VT_A_UNDERLINE;
                else
                    p->attr &= ~CZ_VT_A_UNDERLINE;
            } else {
                p->attr |= CZ_VT_A_UNDERLINE;
            }
            break;
        case 5: case 6: p->attr |= CZ_VT_A_BLINK; break;
        case 7: p->attr |= CZ_VT_A_REVERSE; break;
        case 8: p->attr |= CZ_VT_A_INVISIBLE; break;
        case 9: p->attr |= CZ_VT_A_STRIKE; break;
        case 21: p->attr |= CZ_VT_A_UNDERLINE; break;
        case 22: p->attr &= ~(CZ_VT_A_BOLD | CZ_VT_A_DIM); break;
        case 23: p->attr &= ~CZ_VT_A_ITALIC; break;
        case 24: p->attr &= ~CZ_VT_A_UNDERLINE; break;
        case 25: p->attr &= ~CZ_VT_A_BLINK; break;
        case 27: p->attr &= ~CZ_VT_A_REVERSE; break;
        case 28: p->attr &= ~CZ_VT_A_INVISIBLE; break;
        case 29: p->attr &= ~CZ_VT_A_STRIKE; break;
        case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37:
            p->fg_type = COL_INDEX; p->fg = a - 30; break;
        case 38: { u8 t; u16 v; if (sgr_ext_color(vt, &i, &t, &v)) { p->fg_type = t; p->fg = v; } break; }
        case 39: p->fg_type = COL_DEFAULT; break;
        case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47:
            p->bg_type = COL_INDEX; p->bg = a - 40; break;
        case 48: { u8 t; u16 v; if (sgr_ext_color(vt, &i, &t, &v)) { p->bg_type = t; p->bg = v; } break; }
        case 49: p->bg_type = COL_DEFAULT; break;
        case 58: { u8 t; u16 v; sgr_ext_color(vt, &i, &t, &v); break; }   /* underline colour: ignored */
        case 90: case 91: case 92: case 93: case 94: case 95: case 96: case 97:
            p->fg_type = COL_INDEX; p->fg = a - 90 + 8; break;
        case 100: case 101: case 102: case 103: case 104: case 105: case 106: case 107:
            p->bg_type = COL_INDEX; p->bg = a - 100 + 8; break;
        default:
            /* unknown attribute: skip its sub-parameters */
            while (i + 1 < vt->nparams && vt->subp[i + 1])
                i++;
            break;
        }
    }
}

/* ---- modes -------------------------------------------------------------------- */
static void set_mode_bit(cz_vt_t *vt, u32 bit, bool on)
{
    if (on)
        vt->modes |= bit;
    else
        vt->modes &= ~bit;
}

static void dec_mode(cz_vt_t *vt, int m, bool on)
{
    switch (m) {
    case 1: set_mode_bit(vt, CZ_VT_M_APP_CURSOR, on); break;
    case 5: set_mode_bit(vt, CZ_VT_M_REVERSE, on); break;
    case 6:
        set_mode_bit(vt, CZ_VT_M_ORIGIN, on);
        move_to_origin(vt, 0, 0);
        break;
    case 7:
        set_mode_bit(vt, CZ_VT_M_AUTOWRAP, on);
        if (!on)
            vt->wrapnext = false;
        break;
    case 12: set_mode_bit(vt, CZ_VT_M_CURSOR_BLINK, on); break;
    case 25: set_mode_bit(vt, CZ_VT_M_CURSOR_VIS, on); break;
    case 47:
        set_alt(vt, on);
        break;
    case 1047:
        if (on) {
            set_alt(vt, true);
        } else if (on_alt(vt)) {
            clear_rows(vt, 0, vt->rows);
            set_alt(vt, false);
        }
        break;
    case 1048:
        if (on)
            save_cursor(vt);
        else
            restore_cursor(vt);
        break;
    case 1049:
        if (on) {
            if (!on_alt(vt)) {
                save_cursor(vt);
                set_alt(vt, true);
            }
            clear_rows(vt, 0, vt->rows);
        } else if (on_alt(vt)) {
            set_alt(vt, false);
            restore_cursor(vt);
        }
        break;
    case 2004: set_mode_bit(vt, CZ_VT_M_BRACKET_PASTE, on); break;
    case 2026: set_mode_bit(vt, CZ_VT_M_SYNC, on); break;
    default: break;   /* mouse (1000-1006), focus (1004), 3, 4, ...: ignored */
    }
}

static void ansi_mode(cz_vt_t *vt, int m, bool on)
{
    if (m == 4)
        set_mode_bit(vt, CZ_VT_M_INSERT, on);
    else if (m == 20)
        set_mode_bit(vt, CZ_VT_M_NEWLINE, on);
}

/* DECRQM reply value: 1 set, 2 reset, 0 unknown */
static int dec_mode_state(cz_vt_t *vt, int m)
{
    u32 bit = 0;
    switch (m) {
    case 1: bit = CZ_VT_M_APP_CURSOR; break;
    case 5: bit = CZ_VT_M_REVERSE; break;
    case 6: bit = CZ_VT_M_ORIGIN; break;
    case 7: bit = CZ_VT_M_AUTOWRAP; break;
    case 12: bit = CZ_VT_M_CURSOR_BLINK; break;
    case 25: bit = CZ_VT_M_CURSOR_VIS; break;
    case 47: case 1047: case 1049: bit = CZ_VT_M_ALTSCREEN; break;
    case 2004: bit = CZ_VT_M_BRACKET_PASTE; break;
    case 2026: bit = CZ_VT_M_SYNC; break;
    case 1000: case 1002: case 1003: case 1004: case 1006: return 2;
    default: return 0;
    }
    return (vt->modes & bit) ? 1 : 2;
}

/* ---- CSI dispatch ----------------------------------------------------------- */
static int P(cz_vt_t *vt, int i, int def)
{
    if (i >= vt->nparams || vt->params[i] == 0)
        return def;
    return vt->params[i];
}

static void erase_display(cz_vt_t *vt, int mode)
{
    cz_vt_cell_t b = blank(vt);
    switch (mode) {
    case 0:
        fix_wide(vt, vt->screen[vt->cy], vt->cx);
        fill(vt->screen[vt->cy], vt->cx, vt->cols, b);
        clear_rows(vt, vt->cy + 1, vt->rows);
        break;
    case 1:
        clear_rows(vt, 0, vt->cy);
        fix_wide(vt, vt->screen[vt->cy], vt->cx);
        fill(vt->screen[vt->cy], 0, vt->cx + 1, b);
        break;
    case 2:
        clear_rows(vt, 0, vt->rows);
        break;
    case 3:
        cz_vt_clear_scrollback(vt);
        break;
    }
}

static void erase_line(cz_vt_t *vt, int mode)
{
    cz_vt_cell_t *row = vt->screen[vt->cy];
    cz_vt_cell_t b = blank(vt);
    fix_wide(vt, row, vt->cx);
    switch (mode) {
    case 0: fill(row, vt->cx, vt->cols, b); break;
    case 1: fill(row, 0, vt->cx + 1, b); break;
    case 2: fill(row, 0, vt->cols, b); break;
    }
}

static void csi_dispatch(cz_vt_t *vt, u32 f)
{
    char inter = vt->ninter ? vt->inter[0] : 0;
    int n1 = P(vt, 0, 1);

    if (vt->priv == '?') {
        if (inter == '$' && f == 'p') {                     /* DECRQM */
            int m = P(vt, 0, 0);
            replyf(vt, "\x1b[?%d;%d$y", m, dec_mode_state(vt, m));
            return;
        }
        if (inter)
            return;
        switch (f) {
        case 'h': case 'l':
            for (int i = 0; i < vt->nparams; i++)
                dec_mode(vt, vt->params[i], f == 'h');
            break;
        case 'J': erase_display(vt, P(vt, 0, 0)); break;    /* DECSED */
        case 'K': erase_line(vt, P(vt, 0, 0)); break;       /* DECSEL */
        case 'n':
            if (P(vt, 0, 0) == 6) {
                int y = vt->cy - ((vt->modes & CZ_VT_M_ORIGIN) ? vt->top : 0);
                replyf(vt, "\x1b[?%d;%d;1R", y + 1, vt->cx + 1);
            }
            break;
        default: break;   /* ?u (kitty keyboard query), ?r/?s save/restore modes ... */
        }
        return;
    }
    if (vt->priv == '>') {
        if (f == 'c' && !inter && P(vt, 0, 0) == 0)
            reply(vt, "\x1b[>1;10;0c", 10);                /* secondary DA: VT220 */
        return;                                              /* >m >u >q ... ignored */
    }
    if (vt->priv)
        return;                                              /* '<' '=' */

    if (inter == ' ') {
        if (f == 'q') {                                      /* DECSCUSR */
            int s = P(vt, 0, 0);
            vt->cursor_style = s >= 5 ? CZ_VT_CURSOR_BAR : s >= 3 ? CZ_VT_CURSOR_UNDERLINE
                                                                  : CZ_VT_CURSOR_BLOCK;
            set_mode_bit(vt, CZ_VT_M_CURSOR_BLINK, s == 0 || (s & 1));
        }
        return;
    }
    if (inter == '!') {
        if (f == 'p')                                        /* DECSTR */
            soft_reset(vt);
        return;
    }
    if (inter == '$') {
        if (f == 'p') {                                      /* ANSI DECRQM */
            int m = P(vt, 0, 0);
            int st = m == 4 ? ((vt->modes & CZ_VT_M_INSERT) ? 1 : 2)
                   : m == 20 ? ((vt->modes & CZ_VT_M_NEWLINE) ? 1 : 2) : 0;
            replyf(vt, "\x1b[%d;%d$y", m, st);
        }
        return;
    }
    if (inter)
        return;

    switch (f) {
    case '@': insert_blanks(vt, n1); vt->wrapnext = false; break;          /* ICH */
    case 'A': {                                                             /* CUU */
        int lim = vt->cy >= vt->top ? vt->top : 0;
        move_to(vt, vt->cx, CZ_MAX(vt->cy - n1, lim));
        break;
    }
    case 'B': case 'e': {                                                   /* CUD, VPR */
        int lim = vt->cy <= vt->bot ? vt->bot : vt->rows - 1;
        move_to(vt, vt->cx, CZ_MIN(vt->cy + n1, lim));
        break;
    }
    case 'C': case 'a': move_to(vt, vt->cx + n1, vt->cy); break;            /* CUF, HPR */
    case 'D': move_to(vt, vt->cx - n1, vt->cy); break;                      /* CUB */
    case 'E': {                                                             /* CNL */
        int lim = vt->cy <= vt->bot ? vt->bot : vt->rows - 1;
        move_to(vt, 0, CZ_MIN(vt->cy + n1, lim));
        break;
    }
    case 'F': {                                                             /* CPL */
        int lim = vt->cy >= vt->top ? vt->top : 0;
        move_to(vt, 0, CZ_MAX(vt->cy - n1, lim));
        break;
    }
    case 'G': case '`': move_to(vt, n1 - 1, vt->cy); break;                 /* CHA, HPA */
    case 'H': case 'f': move_to_origin(vt, P(vt, 1, 1) - 1, n1 - 1); break; /* CUP, HVP */
    case 'I': tab_forward(vt, n1); break;                                   /* CHT */
    case 'J': erase_display(vt, P(vt, 0, 0)); break;                        /* ED */
    case 'K': erase_line(vt, P(vt, 0, 0)); break;                           /* EL */
    case 'L':                                                               /* IL */
        if (vt->cy >= vt->top && vt->cy <= vt->bot) {
            scroll_down(vt, vt->cy, vt->bot, n1);
            move_to(vt, 0, vt->cy);
        }
        break;
    case 'M':                                                               /* DL */
        if (vt->cy >= vt->top && vt->cy <= vt->bot) {
            scroll_up(vt, vt->cy, vt->bot, n1, false);
            move_to(vt, 0, vt->cy);
        }
        break;
    case 'P': delete_chars(vt, n1); vt->wrapnext = false; break;            /* DCH */
    case 'S': scroll_up(vt, vt->top, vt->bot, n1, true); break;             /* SU */
    case 'T':                                                               /* SD */
        if (vt->nparams <= 1)
            scroll_down(vt, vt->top, vt->bot, n1);
        break;
    case 'X': {                                                             /* ECH */
        cz_vt_cell_t *row = vt->screen[vt->cy];
        int e = CZ_MIN(vt->cx + n1, vt->cols);
        fix_wide(vt, row, vt->cx);
        if (e < vt->cols)
            fix_wide(vt, row, e);
        fill(row, vt->cx, e, blank(vt));
        vt->wrapnext = false;
        break;
    }
    case 'Z': tab_back(vt, n1); break;                                      /* CBT */
    case 'b':                                                               /* REP */
        if (vt->last_cp) {
            int n = CZ_MIN(n1, vt->cols * vt->rows);
            u32 c = vt->last_cp;
            u8 cs = vt->charset[vt->gl & 3];
            vt->charset[vt->gl & 3] = CS_ASCII;        /* last_cp is already translated */
            while (n-- > 0)
                put_char(vt, c);
            vt->charset[vt->gl & 3] = cs;
        }
        break;
    case 'c':                                                               /* DA */
        if (P(vt, 0, 0) == 0)
            reply(vt, "\x1b[?62;22c", 9);
        break;
    case 'd': move_to_origin(vt, vt->cx, n1 - 1); break;                    /* VPA */
    case 'g':                                                               /* TBC */
        if (P(vt, 0, 0) == 0)
            vt->tabs[vt->cx] = 0;
        else if (P(vt, 0, 0) == 3)
            memset(vt->tabs, 0, vt->cols);
        break;
    case 'h': case 'l':
        for (int i = 0; i < vt->nparams; i++)
            ansi_mode(vt, vt->params[i], f == 'h');
        break;
    case 'm': sgr(vt); break;
    case 'n':                                                               /* DSR */
        if (P(vt, 0, 0) == 5) {
            reply(vt, "\x1b[0n", 4);
        } else if (P(vt, 0, 0) == 6) {
            int y = vt->cy - ((vt->modes & CZ_VT_M_ORIGIN) ? vt->top : 0);
            replyf(vt, "\x1b[%d;%dR", y + 1, vt->cx + 1);
        }
        break;
    case 'r': {                                                             /* DECSTBM */
        int t = P(vt, 0, 1) - 1, b = P(vt, 1, vt->rows) - 1;
        b = CZ_MIN(b, vt->rows - 1);
        if (t < b) {
            vt->top = t;
            vt->bot = b;
            move_to_origin(vt, 0, 0);
        }
        break;
    }
    case 's': save_cursor(vt); break;                                       /* SCOSC */
    case 'u': restore_cursor(vt); break;                                    /* SCORC */
    case 't':                                                               /* XTWINOPS */
        switch (P(vt, 0, 0)) {
        case 14: replyf(vt, "\x1b[4;%d;%dt", vt->rows * 8, vt->cols * 6); break;
        case 16: reply(vt, "\x1b[6;8;6t", 8); break;
        case 18: replyf(vt, "\x1b[8;%d;%dt", vt->rows, vt->cols); break;
        default: break;
        }
        break;
    default: break;
    }
}

/* ---- ESC dispatch ----------------------------------------------------------- */
static void esc_dispatch(cz_vt_t *vt, u32 f)
{
    if (vt->ninter) {
        char i0 = vt->inter[0];
        if (i0 >= '(' && i0 <= '+') {
            u8 cs = f == '0' ? CS_DEC : f == 'A' ? CS_UK : CS_ASCII;
            vt->charset[i0 - '('] = cs;
        } else if (i0 == '#' && f == '8') {                 /* DECALN */
            cz_vt_cell_t c = { 'E', 0, vt->def_fg, vt->def_bg };
            for (int r = 0; r < vt->rows; r++)
                fill(vt->screen[r], 0, vt->cols, c);
            vt->top = 0;
            vt->bot = vt->rows - 1;
            vt->modes &= ~CZ_VT_M_ORIGIN;
            move_to(vt, 0, 0);
        }
        return;
    }
    switch (f) {
    case '7': save_cursor(vt); break;
    case '8': restore_cursor(vt); break;
    case 'D': linefeed(vt); vt->wrapnext = false; break;           /* IND */
    case 'E': vt->cx = 0; linefeed(vt); vt->wrapnext = false; break; /* NEL */
    case 'H': vt->tabs[vt->cx] = 1; break;                       /* HTS */
    case 'M': reverse_index(vt); vt->wrapnext = false; break;      /* RI */
    case 'c': cz_vt_reset(vt); break;                            /* RIS */
    case '=': vt->modes |= CZ_VT_M_APP_KEYPAD; break;            /* DECKPAM */
    case '>': vt->modes &= ~CZ_VT_M_APP_KEYPAD; break;           /* DECKPNM */
    case 'Z': reply(vt, "\x1b[?62;22c", 9); break;               /* DECID */
    default: break;
    }
}

/* ---- OSC ------------------------------------------------------------------------ */
#define CLIP_MAX (64 * 1024 / 3 * 4 + 64)     /* a full clipboard in base64 */

static void clip_drop(cz_vt_t *vt)
{
    free(vt->clip_buf);
    vt->clip_buf = NULL;
    vt->clip_len = vt->clip_cap = 0;
    vt->clip_bad = false;
}

static void clip_put(cz_vt_t *vt, char c)
{
    if (vt->clip_len == vt->clip_cap && !vt->clip_bad) {
        size_t nc = vt->clip_cap ? vt->clip_cap * 2 : 256;
        char *nb = nc <= 2 * CLIP_MAX && vt->clip_len < CLIP_MAX ? realloc(vt->clip_buf, nc) : NULL;
        if (nb) {
            vt->clip_buf = nb;
            vt->clip_cap = nc;
        } else {
            vt->clip_bad = true;
        }
    }
    if (!vt->clip_bad)
        vt->clip_buf[vt->clip_len++] = c;
}

/* "c;BASE64": decoded in place */
static void clip_dispatch(cz_vt_t *vt)
{
    size_t i = 0, o = 0, n = vt->clip_len;
    char *b = vt->clip_buf;
    u32 acc = 0;
    int bits = 0;
    while (i < n && b[i] != ';')
        i++;
    bool ok = vt->clip && !vt->clip_bad && i < n;
    for (i++; ok && i < n && b[i] != '='; i++) {
        char c = b[i];
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 :
                c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0)
            ok = false;                       /* also "?": a read, never answered */
        acc = acc << 6 | (u32)(v & 63);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            b[o++] = (char)(acc >> bits);
        }
    }
    if (ok && o)
        vt->clip(vt->clip_ctx, b, o);
    clip_drop(vt);
}

void cz_vt_set_clip(cz_vt_t *vt, cz_vt_clip_fn fn, void *ctx)
{
    vt->clip = fn;
    vt->clip_ctx = ctx;
}

static void osc_dispatch(cz_vt_t *vt)
{
    vt->osc[CZ_MIN(vt->osc_len, OSC_MAX - 1)] = 0;
    char *s = vt->osc;
    int cmd = 0;
    while (*s >= '0' && *s <= '9')
        cmd = cmd * 10 + (*s++ - '0');
    if (*s == ';')
        s++;
    else
        return;
    switch (cmd) {
    case 0: case 2:
        strncpy(vt->title, s, sizeof(vt->title) - 1);
        vt->title[sizeof(vt->title) - 1] = 0;
        break;
    case 10: case 11:
        if (s[0] == '?' && !s[1]) {
            u16 c = cmd == 10 ? vt->def_fg : vt->def_bg;
            int r = (c >> 11) * 255 / 31, g = ((c >> 5) & 63) * 255 / 63, b = (c & 31) * 255 / 31;
            replyf(vt, "\x1b]%d;rgb:%02x%02x/%02x%02x/%02x%02x\x1b\\", cmd, r, r, g, g, b, b);
        }
        break;
    case 52: clip_dispatch(vt); break;
    default: break;   /* 1 icon, 4 palette, 7 cwd, 8 hyperlink ... */
    }
}

static void osc_put(cz_vt_t *vt, u32 c)
{
    if (vt->clip && vt->osc_len == 3 && !memcmp(vt->osc, "52;", 3)) {
        clip_put(vt, c < 0x80 ? (char)c : '?');    /* may be long: a buffer of its own */
        return;
    }
    char tmp[4];
    int n;
    if (c < 0x80) { tmp[0] = (char)c; n = 1; }
    else if (c < 0x800) { tmp[0] = 0xC0 | (c >> 6); tmp[1] = 0x80 | (c & 0x3f); n = 2; }
    else if (c < 0x10000) { tmp[0] = 0xE0 | (c >> 12); tmp[1] = 0x80 | ((c >> 6) & 0x3f); tmp[2] = 0x80 | (c & 0x3f); n = 3; }
    else { tmp[0] = 0xF0 | (c >> 18); tmp[1] = 0x80 | ((c >> 12) & 0x3f); tmp[2] = 0x80 | ((c >> 6) & 0x3f); tmp[3] = 0x80 | (c & 0x3f); n = 4; }
    if (vt->osc_len + n < OSC_MAX) {
        memcpy(vt->osc + vt->osc_len, tmp, n);
        vt->osc_len += n;
    }
}

/* ---- state machine -------------------------------------------------------------- */
static void begin_seq(cz_vt_t *vt, int state)
{
    vt->state = state;
    vt->nparams = 0;
    vt->priv = 0;
    vt->ninter = 0;
    vt->osc_len = 0;
    if (vt->clip_buf || vt->clip_bad)
        clip_drop(vt);
}

static void execute(cz_vt_t *vt, u32 c)
{
    switch (c) {
    case 0x07: vt->bells++; break;
    case 0x08:
        if (vt->wrapnext)
            vt->wrapnext = false;
        if (vt->cx > 0)
            vt->cx--;
        break;
    case 0x09: tab_forward(vt, 1); break;
    case 0x0a: case 0x0b: case 0x0c:
        linefeed(vt);
        if (vt->modes & CZ_VT_M_NEWLINE)
            vt->cx = 0;
        vt->wrapnext = false;
        break;
    case 0x0d: vt->cx = 0; vt->wrapnext = false; break;
    case 0x0e: vt->gl = 1; break;    /* SO */
    case 0x0f: vt->gl = 0; break;    /* SI */
    default: break;
    }
}

static void c1(cz_vt_t *vt, u32 c)
{
    switch (c) {
    case 0x84: linefeed(vt); vt->wrapnext = false; break;
    case 0x85: vt->cx = 0; linefeed(vt); vt->wrapnext = false; break;
    case 0x88: vt->tabs[vt->cx] = 1; break;
    case 0x8d: reverse_index(vt); vt->wrapnext = false; break;
    case 0x90: case 0x98: case 0x9e: case 0x9f: begin_seq(vt, ST_STR); return;
    case 0x9b: begin_seq(vt, ST_CSI); return;
    case 0x9d: begin_seq(vt, ST_OSC); return;
    default: break;
    }
    vt->state = ST_GROUND;
}

static void param_digit(cz_vt_t *vt, int d)
{
    if (vt->nparams == 0) {
        vt->nparams = 1;
        vt->params[0] = 0;
        vt->subp[0] = 0;
    }
    int *p = &vt->params[vt->nparams - 1];
    if (*p < PARAM_MAX)
        *p = *p * 10 + d;
    if (*p > PARAM_MAX)
        *p = PARAM_MAX;
}

static void param_sep(cz_vt_t *vt, bool colon)
{
    if (vt->nparams == 0) {
        vt->nparams = 1;
        vt->params[0] = 0;
        vt->subp[0] = 0;
    }
    if (vt->nparams < MAX_PARAMS) {
        vt->params[vt->nparams] = 0;
        vt->subp[vt->nparams] = colon;
        vt->nparams++;
    }
}

static void input(cz_vt_t *vt, u32 c)
{
    /* string states consume (almost) everything */
    switch (vt->state) {
    case ST_OSC:
        if (c == 0x07 || c == 0x9c) {
            osc_dispatch(vt);
            vt->state = ST_GROUND;
        } else if (c == 0x1b) {
            vt->state = ST_OSC_ESC;
        } else if (c == 0x18 || c == 0x1a) {
            vt->state = ST_GROUND;
        } else if (c >= 0x20) {
            osc_put(vt, c);
        }
        return;
    case ST_OSC_ESC:
        osc_dispatch(vt);
        if (c == '\\') {
            vt->state = ST_GROUND;
            return;
        }
        begin_seq(vt, ST_ESC);
        break;           /* process c as the byte after ESC */
    case ST_STR:
        if (c == 0x1b)
            vt->state = ST_STR_ESC;
        else if (c == 0x9c || c == 0x18 || c == 0x1a)
            vt->state = ST_GROUND;
        return;
    case ST_STR_ESC:
        if (c == '\\') {
            vt->state = ST_GROUND;
            return;
        }
        if (c == 0x1b)
            return;
        begin_seq(vt, ST_ESC);
        break;
    default:
        break;
    }

    if (c < 0x20) {
        if (c == 0x1b)
            begin_seq(vt, ST_ESC);
        else if (c == 0x18 || c == 0x1a)
            vt->state = ST_GROUND;
        else
            execute(vt, c);
        return;
    }
    if (c == 0x7f)
        return;
    if (c >= 0x80 && c < 0xa0) {
        c1(vt, c);
        return;
    }

    switch (vt->state) {
    case ST_GROUND:
        put_char(vt, c);
        break;
    case ST_ESC:
        if (c >= 0x20 && c <= 0x2f) {
            vt->inter[0] = (char)c;
            vt->ninter = 1;
            vt->state = ST_ESC_INT;
        } else if (c == '[') {
            begin_seq(vt, ST_CSI);
        } else if (c == ']') {
            begin_seq(vt, ST_OSC);
        } else if (c == 'P' || c == 'X' || c == '^' || c == '_') {
            begin_seq(vt, ST_STR);
        } else {
            vt->state = ST_GROUND;
            if (c < 0x7f)
                esc_dispatch(vt, c);
        }
        break;
    case ST_ESC_INT:
        if (c >= 0x20 && c <= 0x2f) {
            if (vt->ninter < 2)
                vt->inter[vt->ninter++] = (char)c;
        } else {
            vt->state = ST_GROUND;
            if (c >= 0x30 && c < 0x7f)
                esc_dispatch(vt, c);
        }
        break;
    case ST_CSI:
        if (c >= '0' && c <= '9') {
            param_digit(vt, c - '0');
        } else if (c == ';' || c == ':') {
            param_sep(vt, c == ':');
        } else if (c >= 0x3c && c <= 0x3f) {
            if (vt->nparams == 0 && !vt->priv)
                vt->priv = (char)c;
            else
                vt->state = ST_CSI_IGNORE;
        } else if (c >= 0x20 && c <= 0x2f) {
            vt->inter[0] = (char)c;
            vt->ninter = 1;
            vt->state = ST_CSI_INT;
        } else if (c >= 0x40 && c <= 0x7e) {
            vt->state = ST_GROUND;
            csi_dispatch(vt, c);
        } else {
            vt->state = ST_CSI_IGNORE;
        }
        break;
    case ST_CSI_INT:
        if (c >= 0x20 && c <= 0x2f) {
            if (vt->ninter < 2)
                vt->inter[vt->ninter++] = (char)c;
        } else if (c >= 0x40 && c <= 0x7e) {
            vt->state = ST_GROUND;
            csi_dispatch(vt, c);
        } else {
            vt->state = ST_CSI_IGNORE;
        }
        break;
    case ST_CSI_IGNORE:
        if (c >= 0x40 && c <= 0x7e)
            vt->state = ST_GROUND;
        break;
    default:
        vt->state = ST_GROUND;
        break;
    }
}

void cz_vt_feed(cz_vt_t *vt, const void *data, size_t n)
{
    const u8 *p = data;
    if (!vt || !n)
        return;
    vt->gen++;
    for (size_t i = 0; i < n; i++) {
        u8 b = p[i];
        if (vt->uneed) {
            if ((b & 0xC0) == 0x80) {
                vt->ucp = (vt->ucp << 6) | (b & 0x3f);
                if (--vt->uneed == 0) {
                    u32 c = vt->ucp;
                    if (c < vt->umin || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
                        c = 0xFFFD;
                    input(vt, c);
                }
                continue;
            }
            vt->uneed = 0;
            input(vt, 0xFFFD);
        }
        if (b < 0x80) {
            /* fast path for printable ASCII in ground state */
            if (vt->state == ST_GROUND && b >= 0x20 && b < 0x7f)
                put_char(vt, b);
            else
                input(vt, b);
        } else if ((b & 0xE0) == 0xC0) {
            vt->ucp = b & 0x1f; vt->uneed = 1; vt->umin = 0x80;
        } else if ((b & 0xF0) == 0xE0) {
            vt->ucp = b & 0x0f; vt->uneed = 2; vt->umin = 0x800;
        } else if ((b & 0xF8) == 0xF0) {
            vt->ucp = b & 0x07; vt->uneed = 3; vt->umin = 0x10000;
        } else {
            input(vt, 0xFFFD);
        }
    }
}

/* ---- accessors -------------------------------------------------------------------- */
void cz_vt_set_reply(cz_vt_t *vt, cz_vt_reply_fn fn, void *ctx)
{
    vt->reply = fn;
    vt->reply_ctx = ctx;
}

void cz_vt_set_colors(cz_vt_t *vt, u16 fg, u16 bg)
{
    /* recolour cells that use the old defaults */
    for (int g = 0; g < 2; g++) {
        cz_vt_cell_t **rows = g ? vt->alt_rows : vt->main_rows;
        for (int r = 0; r < vt->rows; r++)
            for (int x = 0; x < vt->cols; x++) {
                if (rows[r][x].fg == vt->def_fg)
                    rows[r][x].fg = fg;
                if (rows[r][x].bg == vt->def_bg)
                    rows[r][x].bg = bg;
            }
    }
    vt->def_fg = fg;
    vt->def_bg = bg;
    vt->gen++;
}

void cz_vt_get_colors(cz_vt_t *vt, u16 *fg, u16 *bg)
{
    if (fg)
        *fg = vt->def_fg;
    if (bg)
        *bg = vt->def_bg;
}

void cz_vt_size(cz_vt_t *vt, int *cols, int *rows)
{
    if (cols)
        *cols = vt->cols;
    if (rows)
        *rows = vt->rows;
}

const cz_vt_cell_t *cz_vt_row(cz_vt_t *vt, int row)
{
    return vt->screen[CZ_CLAMP(row, 0, vt->rows - 1)];
}

const cz_vt_cell_t *cz_vt_view_row(cz_vt_t *vt, int offset, int row)
{
    if (on_alt(vt) || offset <= 0)
        return cz_vt_row(vt, row);
    offset = CZ_MIN(offset, vt->sb_count);
    int idx = row - offset;
    if (idx >= 0)
        return vt->screen[CZ_MIN(idx, vt->rows - 1)];
    int k = -idx;                      /* 1 = newest scrollback line */
    int slot = (vt->sb_head - k + vt->sb_max) % vt->sb_max;
    return vt->sb + (size_t)slot * vt->sb_cols;
}

int cz_vt_scrollback_count(cz_vt_t *vt) { return on_alt(vt) ? 0 : vt->sb_count; }

void cz_vt_clear_scrollback(cz_vt_t *vt)
{
    vt->sb_count = 0;
    vt->sb_head = 0;
    vt->gen++;
}

void cz_vt_cursor(cz_vt_t *vt, int *col, int *row)
{
    if (col)
        *col = vt->cx;
    if (row)
        *row = vt->cy;
}

int  cz_vt_cursor_style(cz_vt_t *vt) { return vt->cursor_style; }
u32  cz_vt_modes(cz_vt_t *vt) { return vt->modes; }
const char *cz_vt_title(cz_vt_t *vt) { return vt->title; }
u32  cz_vt_generation(cz_vt_t *vt) { return vt->gen; }
u32  cz_vt_bell_count(cz_vt_t *vt) { return vt->bells; }
u32  cz_vt_scrolled_lines(cz_vt_t *vt) { return vt->scrolled; }

size_t cz_vt_row_text(cz_vt_t *vt, int row, char *out, size_t outlen)
{
    if (!outlen)
        return 0;
    const cz_vt_cell_t *r = cz_vt_row(vt, row);
    size_t n = 0, keep = 0;
    for (int x = 0; x < vt->cols; x++) {
        if (r[x].attr & CZ_VT_A_WIDE_CONT)
            continue;
        u32 c = r[x].cp ? r[x].cp : ' ';
        char tmp[4];
        int l;
        if (c < 0x80) { tmp[0] = (char)c; l = 1; }
        else if (c < 0x800) { tmp[0] = 0xC0 | (c >> 6); tmp[1] = 0x80 | (c & 0x3f); l = 2; }
        else if (c < 0x10000) { tmp[0] = 0xE0 | (c >> 12); tmp[1] = 0x80 | ((c >> 6) & 0x3f); tmp[2] = 0x80 | (c & 0x3f); l = 3; }
        else { tmp[0] = 0xF0 | (c >> 18); tmp[1] = 0x80 | ((c >> 12) & 0x3f); tmp[2] = 0x80 | ((c >> 6) & 0x3f); tmp[3] = 0x80 | (c & 0x3f); l = 4; }
        if (n + l >= outlen)
            break;
        memcpy(out + n, tmp, l);
        n += l;
        if (c != ' ')
            keep = n;
    }
    out[keep] = 0;
    return keep;
}
