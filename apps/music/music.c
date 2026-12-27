/* Music app: library browser (rooted at /sd/music) + now-playing screen with
 * spectrum visualiser.  Playback itself lives in services/player, so music
 * keeps playing when this app is closed or the display sleeps.
 *
 * Keys (both screens): Space play/pause, n/p next/prev, s shuffle, r repeat,
 * +/- volume, Tab switch screen, Esc back (quit at the library root).
 * Library: Up/Down select, Enter/Right open or play, Left/Backspace parent.
 * Now playing: Left/Right seek -/+10 s, Up/Down volume, Enter play/pause.
 */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/music_codec.h>
#include <cz/music_player.h>
#include <cz/tty.h>
#include <cz/image.h>

#define W        CZ_LCD_WIDTH
#define Y0       CZ_UI_APP_Y
#define HDR_H    18
#define ROW_H    19
#define LIST_Y   (Y0 + HDR_H + 1)
#define MINI_H   20
#define MAX_ENTS 1024

/* now playing layout */
#define ART_X    8
#define ART_Y    (Y0 + 6)
#define ART_S    56
#define TXT_X    (ART_X + ART_S + 10)
#define VIS_X    10
#define VIS_Y    (Y0 + 67)
#define VIS_H    42
#define VIS_BW   15
#define VIS_GAP  4
#define SEG_H    3
#define PROG_Y   (Y0 + 115)
#define BOT_Y    (Y0 + 132)

enum { SCR_BROWSE, SCR_NOW };
#define SCROLL_PASSES 2
#define SCROLL_TICK   50
#define SCROLL_HOLD   16                    /* ticks before each pass */

typedef struct { char *name; bool dir, list; int count; } ent_t;  /* list: an .m3u playlist; count: things in a folder, -1 = not looked yet */

typedef struct {
    int    screen;
    char   root[64];
    char   cwd[256];
    ent_t *ents;
    int    n;
    bool   playall;              /* row 0 = "Play all" */
    char   fmt[8];               /* the format all tracks here have ("" = mixed: each row shows its own) */
    /* the selected name, when too long, scrolls through SCROLL_PASSES times and rests */
    int    sc_idx, sc_off, sc_span, sc_hold, sc_pass;   /* sc_span 0 = it fits */
    int    sel, top;
    struct { int sel, top; } stack[16];
    int    depth;
    /* colours */
    cz_color_t bg, panel, fg, dim, accent, sel_bg, sel_fg, border;
    /* now playing cache */
    char   d_path[256];
    int    d_state, d_index, d_count, d_vol;
    bool   d_shuffle, d_repeat;
    u32    d_sec, d_dur, d_prog;
    bool   d_mini;
    u8     bars[16], peaks[16];
    u64    peak_t[16];
    int    marquee, marquee_hold;
    int    tick;
    /* cover art (cz_player_cover), decoded at the screen's scale */
    char   art_for[256];         /* track the cover was looked up for */
    u32    art_hash;             /* of the image file + scale; 0 = none */
    u16   *art_px;               /* (ART_S*art_scale)^2 RGB565, NULL = gradient */
    int    art_scale;
} app_t;

/* the cover art needs the player's cz_player_cover and lib/image (both optional) */
extern int cz_player_cover(const char *track, void **data, size_t *len, char *src, size_t srclen) __attribute__((weak));
extern int cz_image_decode_fit(const void *data, size_t len, int max_w, int max_h, bool upscale, u16 bg,
                               cz_image_t *out) __attribute__((weak));
#define AK_HAVE_COVER (cz_player_cover && cz_image_decode_fit)

/* ======================= helpers ============================================ */
static void fmt_time(char *out, size_t n, u32 ms)
{
    u32 s = ms / 1000;
    if (s >= 3600)
        snprintf(out, n, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else
        snprintf(out, n, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static bool is_playing_path(const char *dir, const char *name, const char *playing)
{
    size_t dl = strlen(dir);
    return !strncmp(playing, dir, dl) && playing[dl] == '/' && !strcmp(playing + dl + 1, name);
}

/* Draw a pixel-art icon given as strings ('#' = on). */
static void icon(int x, int y, const char *const *rows, int h, cz_color_t c)
{
    for (int r = 0; r < h; r++) {
        const char *s = rows[r];
        for (int i = 0; s[i];) {
            if (s[i] != '#') { i++; continue; }
            int j = i;
            while (s[j] == '#') j++;
            cz_gfx_hline(x + i, y + r, j - i, c);
            i = j;
        }
    }
}

static const char *const ic_play[] = {
    "#.......", "###.....", "#####...", "#######.", "########", "#######.", "#####...", "###.....", "#.......",
};
static const char *const ic_pause[] = {
    "###..###", "###..###", "###..###", "###..###", "###..###", "###..###", "###..###", "###..###", "###..###",
};
static const char *const ic_stop[] = {
    "########", "########", "########", "########", "########", "########", "########", "########", "########",
};
static const char *const ic_shuffle[] = {
    "..........#..", "###.....######", "...#...#...#..", "....#.#.......", ".....#........",
    "....#.#.......", "...#...#...#..", "###.....######", "..........#..",
};
static const char *const ic_repeat[] = {
    "........#....", ".#########...", "#.......#....", "#............", "#...........#",
    "............#", "....#.......#", "...#########.", "....#........",
};
static const char *const ic_note[] = {
    ".....######", ".....######", ".....#....#", ".....#....#", ".....#....#", ".....#....#",
    "..###....##", ".####..####", ".####..####", "..##....##.",
};
static const char *const ic_folder[] = {
    "#####.......", "######......", "############", "############", "############",
    "############", "############", "############", "############",
};
static const char *const ic_list[] = {
    "##.#######", "##.#######", "..........", "##.#######", "##.#######", "..........",
    "##.#######", "##.#######", "..........",
};
static const char *const ic_speaker[] = {
    "....#..", "...##..", "####...", "####.#.", "####.#.", "####...", "...##..", "....#..",
};

/* ======================= directory model ===================================== */
static void free_ents(app_t *a)
{
    for (int i = 0; i < a->n; i++)
        free(a->ents[i].name);
    free(a->ents);
    a->ents = NULL;
    a->n = 0;
}

static int ent_cmp(const void *x, const void *y)
{
    const ent_t *p = x, *q = y;
    if (p->dir != q->dir)
        return p->dir ? -1 : 1;
    if (p->list != q->list)                    /* folders, playlists, tracks */
        return p->list ? -1 : 1;
    return cz_player_namecmp(p->name, q->name);
}

/* "mp3" of a file name in capitals */
static void ext_of(const char *name, char out[8])
{
    const char *dot = strrchr(name, '.');
    int i = 0;
    if (dot && dot != name)
        for (; dot[1 + i] && i < 5; i++)
            out[i] = (char)(dot[1 + i] >= 'a' && dot[1 + i] <= 'z' ? dot[1 + i] - 32 : dot[1 + i]);
    out[i] = 0;
}

static bool shown(const cz_dirent_t *de)
{
    return de->name[0] != '.' && (de->is_dir || cz_player_is_playlist(de->name) || cz_decoder_supported(de->name));
}

/* what the browser would list in a folder */
static int count_dir(const char *cwd, const char *name)
{
    char p[256];
    cz_dir_t *d;
    if (snprintf(p, sizeof(p), "%s/%s", cwd, name) >= (int)sizeof(p) || cz_opendir(p, &d) < 0)
        return 0;
    int n = 0;
    cz_dirent_t de;
    while (n < MAX_ENTS && cz_readdir(d, &de) > 0)
        n += shown(&de);
    cz_closedir(d);
    return n;
}

static int rows_total(const app_t *a) { return a->n + (a->playall ? 1 : 0); }

static void load_dir(app_t *a, const char *playing)
{
    free_ents(a);
    a->sel = a->top = 0;
    cz_dir_t *d;
    if (cz_opendir(a->cwd, &d) < 0) {
        a->playall = false;
        return;
    }
    int cap = 0;
    cz_dirent_t de;
    while (a->n < MAX_ENTS && cz_readdir(d, &de) > 0) {
        if (!shown(&de))
            continue;
        bool list = !de.is_dir && cz_player_is_playlist(de.name);
        if (a->n == cap) {
            cap = cap ? cap * 2 : 32;
            ent_t *ne = realloc(a->ents, sizeof(ent_t) * (size_t)cap);
            if (!ne)
                break;
            a->ents = ne;
        }
        a->ents[a->n].name = strdup(de.name);
        a->ents[a->n].dir = de.is_dir;
        a->ents[a->n].list = list;
        a->ents[a->n].count = -1;
        if (a->ents[a->n].name)
            a->n++;
    }
    cz_closedir(d);
    qsort(a->ents, (size_t)a->n, sizeof(ent_t), ent_cmp);
    a->playall = false;                        /* "Play all": only with tracks or folders */
    for (int i = 0; i < a->n; i++)
        a->playall |= !a->ents[i].list;
    a->fmt[0] = 0;
    for (int i = 0, first = 1; i < a->n; i++) {
        if (a->ents[i].dir || a->ents[i].list)
            continue;
        char x[8];
        ext_of(a->ents[i].name, x);
        if (first)
            strlcpy(a->fmt, x, sizeof(a->fmt));
        else if (strcmp(x, a->fmt))
            a->fmt[0] = 0;
        if (!a->fmt[0])
            break;
        first = 0;
    }
    a->sc_idx = -1;
    /* the title bar names the folder this one is in; the header has its own name */
    char up[96] = "Music";
    if (strcmp(a->cwd, a->root)) {
        char tmp[256];
        strlcpy(tmp, a->cwd, sizeof(tmp));
        char *s = strrchr(tmp, '/');
        if (s)
            *s = 0;
        if (strcmp(tmp, a->root))
            strlcpy(up, base_name(tmp), sizeof(up));
    }
    cz_ui_set_title(up);
    /* preselect the playing track */
    if (playing && playing[0])
        for (int i = 0; i < a->n; i++)
            if (!a->ents[i].dir && is_playing_path(a->cwd, a->ents[i].name, playing))
                a->sel = i + (a->playall ? 1 : 0);
}

static int list_rows(const app_t *a)
{
    return (a->d_mini ? CZ_LCD_HEIGHT - MINI_H - LIST_Y : CZ_LCD_HEIGHT - LIST_Y) / ROW_H;
}

static void clamp_scroll(app_t *a)
{
    int total = rows_total(a), rows = list_rows(a);
    if (a->sel >= total) a->sel = total - 1;
    if (a->sel < 0) a->sel = 0;
    if (a->sel < a->top) a->top = a->sel;
    if (a->sel >= a->top + rows) a->top = a->sel - rows + 1;
    if (a->top > total - rows) a->top = total - rows;
    if (a->top < 0) a->top = 0;
}

/* ======================= colours ============================================== */
static void load_theme(app_t *a)
{
    const cz_theme_t *t = cz_theme();
    a->bg = t->bg;
    a->fg = t->fg;
    a->dim = t->dim;
    a->accent = t->accent;
    a->sel_bg = t->sel_bg;
    a->sel_fg = t->sel_fg;
    a->panel = t->panel ? t->panel : cz_color_blend(t->fg, t->bg, 24);
    a->border = t->border ? t->border : cz_color_blend(t->fg, t->bg, 60);
}

/* ======================= browser ============================================== */
static void draw_header(app_t *a)
{
    cz_gfx_fill_rect(0, Y0, W, HDR_H, a->panel);
    cz_gfx_hline(0, Y0 + HDR_H, W, a->border);
    icon(6, Y0 + 5, ic_folder, 9, a->accent);
    char title[96];
    if (!strcmp(a->cwd, a->root))
        strlcpy(title, "Music", sizeof(title));
    else
        strlcpy(title, base_name(a->cwd), sizeof(title));
    char cnt[32];
    int nf = 0, nd = 0;
    for (int i = 0; i < a->n; i++) {
        nf += !a->ents[i].dir && !a->ents[i].list;
        nd += a->ents[i].dir;
    }
    if (nf && a->fmt[0])
        snprintf(cnt, sizeof(cnt), "%d %s", nf, a->fmt);
    else if (nf || !nd)
        snprintf(cnt, sizeof(cnt), "%d track%s", nf, nf == 1 ? "" : "s");
    else
        snprintf(cnt, sizeof(cnt), "%d folder%s", nd, nd == 1 ? "" : "s");
    int cw = cz_gfx_text_width(cnt, &cz_font_6x8);
    cz_gfx_text_right(W - 6, Y0 + 6, cnt, &cz_font_6x8, a->dim, a->dim);
    cz_gfx_text_fit(22, Y0 + 1, title, W - 22 - cw - 14, &cz_font_8x16, a->fg, a->fg);
}

/* A name in w pixels.  The selected one, when it is longer, shows the part it has scrolled to. */
static void draw_name(app_t *a, bool sel, int x, int y, int w, const char *name, cz_color_t fg, cz_color_t bg)
{
    int tw = sel ? cz_gfx_text_width(name, &cz_font_8x16) : 0;
    if (sel)
        a->sc_span = tw > w ? tw + 40 : 0;
    if (!sel || !a->sc_span || a->sc_off == 0) {
        cz_gfx_text_fit(x, y, name, w, &cz_font_8x16, fg, bg);
        return;
    }
    cz_rect_t clip = cz_rect_xywh(x, y, w, 16);
    cz_gfx_set_clip(&clip);
    cz_gfx_text(x - a->sc_off, y, name, &cz_font_8x16, fg, bg);
    cz_gfx_text(x - a->sc_off + a->sc_span, y, name, &cz_font_8x16, fg, bg);
    cz_gfx_set_clip(NULL);
}

static void draw_row(app_t *a, int row, int idx, const char *playing)
{
    int y = LIST_Y + row * ROW_H;
    bool sel = idx == a->sel;
    cz_color_t bg = a->bg, fg = a->fg, dim = a->dim;
    cz_gfx_fill_rect(0, y, W - 4, ROW_H, a->bg);
    if (sel) {
        cz_gfx_round_rect(3, y + 1, W - 10, ROW_H - 2, 4, a->sel_bg, true);
        bg = a->sel_bg;
        fg = a->sel_fg;
        dim = cz_color_blend(a->sel_fg, a->sel_bg, 170);
    }
    int ty = y + (ROW_H - 16) / 2;
    if (a->playall && idx == 0) {
        icon(9, y + 5, ic_play, 9, sel ? fg : a->accent);
        cz_gfx_text(24, ty, "Play all", &cz_font_8x16, sel ? fg : a->accent, bg);
        return;
    }
    ent_t *e = &a->ents[idx - (a->playall ? 1 : 0)];
    char name[256];
    strlcpy(name, e->name, sizeof(name));
    int right = W - 12;
    if (e->dir) {
        /* the folder the playing track is in, at any depth */
        size_t cl = strlen(a->cwd), nl = strlen(e->name);
        bool now = playing && !strncmp(playing, a->cwd, cl) && playing[cl] == '/' &&
                   !strncmp(playing + cl + 1, e->name, nl) && playing[cl + 1 + nl] == '/';
        if (e->count < 0)
            e->count = count_dir(a->cwd, e->name);
        icon(7, y + 5, ic_folder, 9, sel ? fg : e->count ? a->accent : a->dim);
        cz_gfx_text_right(right, ty, ">", &cz_font_8x16, dim, bg);
        right -= 12;
        char cnt[12];
        if (e->count)
            snprintf(cnt, sizeof(cnt), "%d", e->count);
        else
            strlcpy(cnt, "empty", sizeof(cnt));
        right -= cz_gfx_text_width(cnt, &cz_font_6x8);
        cz_gfx_text(right, y + 6, cnt, &cz_font_6x8, dim, dim);
        right -= 6;
        if (now) {
            icon(right - 8, y + 5, ic_speaker, 8, sel ? fg : a->accent);
            right -= 14;
        }
        if (!sel)
            fg = now ? a->accent : e->count ? a->fg : a->dim;
    } else {
        bool now = playing && is_playing_path(a->cwd, e->name, playing);
        char *dot = strrchr(name, '.');
        char ext[8];
        ext_of(name, ext);
        if (dot && dot != name)
            *dot = 0;
        if (now)
            icon(8, y + 5, ic_speaker, 8, sel ? fg : a->accent);
        else if (e->list)
            icon(8, y + 5, ic_list, 9, sel ? fg : a->accent);
        else
            icon(7, y + 4, ic_note, 10, sel ? dim : a->dim);
        if (e->list || !a->fmt[0]) {           /* one format for all: the header says it */
            int ew = cz_gfx_text_width(ext, &cz_font_5x7) + 6;
            cz_gfx_round_rect(right - ew, y + 4, ew, 11, 3, sel ? cz_color_blend(a->sel_fg, a->sel_bg, 60) : a->panel, true);
            cz_gfx_text(right - ew + 3, y + 6, ext, &cz_font_5x7, dim, dim);
            right -= ew + 6;
        }
        if (now && !sel)
            fg = a->accent;
    }
    draw_name(a, sel, 24, ty, right - 24, name, fg, bg);
}

static void draw_list(app_t *a, const char *playing)
{
    int rows = list_rows(a), total = rows_total(a);
    int h = rows * ROW_H;
    cz_gfx_fill_rect(0, LIST_Y, W, (a->d_mini ? CZ_LCD_HEIGHT - MINI_H : CZ_LCD_HEIGHT) - LIST_Y, a->bg);
    if (total == 0) {
        cz_gfx_text_center(LIST_Y + 34, "No music here", &cz_font_8x16, a->fg, a->fg);
        char hint[80];
        snprintf(hint, sizeof(hint), "Copy %s files to", "MP3/FLAC/M4A/OGG/OPUS/WAV");
        cz_gfx_text_center(LIST_Y + 58, hint, &cz_font_6x8, a->dim, a->dim);
        cz_gfx_text_center(LIST_Y + 70, a->root, &cz_font_6x8, a->accent, a->accent);
        return;
    }
    for (int r = 0; r < rows && a->top + r < total; r++)
        draw_row(a, r, a->top + r, playing);
    if (total > rows) {      /* scrollbar */
        int th = CZ_MAX(10, h * rows / total);
        int ty = LIST_Y + (h - th) * a->top / (total - rows);
        cz_gfx_fill_rect(W - 3, LIST_Y, 2, h, a->panel);
        cz_gfx_fill_rect(W - 3, ty, 2, th, a->dim);
    }
}

static void draw_mini(app_t *a, const cz_player_status_t *st)
{
    int y = CZ_LCD_HEIGHT - MINI_H;
    cz_gfx_fill_rect(0, y, W, MINI_H, a->panel);
    int pw = st->duration_ms ? (int)((u64)W * st->position_ms / st->duration_ms) : 0;
    cz_gfx_fill_rect(0, y, W, 2, a->border);
    cz_gfx_fill_rect(0, y, CZ_CLAMP(pw, 0, W), 2, a->accent);
    const char *const *ic = st->state == CZ_PLAYER_PLAYING ? ic_play : st->state == CZ_PLAYER_PAUSED ? ic_pause : ic_stop;
    icon(7, y + 7, ic, 9, st->state == CZ_PLAYER_PLAYING ? a->accent : a->dim);
    char tm[16];
    fmt_time(tm, sizeof(tm), st->position_ms);
    int tx = cz_gfx_text_right(W - 6, y + 8, tm, &cz_font_6x8, a->dim, a->dim);
    char line[200];
    snprintf(line, sizeof(line), "%s%s%s", st->title, st->artist[0] ? "  \xc2\xb7  " : "", st->artist);
    cz_gfx_text_fit(22, y + 8, line, tx - 22 - 8, &cz_font_6x8, a->fg, a->fg);
    a->d_sec = st->position_ms / 1000;
    a->d_state = st->state;
}

static void draw_browser(app_t *a)
{
    cz_player_status_t st;
    cz_player_status(&st);
    a->d_mini = st.path[0] != 0;
    clamp_scroll(a);
    if (a->sc_idx != a->sel) {                 /* another row: its name starts from the beginning */
        a->sc_idx = a->sel;
        a->sc_off = a->sc_pass = a->sc_span = 0;
        a->sc_hold = SCROLL_HOLD;
    }
    draw_header(a);
    draw_list(a, st.path);
    if (a->d_mini)
        draw_mini(a, &st);
    strlcpy(a->d_path, st.path, sizeof(a->d_path));
    cz_gfx_present();
}

/* ======================= now playing ========================================== */
static u32 hash(const char *s)
{
    u32 h = 2166136261u;
    while (*s)
        h = (h ^ (u8)*s++) * 16777619u;
    return h;
}

static u32 fnv(const u8 *p, size_t n)
{
    u32 h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static void art_drop(app_t *a)
{
    free(a->art_px);
    a->art_px = NULL;
    a->art_hash = 0;
}

/* Look up and decode the cover of path (the same picture as the previous
 * track's is not decoded again). */
static void load_cover(app_t *a, const char *path)
{
    strlcpy(a->art_for, path, sizeof(a->art_for));
    int scale = cz_gfx_scale_of(cz_gfx());
    void *data = NULL;
    size_t len = 0;
    if (!AK_HAVE_COVER || cz_player_cover(path, &data, &len, NULL, 0) < 0) {
        art_drop(a);
        return;
    }
    u32 h = (fnv(data, len) ^ (u32)scale) | 1;
    if (h == a->art_hash && a->art_px) {
        free(data);
        return;
    }
    art_drop(a);
    int S = ART_S * scale;
    cz_image_t img;
    if (cz_image_decode_fit(data, len, S, S, true, a->bg, &img) == 0) {
        u16 *sq = malloc(sizeof(u16) * (size_t)S * (size_t)S);
        if (sq) {
            for (int i = 0; i < S * S; i++)
                sq[i] = a->bg;
            int ox = (S - img.w) / 2, oy = (S - img.h) / 2;
            for (int y = 0; y < img.h; y++)
                memcpy(sq + (size_t)(oy + y) * (size_t)S + ox, img.px + (size_t)y * (size_t)img.w,
                       sizeof(u16) * (size_t)img.w);
            a->art_px = sq;
            a->art_scale = scale;
            a->art_hash = h;
        }
        cz_image_free(&img);
    } else {
        CZ_LOGD("music", "cover of %s: %s", path, cz_image_error());
    }
    free(data);
}

static void art_corners(app_t *a)
{
    static const u8 corner[5] = { 5, 3, 2, 1, 1 };
    for (int i = 0; i < 5; i++) {
        cz_gfx_hline(ART_X, ART_Y + i, corner[i], a->bg);
        cz_gfx_hline(ART_X + ART_S - corner[i], ART_Y + i, corner[i], a->bg);
        cz_gfx_hline(ART_X, ART_Y + ART_S - 1 - i, corner[i], a->bg);
        cz_gfx_hline(ART_X + ART_S - corner[i], ART_Y + ART_S - 1 - i, corner[i], a->bg);
    }
}

static void draw_art(app_t *a, const cz_player_status_t *st)
{
    if (a->art_px && a->art_scale == cz_gfx_scale_of(cz_gfx()) && !strcmp(a->art_for, st->path)) {
        cz_gfx_t src;
        cz_gfx_surface_init_scaled(&src, a->art_px, ART_S, ART_S, a->art_scale);
        cz_rect_t r = cz_rect_xywh(0, 0, ART_S, ART_S);
        cz_gfx_copy(cz_gfx(), ART_X, ART_Y, &src, &r);
        art_corners(a);
        return;
    }
    static const cz_color_t grad[][2] = {
        { CZ_RGB(255, 94, 98), CZ_RGB(120, 40, 160) },  { CZ_RGB(40, 200, 255), CZ_RGB(40, 60, 170) },
        { CZ_RGB(255, 190, 60), CZ_RGB(220, 60, 90) },  { CZ_RGB(70, 230, 160), CZ_RGB(20, 110, 140) },
        { CZ_RGB(190, 120, 255), CZ_RGB(60, 40, 140) }, { CZ_RGB(255, 140, 200), CZ_RGB(90, 60, 200) },
        { CZ_RGB(120, 220, 90), CZ_RGB(30, 120, 80) },  { CZ_RGB(255, 120, 50), CZ_RGB(140, 30, 50) },
    };
    u32 h = hash(st->album[0] ? st->album : st->title[0] ? st->title : st->path);
    const cz_color_t *g = grad[h % CZ_ARRAY_SIZE(grad)];
    cz_gfx_fill_rect(ART_X, ART_Y, ART_S, ART_S, a->bg);
    cz_gfx_fill_gradient(ART_X, ART_Y, ART_S, ART_S, g[0], g[1]);
    art_corners(a);                                    /* rounded corners (r = 5) */
    /* beamed eighth notes */
    cz_color_t c = cz_color_blend(CZ_WHITE, g[1], 215);
    int cx = ART_X + 17, cy = ART_Y + 39;
    cz_gfx_circle(cx, cy, 6, c, true);
    cz_gfx_circle(cx + 22, cy - 4, 6, c, true);
    cz_gfx_fill_rect(cx + 4, cy - 26, 3, 26, c);
    cz_gfx_fill_rect(cx + 26, cy - 30, 3, 26, c);
    cz_gfx_line_w(cx + 4, cy - 26, cx + 28, cy - 30, 5, c);
}

static void draw_title(app_t *a, const cz_player_status_t *st)
{
    int x = TXT_X, w = W - 8 - x, y = ART_Y + 2;
    cz_gfx_fill_rect(x, y, w, 16, a->bg);
    const char *t = st->title[0] ? st->title : base_name(st->path);
    int tw = cz_gfx_text_width(t, &cz_font_8x16);
    if (tw <= w) {
        cz_gfx_text(x, y, t, &cz_font_8x16, a->fg, a->bg);
        return;
    }
    /* marquee */
    cz_rect_t clip = cz_rect_xywh(x, y, w, 16);
    cz_gfx_set_clip(&clip);
    int span = tw + 40;
    int off = a->marquee % span;
    cz_gfx_text(x - off, y, t, &cz_font_8x16, a->fg, a->bg);
    cz_gfx_text(x - off + span, y, t, &cz_font_8x16, a->fg, a->bg);
    cz_gfx_set_clip(NULL);
}

static void draw_info(app_t *a, const cz_player_status_t *st)
{
    int x = TXT_X, w = W - 8 - x;
    cz_gfx_fill_rect(x, ART_Y + 20, w, ART_S - 20, a->bg);
    cz_gfx_text_fit(x, ART_Y + 21, st->artist[0] ? st->artist : "Unknown artist", w, &cz_font_8x16,
                    a->accent, a->accent);
    cz_gfx_text_fit(x, ART_Y + 38, st->album[0] ? st->album : base_name(st->path), w, &cz_font_6x8, a->dim, a->dim);
    cz_player_stats_t sx;
    cz_player_stats(&sx);
    char line[80];
    char khz[16];
    snprintf(khz, sizeof(khz), "%u.%u kHz", (unsigned)(st->sample_rate / 1000), (unsigned)(st->sample_rate % 1000 / 100));
    for (char *p = sx.codec; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    if (sx.bitrate_kbps)
        snprintf(line, sizeof(line), "%s  %u kbps  %s  %s", sx.codec, (unsigned)sx.bitrate_kbps, khz,
                 st->channels == 1 ? "mono" : "stereo");
    else
        snprintf(line, sizeof(line), "%s  %s", sx.codec, khz);
    if (st->sample_rate)
        cz_gfx_text_fit(x, ART_Y + 49, line, w, &cz_font_5x7, a->dim, a->dim);
}

static cz_color_t seg_color(app_t *a, int seg, int nseg)
{
    /* accent at the bottom -> warm pink at the top */
    int t = seg * 255 / (nseg - 1);
    cz_color_t hot = CZ_RGB(255, 70, 140);
    return cz_color_blend(hot, a->accent, (u8)(t * t / 255));
}

static void draw_vis(app_t *a, bool active)
{
    u8 lv[16];
    if (active)
        cz_player_levels(lv);
    else
        memset(lv, 0, sizeof(lv));
    const int nseg = VIS_H / SEG_H;
    u64 now = cz_time_ms();
    cz_gfx_fill_rect(VIS_X - 2, VIS_Y, 16 * (VIS_BW + VIS_GAP), VIS_H, a->bg);
    cz_color_t off = cz_color_blend(a->fg, a->bg, 18);
    for (int b = 0; b < 16; b++) {
        int x = VIS_X + b * (VIS_BW + VIS_GAP);
        int on = (lv[b] * nseg + 127) / 255;
        if (on >= a->peaks[b]) {
            a->peaks[b] = (u8)on;
            a->peak_t[b] = now;
        } else if (now - a->peak_t[b] > 350 && a->peaks[b] > 0) {
            a->peaks[b]--;
            a->peak_t[b] = now - 270;      /* fall one segment per ~80 ms */
        }
        for (int s = 0; s < nseg; s++) {
            int y = VIS_Y + VIS_H - (s + 1) * SEG_H;
            cz_color_t c = s < on ? seg_color(a, s, nseg) : off;
            cz_gfx_fill_rect(x, y + 1, VIS_BW, SEG_H - 1, c);
        }
        if (a->peaks[b] > 0 && a->peaks[b] > on) {
            int s = a->peaks[b] - 1;
            cz_gfx_fill_rect(x, VIS_Y + VIS_H - (s + 1) * SEG_H + 1, VIS_BW, SEG_H - 1,
                             cz_color_blend(CZ_WHITE, seg_color(a, s, nseg), 150));
        }
    }
}

static void draw_progress(app_t *a, const cz_player_status_t *st)
{
    char t1[16], t2[16];
    fmt_time(t1, sizeof(t1), st->position_ms);
    if (st->duration_ms)
        fmt_time(t2, sizeof(t2), st->duration_ms);
    else
        strlcpy(t2, "--:--", sizeof(t2));
    cz_gfx_fill_rect(0, PROG_Y - 2, W, 12, a->bg);
    cz_gfx_text(8, PROG_Y, t1, &cz_font_6x8, a->dim, a->dim);
    cz_gfx_text_right(W - 8, PROG_Y, t2, &cz_font_6x8, a->dim, a->dim);
    int bx = 52, bw = W - 2 * bx, by = PROG_Y + 3;
    cz_gfx_round_rect(bx, by, bw, 3, 1, a->border, true);
    int pw = st->duration_ms ? (int)((u64)bw * CZ_MIN(st->position_ms, st->duration_ms) / st->duration_ms) : 0;
    if (pw > 0)
        cz_gfx_round_rect(bx, by, pw, 3, 1, a->accent, true);
    cz_gfx_circle(bx + pw, by + 1, 4, a->fg, true);
    a->d_sec = st->position_ms / 1000;
    a->d_prog = (u32)pw;
    a->d_dur = st->duration_ms;
}

static void draw_bottom(app_t *a, const cz_player_status_t *st)
{
    int y = BOT_Y;
    cz_gfx_fill_rect(0, y, W, CZ_LCD_HEIGHT - y, a->bg);
    cz_gfx_hline(8, y, W - 16, a->panel);
    int iy = y + (CZ_LCD_HEIGHT - y - 9) / 2 + 1;
    if (st->state == CZ_PLAYER_PLAYING)
        icon(10, iy, ic_play, 9, a->accent);
    else if (st->state == CZ_PLAYER_PAUSED)
        icon(10, iy, ic_pause, 9, a->fg);
    else
        icon(10, iy, ic_stop, 9, a->dim);
    icon(30, iy, ic_shuffle, 9, st->shuffle ? a->accent : cz_color_blend(a->dim, a->bg, 110));
    icon(50, iy, ic_repeat, 9, st->repeat ? a->accent : cz_color_blend(a->dim, a->bg, 110));
    char q[32];
    if (st->count)
        snprintf(q, sizeof(q), "%d / %d", st->index >= 0 ? st->index + 1 : 0, st->count);
    else
        q[0] = 0;
    cz_gfx_text_center(iy + 1, q, &cz_font_6x8, a->dim, a->dim);
    int vol = cz_audio_get_volume();
    char vs[8];
    snprintf(vs, sizeof(vs), "%d%%", vol);
    int vx = cz_gfx_text_right(W - 8, iy + 1, vs, &cz_font_6x8, a->dim, a->dim);
    int bars = 5, bw = 4;
    int bx = vx - 6 - bars * (bw + 2);
    for (int i = 0; i < bars; i++) {
        int bh = 3 + i * 2;
        bool on = vol > i * 20;
        cz_gfx_fill_rect(bx + i * (bw + 2), iy + 9 - bh, bw, bh, on ? a->fg : cz_color_blend(a->dim, a->bg, 90));
    }
    icon(bx - 11, iy + 1, ic_speaker, 8, a->dim);
    a->d_state = st->state;
    a->d_shuffle = st->shuffle;
    a->d_repeat = st->repeat;
    a->d_index = st->index;
    a->d_count = st->count;
    a->d_vol = vol;
}

static void draw_now(app_t *a, bool full)
{
    cz_player_status_t st;
    cz_player_status(&st);
    bool changed = strcmp(st.path, a->d_path) != 0;
    if (changed) {
        a->marquee = 0;
        a->marquee_hold = 40;
    }
    if (full || changed) {
        cz_gfx_fill_rect(0, Y0, W, CZ_LCD_HEIGHT - Y0, a->bg);
        if (!st.path[0]) {
            cz_gfx_text_center(Y0 + 52, "Nothing playing", &cz_font_8x16, a->fg, a->fg);
            cz_gfx_text_center(Y0 + 76, "Tab: library   Space: play all", &cz_font_6x8, a->dim, a->dim);
            a->d_path[0] = 0;
            draw_bottom(a, &st);
            cz_gfx_present();
            return;
        }
        draw_art(a, &st);
        draw_title(a, &st);
        draw_info(a, &st);
        draw_vis(a, st.state == CZ_PLAYER_PLAYING);
        draw_progress(a, &st);
        draw_bottom(a, &st);
        strlcpy(a->d_path, st.path, sizeof(a->d_path));
        cz_gfx_present();
        /* the cover: looked up after the rest is on the screen (it may take a
         * moment), again when the screen's scale changed */
        if (strcmp(a->art_for, st.path) || (a->art_px && a->art_scale != cz_gfx_scale_of(cz_gfx()))) {
            a->art_for[0] = 0;
            load_cover(a, st.path);
            if (a->art_px) {
                draw_art(a, &st);
                cz_gfx_present();
            }
        }
        return;
    }
    if (!st.path[0])
        return;
    /* incremental updates */
    int bw = W - 2 * 52;
    u32 pw = st.duration_ms ? (u32)((u64)bw * CZ_MIN(st.position_ms, st.duration_ms) / st.duration_ms) : 0;
    if (st.position_ms / 1000 != a->d_sec || pw != a->d_prog || st.duration_ms != a->d_dur)
        draw_progress(a, &st);
    if (st.state != a->d_state || st.shuffle != a->d_shuffle || st.repeat != a->d_repeat ||
        st.index != a->d_index || st.count != a->d_count || cz_audio_get_volume() != a->d_vol)
        draw_bottom(a, &st);
    bool playing = st.state == CZ_PLAYER_PLAYING;
    bool any_peak = false;
    for (int i = 0; i < 16; i++)
        any_peak |= a->peaks[i] != 0;
    if (playing || any_peak)
        draw_vis(a, playing);
    const char *t = st.title[0] ? st.title : base_name(st.path);
    if (cz_gfx_text_width(t, &cz_font_8x16) > W - 8 - TXT_X) {
        if (a->marquee_hold > 0) {
            a->marquee_hold--;
        } else {
            a->marquee += 2;
            int span = cz_gfx_text_width(t, &cz_font_8x16) + 40;
            if (a->marquee >= span) {
                a->marquee = 0;
                a->marquee_hold = 60;
            }
            draw_title(a, &st);
        }
    }
    cz_gfx_present();
}

/* ======================= control ============================================== */
static bool scrolling(const app_t *a) { return a->sc_span && a->sc_pass < SCROLL_PASSES; }

/* one step of the selected name; only its row is drawn */
static void scroll_step(app_t *a)
{
    if (!scrolling(a))
        return;
    if (a->sc_hold > 0) {
        a->sc_hold--;
        return;
    }
    a->sc_off += 3;
    if (a->sc_off >= a->sc_span) {
        a->sc_off = 0;
        a->sc_hold = SCROLL_HOLD;
        a->sc_pass++;
    }
    cz_player_status_t st;
    cz_player_status(&st);
    draw_row(a, a->sel - a->top, a->sel, st.path);
    cz_gfx_present();
}

static void update_tick(app_t *a)
{
    cz_player_status_t st;
    cz_player_status(&st);
    int t;
    bool falling = false;              /* peak caps still dropping after pause/stop */
    for (int i = 0; i < 16; i++)
        falling |= a->peaks[i] != 0;
    if (a->screen == SCR_NOW)
        t = st.state == CZ_PLAYER_PLAYING || falling ? 50 : 250;
    else if (scrolling(a) && cz_display_is_on())
        t = SCROLL_TICK;
    else
        t = st.state == CZ_PLAYER_PLAYING ? 500 : 1000;
    if (t != a->tick) {
        a->tick = t;
        cz_ui_set_tick(t);
    }
}

static void redraw(app_t *a)
{
    if (a->screen == SCR_NOW)
        draw_now(a, true);
    else
        draw_browser(a);
}

static void change_volume(int delta)
{
    int v = CZ_CLAMP(cz_audio_get_volume() + delta, 0, 100);
    cz_audio_set_volume(v);
    cz_setting_set_int("audio.volume", v);
    cz_ui_osd("Volume", v, 0);
}

static void enter_dir(app_t *a, const char *name)
{
    char p[256];
    int l = snprintf(p, sizeof(p), "%s/%s", a->cwd, name);
    if (l <= 0 || l >= (int)sizeof(p))
        return;
    if (a->depth < (int)CZ_ARRAY_SIZE(a->stack)) {
        a->stack[a->depth].sel = a->sel;
        a->stack[a->depth].top = a->top;
        a->depth++;
    }
    strlcpy(a->cwd, p, sizeof(a->cwd));
    cz_player_status_t st;
    cz_player_status(&st);
    load_dir(a, st.path);
}

static bool go_up(app_t *a)
{
    if (!strcmp(a->cwd, a->root))
        return false;
    char *s = strrchr(a->cwd, '/');
    if (!s || s == a->cwd)
        return false;
    char child[256];
    strlcpy(child, s + 1, sizeof(child));
    *s = 0;
    load_dir(a, NULL);
    if (a->depth > 0) {
        a->depth--;
        a->sel = a->stack[a->depth].sel;
        a->top = a->stack[a->depth].top;
    } else {
        for (int i = 0; i < a->n; i++)
            if (a->ents[i].dir && !strcmp(a->ents[i].name, child))
                a->sel = i + (a->playall ? 1 : 0);
    }
    return true;
}

static void activate(app_t *a)
{
    if (rows_total(a) == 0)
        return;
    if (a->playall && a->sel == 0) {
        if (cz_player_play_dir(a->cwd, true, NULL) >= 0)
            a->screen = SCR_NOW;
        return;
    }
    const ent_t *e = &a->ents[a->sel - (a->playall ? 1 : 0)];
    if (e->dir) {
        enter_dir(a, e->name);
        return;
    }
    char p[256];
    snprintf(p, sizeof(p), "%s/%s", a->cwd, e->name);
    if (e->list) {
        int r = cz_player_play_playlist(p, 0);
        if (r < 0) {
            cz_ui_toast(r == -CZ_ENOENT ? "No playable tracks in this list" : "Cannot read this playlist", 1500);
            return;
        }
        a->screen = SCR_NOW;
        return;
    }
    cz_player_status_t st;
    cz_player_status(&st);
    if (!strcmp(st.path, p) && st.state != CZ_PLAYER_STOPPED) {
        if (st.state == CZ_PLAYER_PAUSED)
            cz_player_resume();
    } else if (cz_player_play_dir(a->cwd, false, p) < 0) {
        cz_ui_toast("Cannot play this file", 1500);
        return;
    }
    a->screen = SCR_NOW;
}

/* Keys common to both screens. Returns true if handled. */
static u32 key_char(const cz_key_event_t *k)
{
    if (k->ch)
        return k->ch;
    switch (k->code) {         /* events injected without a character */
    case CZ_KEY_SPACE: return ' ';
    case CZ_KEY_N: return 'n';
    case CZ_KEY_P: return 'p';
    case CZ_KEY_S: return 's';
    case CZ_KEY_R: return 'r';
    case CZ_KEY_EQUAL: return '=';
    case CZ_KEY_MINUS: return '-';
    default: return 0;
    }
}

static bool common_key(app_t *a, const cz_key_event_t *k)
{
    if (k->mods & (CZ_MOD_CTRL | CZ_MOD_ALT))
        return false;
    switch (key_char(k)) {
    case ' ': cz_player_toggle(); return true;
    case 'n': case 'N': cz_player_next(); return true;
    case 'p': case 'P': cz_player_prev(); return true;
    case '+': case '=': change_volume(+5); return true;
    case '-': case '_': change_volume(-5); return true;
    case 's': case 'S': {
        cz_player_status_t st;
        cz_player_status(&st);
        cz_player_set_shuffle(!st.shuffle);
        cz_ui_toast(st.shuffle ? "Shuffle off" : "Shuffle on", 900);
        return true;
    }
    case 'r': case 'R': {
        cz_player_status_t st;
        cz_player_status(&st);
        cz_player_set_repeat(!st.repeat);
        cz_ui_toast(st.repeat ? "Repeat off" : "Repeat on", 900);
        return true;
    }
    }
    if (k->code == CZ_KEY_TAB) {
        a->screen = a->screen == SCR_NOW ? SCR_BROWSE : SCR_NOW;
        if (a->screen == SCR_BROWSE) {
            cz_player_status_t st;
            cz_player_status(&st);
            /* show the folder of the playing track */
            if (st.path[0] && !strncmp(st.path, a->root, strlen(a->root))) {
                char dir[256];
                strlcpy(dir, st.path, sizeof(dir));
                char *s = strrchr(dir, '/');
                if (s && strcmp(dir, a->cwd)) {
                    *s = 0;
                    if (strcmp(dir, a->cwd)) {
                        strlcpy(a->cwd, dir, sizeof(a->cwd));
                        a->depth = 0;
                        load_dir(a, st.path);
                    }
                }
            }
        }
        return true;
    }
    return false;
}

/* Returns false when the app should quit. */
static bool handle_key(app_t *a, const cz_key_event_t *k)
{
    if (common_key(a, k))
        return true;
    if (a->screen == SCR_NOW) {
        switch (k->code) {
        case CZ_KEY_LEFT: cz_player_seek_rel_ms(-10000); break;
        case CZ_KEY_RIGHT: cz_player_seek_rel_ms(10000); break;
        case CZ_KEY_UP: change_volume(+5); break;
        case CZ_KEY_DOWN: change_volume(-5); break;
        case CZ_KEY_ENTER: cz_player_toggle(); break;
        case CZ_KEY_ESC: case CZ_KEY_BACKSPACE: a->screen = SCR_BROWSE; break;
        }
        return true;
    }
    int rows = list_rows(a);
    switch (k->code) {
    case CZ_KEY_UP: a->sel = a->sel > 0 ? a->sel - 1 : rows_total(a) - 1; break;
    case CZ_KEY_DOWN: a->sel = a->sel < rows_total(a) - 1 ? a->sel + 1 : 0; break;
    case CZ_KEY_PAGEUP: a->sel -= rows; break;
    case CZ_KEY_PAGEDOWN: a->sel += rows; break;
    case CZ_KEY_HOME: a->sel = 0; break;
    case CZ_KEY_END: a->sel = rows_total(a) - 1; break;
    case CZ_KEY_ENTER: case CZ_KEY_RIGHT: activate(a); break;
    case CZ_KEY_LEFT: case CZ_KEY_BACKSPACE: go_up(a); break;
    case CZ_KEY_ESC:
        if (!go_up(a))
            return false;
        break;
    }
    return true;
}

static void music_main(void *arg)
{
    (void)arg;
    app_t *a = calloc(1, sizeof(*a));
    if (!a)
        return;
    load_theme(a);
    cz_stat_t sst;
    strlcpy(a->root, cz_stat(CZ_MUSIC_ROOT, &sst) == 0 && sst.is_dir ? CZ_MUSIC_ROOT : "/sd", sizeof(a->root));
    strlcpy(a->cwd, a->root, sizeof(a->cwd));
    cz_player_status_t st;
    cz_player_status(&st);
    /* open the folder of the current track if it is inside the library */
    if (st.path[0] && !strncmp(st.path, a->root, strlen(a->root))) {
        strlcpy(a->cwd, st.path, sizeof(a->cwd));
        char *s = strrchr(a->cwd, '/');
        if (s && s > a->cwd + strlen(a->root) - 1)
            *s = 0;
        else
            strlcpy(a->cwd, a->root, sizeof(a->cwd));
    }
    load_dir(a, st.path);
    if (a->n == 0 && strcmp(a->cwd, a->root)) {
        strlcpy(a->cwd, a->root, sizeof(a->cwd));
        load_dir(a, st.path);
    }
    a->screen = st.state != CZ_PLAYER_STOPPED ? SCR_NOW : SCR_BROWSE;
    redraw(a);
    update_tick(a);
    for (;;) {
        cz_ui_event_t ev;
        int t = cz_ui_get_event(&ev, -1);
        if (t == CZ_UI_EV_QUIT)
            break;
        if (t == CZ_UI_EV_REDRAW) {
            load_theme(a);
            redraw(a);
        } else if (t == CZ_UI_EV_TICK) {
            if (!cz_display_is_on()) {
                update_tick(a);              /* no fast ticks in the dark */
                continue;
            }
            if (a->screen == SCR_NOW) {
                draw_now(a, false);
            } else {
                cz_player_status(&st);
                bool mini = st.path[0] != 0;
                if (mini != a->d_mini || strcmp(st.path, a->d_path)) {
                    draw_browser(a);
                } else if (mini && (st.position_ms / 1000 != a->d_sec || st.state != a->d_state)) {
                    draw_mini(a, &st);
                    cz_gfx_present();
                }
                scroll_step(a);
            }
        } else if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED) {
            int old = a->screen;
            if (!handle_key(a, &ev.key))
                break;
            if (a->screen != old || a->screen == SCR_BROWSE)
                redraw(a);
            else
                draw_now(a, false);
        }
        update_tick(a);
    }
    cz_ui_set_tick(0);
    free_ents(a);
    art_drop(a);
    free(a);
}

CZ_APP(music, .title = "Music", .glyph = 'M', .color = CZ_RGB(235, 90, 160), .main = music_main, .order = 20);

static int cmd_music(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    int r = cz_app_launch("music", NULL);
    if (r < 0)
        cz_tty_printf(tty, "music: cannot open the app (%d)\n", r);
    return r < 0;
}
CZ_SHELL_CMD(music, "music - open the Music app on the screen", cmd_music);
