/* Files: SD card browser (owner: apps).
 *
 * Folders first, natural sort, sizes; Enter opens (folders, text viewer,
 * audio via the player service); Tab opens the action menu (play folder,
 * rename, delete, copy/cut/paste, new folder, info, hidden files).
 * Shortcuts: Ctrl+C/X/V copy/cut/paste, Ctrl+R rename, Ctrl+N new folder,
 * Del or Ctrl+D delete, Ctrl+P play folder, Ctrl+H hidden files; letters jump
 * to the next name starting with them; Backspace/Left = parent folder.
 * A selected name too long for its row scrolls (marquee, like the Music
 * app's title); only while the display is on.                              */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/vfs.h>
#include <cz/fs_sd.h>
#include <cz/services.h>
#include <cz/music_player.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "appkit.h"
#include "fops.h"
#include "files.h"

#define ROOT      "/sd"
#define MAX_ENTS  4000
#define PATH_H    17
#define LIST_Y    (CZ_UI_APP_Y + PATH_H + 1)
#define ROW_H     18
#define VISIBLE   7

typedef struct {
    char *name;
    u64   size;
    bool  is_dir;
    u8    type;
} fent_t;

static char cwd[512] = ROOT;              /* survives app switches */
static char want_sel[256];                /* name to select after (re)loading */
static bool show_hidden;

static fent_t *ents;
static int nents, ents_cap, load_err;
static bool truncated;
static int sel, top;

static struct {
    char path[512];
    bool cut;
    bool valid;
} clip;

/* Marquee of the selected name: 1 s still, then 40 px/s to the left (the
 * Music app's speed), round with a gap, 2 s still at the start again. */
#define MQ_STEP_MS 50
#define MQ_STEP_PX 2
#define MQ_GAP     40
#define MQ_HOLD_MS 1000
#define MQ_LOOP_MS 2000

static struct {
    const char *name;                     /* ents[].name it shows (NULL = none) */
    int  x, y, w, tw;                     /* name area, text width */
    cz_color_t fg, bg;
    int  off;                             /* scrolled pixels */
    u64  next_ms;                         /* next step */
} mq;

static const cz_theme_t *T(void) { return cz_theme(); }

/* ---------------------------------------------------------- loading ----- */
static void free_entries(void)
{
    for (int i = 0; i < nents; i++)
        free(ents[i].name);
    nents = 0;
    mq.name = NULL;
}

static int ent_cmp(const void *a, const void *b)
{
    const fent_t *x = a, *y = b;
    if (x->is_dir != y->is_dir)
        return x->is_dir ? -1 : 1;
    return ak_natcmp(x->name, y->name);
}

static void load_dir(void)
{
    free_entries();
    truncated = false;
    load_err = 0;
    sel = top = 0;
    cz_dir_t *d;
    int r = cz_opendir(cwd, &d);
    if (r < 0) {
        load_err = r;
        return;
    }
    cz_dirent_t *e = malloc(sizeof *e);
    if (!e) {
        cz_closedir(d);
        load_err = -CZ_ENOMEM;
        return;
    }
    int n = 0;
    while ((r = cz_readdir(d, e)) > 0) {
        if (!strcmp(e->name, ".") || !strcmp(e->name, ".."))
            continue;
        if (!show_hidden && e->name[0] == '.')
            continue;
        if (nents >= MAX_ENTS) {
            truncated = true;
            break;
        }
        if (nents == ents_cap) {
            int nc = ents_cap ? ents_cap * 2 : 64;
            fent_t *ne = realloc(ents, sizeof *ents * (size_t)nc);
            if (!ne) {
                truncated = true;
                break;
            }
            ents = ne;
            ents_cap = nc;
        }
        fent_t *f = &ents[nents];
        f->name = strdup(e->name);
        if (!f->name) {
            truncated = true;
            break;
        }
        f->is_dir = e->is_dir;
        f->size = e->size;
        f->type = (u8)ak_file_type(e->name, e->is_dir);
        nents++;
        if ((++n & 31) == 0)
            cz_yield();
    }
    if (r < 0)
        load_err = r;
    cz_closedir(d);
    free(e);
    if (nents > 1)
        qsort(ents, (size_t)nents, sizeof *ents, ent_cmp);
    if (want_sel[0]) {
        for (int i = 0; i < nents; i++)
            if (!strcmp(ents[i].name, want_sel)) {
                sel = i;
                break;
            }
        want_sel[0] = 0;
    }
}

static void sel_path(char *out, size_t n)
{
    if (nents == 0 || ak_path_join(out, n, cwd, ents[sel].name) < 0)
        snprintf(out, n, "%s", cwd);
}

/* ---------------------------------------------------------- drawing ----- */
static cz_color_t type_color(int type)
{
    const cz_theme_t *t = T();
    switch (type) {
    case AK_FT_DIR: return CZ_RGB(255, 196, 70);
    case AK_FT_AUDIO: return CZ_RGB(255, 110, 160);
    case AK_FT_TEXT: return ak_blend(t->fg, t->bg, 200);
    case AK_FT_IMAGE: return CZ_RGB(90, 210, 130);
    case AK_FT_ARCHIVE: return CZ_RGB(200, 150, 90);
    case AK_FT_BIN: return CZ_RGB(150, 150, 220);
    default: return t->dim;
    }
}

static int type_icon(int type)
{
    switch (type) {
    case AK_FT_DIR: return AK_IC_FOLDER;
    case AK_FT_AUDIO: return AK_IC_AUDIO;
    case AK_FT_TEXT: return AK_IC_TEXT;
    case AK_FT_IMAGE: return AK_IC_IMAGE;
    case AK_FT_ARCHIVE: return AK_IC_ARCHIVE;
    case AK_FT_BIN: return AK_IC_BIN;
    default: return AK_IC_FILE;
    }
}

static void draw_pathbar(void)
{
    const cz_theme_t *t = T();
    cz_color_t panel = ak_blend(t->fg, t->bg, 22);
    int y = CZ_UI_APP_Y;
    cz_gfx_fill_rect(0, y, CZ_LCD_WIDTH, PATH_H, panel);
    cz_gfx_hline(0, y + PATH_H, CZ_LCD_WIDTH, t->bg);
    ak_draw_icon(6, y + 3, AK_IC_FOLDER, type_color(AK_FT_DIR), panel);
    char right[40];
    if (clip.valid)
        snprintf(right, sizeof right, "%s: %s", clip.cut ? "cut" : "copied", ak_basename(clip.path));
    else if (cz_is_mounted(ROOT))
        snprintf(right, sizeof right, "%d item%s%s", nents, nents == 1 ? "" : "s", truncated ? "+" : "");
    else
        right[0] = 0;
    /* fit by measured width: full-width (CJK) glyphs are twice as wide */
    char rfit[sizeof right];
    int rchars = 20;
    ak_fit(rfit, sizeof rfit, right, rchars);
    while (rchars > 2 && cz_gfx_text_width(rfit, &cz_font_6x8) > 20 * 6)
        ak_fit(rfit, sizeof rfit, right, --rchars);
    int rw = cz_gfx_text_width(rfit, &cz_font_6x8);
    if (rfit[0])
        cz_gfx_text(CZ_LCD_WIDTH - 6 - rw, y + 5, rfit, &cz_font_6x8, clip.valid ? t->accent : t->dim, panel);
    int maxw = CZ_LCD_WIDTH - 6 - rw - 10 - 24;
    char p[512];
    int chars = maxw / 8;
    ak_fit_left(p, sizeof p, cwd, chars);
    while (chars > 2 && cz_gfx_text_width(p, &cz_font_8x16) > maxw)
        ak_fit_left(p, sizeof p, cwd, --chars);
    cz_gfx_text(24, y + 1, p, &cz_font_8x16, t->fg, panel);
}

static void mq_draw(void)
{
    cz_gfx_state_t gs;
    cz_gfx_save(&gs);
    cz_rect_t r = cz_rect_xywh(mq.x, mq.y, mq.w, 16);
    cz_gfx_set_clip(&r);
    cz_gfx_fill_rect(mq.x, mq.y, mq.w, 16, mq.bg);
    cz_gfx_text(mq.x - mq.off, mq.y, mq.name, &cz_font_8x16, mq.fg, mq.bg);
    if (mq.off > 0)                       /* the start comes round again after the gap */
        cz_gfx_text(mq.x - mq.off + mq.tw + MQ_GAP, mq.y, mq.name, &cz_font_8x16, mq.fg, mq.bg);
    cz_gfx_restore(&gs);
}

/* ms until the next marquee step, 0 = due, -1 = none (nothing scrolls or the
 * display is off: no wakeups). */
static int mq_timeout(void)
{
    if (!mq.name || !nents || ents[sel].name != mq.name || !cz_display_is_on())
        return -1;
    i64 d = (i64)mq.next_ms - (i64)cz_time_ms();
    return d < 0 ? 0 : (int)d;
}

static void mq_step(void)
{
    if (mq_timeout() != 0)
        return;
    u64 now = cz_time_ms();
    mq.off += MQ_STEP_PX;
    if (mq.off >= mq.tw + MQ_GAP) {
        mq.off = 0;
        mq.next_ms = now + MQ_LOOP_MS;
    } else {
        mq.next_ms = now + MQ_STEP_MS;
    }
    mq_draw();
    cz_gfx_present();
}

static void draw_row(int slot)
{
    const cz_theme_t *t = T();
    int y = LIST_Y + slot * ROW_H;
    int i = top + slot;
    bool scroll = nents > VISIBLE;
    int xr = scroll ? 309 : 313;
    cz_gfx_fill_rect(0, y, scroll ? 315 : CZ_LCD_WIDTH, ROW_H, t->bg);
    if (i >= nents)
        return;
    fent_t *f = &ents[i];
    bool s = i == sel;
    cz_color_t bg = t->bg;
    if (s) {
        bg = t->sel_bg;
        cz_gfx_round_rect(2, y, (scroll ? 313 : 316) - 2, ROW_H, 4, bg, true);
    }
    cz_color_t fg = s ? t->sel_fg : (f->name[0] == '.' ? t->dim : t->fg);
    cz_color_t vfg = s ? t->sel_fg : t->dim;
    ak_draw_icon(7, y + 3, type_icon(f->type), s ? t->sel_fg : type_color(f->type), bg);
    int vx = xr;
    if (f->is_dir) {
        ak_draw_tri(xr - 4, y + 5, 1, vfg);
        vx = xr - 12;
    } else {
        char sz[16];
        ak_fmt_size(sz, sizeof sz, f->size);
        vx = ak_text_right(xr, y + 1, sz, &cz_font_8x16, vfg, bg) - 8;
    }
    bool marked = clip.valid && !strcmp(ak_basename(clip.path), f->name);
    if (marked) {
        char p[512];
        marked = ak_path_join(p, sizeof p, cwd, f->name) == 0 && !strcmp(p, clip.path);
    }
    if (marked) {
        cz_gfx_text(vx - 8, y + 1, clip.cut ? "x" : "+", &cz_font_8x16, s ? t->sel_fg : t->accent, bg);
        vx -= 12;
    }
    int nw = vx - 24, tw = cz_gfx_text_width(f->name, &cz_font_8x16);
    if (s && tw > nw) {
        if (mq.name != f->name) {         /* newly selected: from the start */
            mq.name = f->name;
            mq.off = 0;
            mq.next_ms = cz_time_ms() + MQ_HOLD_MS;
        }
        mq.x = 24;
        mq.y = y + 1;
        mq.w = nw;
        mq.tw = tw;
        mq.fg = fg;
        mq.bg = bg;
        mq_draw();
        return;
    }
    if (s)
        mq.name = NULL;
    ak_text_fit(24, y + 1, f->name, nw, &cz_font_8x16, fg, bg);
}

static void draw_scrollbar(void)
{
    const cz_theme_t *t = T();
    int hh = VISIBLE * ROW_H;
    cz_gfx_fill_rect(315, LIST_Y, 5, hh, t->bg);
    if (nents <= VISIBLE)
        return;
    cz_gfx_fill_rect(317, LIST_Y + 1, 2, hh - 2, ak_blend(t->dim, t->bg, 60));
    int th = CZ_MAX(10, (hh - 2) * VISIBLE / nents);
    int ty = LIST_Y + 1 + (hh - 2 - th) * top / (nents - VISIBLE);
    cz_gfx_fill_rect(316, ty, 4, th, t->dim);
}

static const char *hint(void)
{
    if (!cz_is_mounted(ROOT))
        return cz_sd_state() == CZ_SD_ST_NONE ? "Enter: look for a card   Esc: exit" : "Enter: mount   Esc: exit";
    if (clip.valid)
        return "Ctrl+V: paste here   Tab: menu   Bksp: up";
    if (nents && ents[sel].type == AK_FT_AUDIO)
        return "Enter: play   Tab: menu   Bksp: up";
    return "Enter: open   Tab: menu   Bksp: up";
}

static void draw_all(void)
{
    const cz_theme_t *t = T();
    cz_ui_set_title("Files");
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, t->bg);
    if (!cz_is_mounted(ROOT)) {
        ak_draw_icon_scaled(142, 36, AK_IC_STORAGE, 3, t->dim, t->bg);
        int st = cz_sd_state();
        cz_gfx_text_center(82, st == CZ_SD_ST_EJECTED ? "SD card ejected"
                           : st == CZ_SD_ST_UNMOUNTED ? "SD card not mounted" : "No SD card", &cz_font_8x16, t->fg, t->bg);
        cz_gfx_text_center(104, st == CZ_SD_ST_EJECTED ? "It can be pulled out now"
                           : st == CZ_SD_ST_UNMOUNTED ? "It has no FAT32 or exFAT files, or a PC has it over USB"
                           : "Insert a FAT32 or exFAT card, then press Enter", &cz_font_6x8, t->dim, t->bg);
        ak_draw_footer(hint());
        return;
    }
    draw_pathbar();
    if (load_err < 0) {
        char m[64];
        snprintf(m, sizeof m, "Cannot open folder (%d)", load_err);
        cz_gfx_text_center(80, m, &cz_font_8x16, t->warn, t->bg);
    } else if (nents == 0) {
        cz_gfx_text_center(80, "Empty folder", &cz_font_8x16, t->dim, t->bg);
    } else {
        for (int s = 0; s < VISIBLE; s++)
            draw_row(s);
        draw_scrollbar();
    }
    ak_draw_footer(hint());
}

static void fix_scroll(void)
{
    if (sel >= nents)
        sel = nents - 1;
    if (sel < 0)
        sel = 0;
    if (sel < top)
        top = sel;
    if (sel >= top + VISIBLE)
        top = sel - VISIBLE + 1;
    if (top > nents - VISIBLE)
        top = CZ_MAX(0, nents - VISIBLE);
}

/* Redraw after a selection change: only the two rows when no scrolling. */
static void move_to(int n)
{
    if (nents == 0)
        return;
    int old_sel = sel, old_top = top;
    sel = n;
    fix_scroll();
    if (top != old_top) {
        for (int s = 0; s < VISIBLE; s++)
            draw_row(s);
        draw_scrollbar();
    } else if (sel != old_sel) {
        draw_row(old_sel - top);
        draw_row(sel - top);
    }
    const char *h = hint();
    static const char *last_hint;
    if (h != last_hint) {
        ak_draw_footer(h);
        last_hint = h;
    }
}

/* ------------------------------------------------------------ actions ---- */
static void go_into(const char *name)
{
    char p[512];
    if (ak_path_join(p, sizeof p, cwd, name) < 0) {
        ak_toast("Path too long");
        return;
    }
    snprintf(cwd, sizeof cwd, "%s", p);
    load_dir();
}

static bool go_up(void)
{
    if (!strcmp(cwd, ROOT) || !strcmp(cwd, "/"))
        return false;
    snprintf(want_sel, sizeof want_sel, "%s", ak_basename(cwd));
    char p[512];
    ak_dirname(p, sizeof p, cwd);
    snprintf(cwd, sizeof cwd, "%s", p);
    load_dir();
    return true;
}

static void reload_keep(const char *name)
{
    snprintf(want_sel, sizeof want_sel, "%s", name ? name : (nents ? ents[sel].name : ""));
    int keep = sel;
    load_dir();
    if (!name && sel == 0 && keep < nents)
        sel = keep;
    fix_scroll();
}

static void play(bool folder)
{
    char p[512];
    sel_path(p, sizeof p);
    if (!AK_HAVE(cz_player_play_file)) {
        ak_message("Files", "The music player is not available.");
        return;
    }
    if (folder && AK_HAVE(cz_player_play_dir)) {
        bool on_dir = nents && ents[sel].is_dir;
        int r = cz_player_play_dir(on_dir ? p : cwd, on_dir, on_dir ? NULL : p);
        char m[64];
        if (r < 0) {
            snprintf(m, sizeof m, r == -CZ_ENOENT ? "No playable files here" : "Cannot play (%d)", r);
        } else {
            cz_player_status_t ps;
            memset(&ps, 0, sizeof ps);
            if (AK_HAVE(cz_player_status))
                cz_player_status(&ps);
            snprintf(m, sizeof m, "Playing %d track%s", ps.count, ps.count == 1 ? "" : "s");
        }
        ak_toast(m);
        return;
    }
    if (folder && AK_HAVE(cz_player_queue_dir) && AK_HAVE(cz_player_play_index)) {
        bool on_dir = nents && ents[sel].is_dir;
        const char *dir = on_dir ? p : cwd;
        int n = cz_player_queue_dir(dir, on_dir);
        if (n <= 0) {
            ak_toast("No playable files here");
            return;
        }
        int idx = 0;
        if (!on_dir && AK_HAVE(cz_player_queue_item))
            for (int i = 0; i < n; i++) {
                const char *q = cz_player_queue_item(i);
                if (q && !strcmp(q, p)) {
                    idx = i;
                    break;
                }
            }
        cz_player_play_index(idx);
        char m[64];
        snprintf(m, sizeof m, "Playing %d track%s", n, n == 1 ? "" : "s");
        ak_toast(m);
        return;
    }
    int r = cz_player_play_file(p);
    char m[80];
    if (r < 0)
        snprintf(m, sizeof m, "Cannot play this file (%d)", r);
    else
        snprintf(m, sizeof m, "Playing %s", ents[sel].name);
    ak_toast(m);
}

static void open_entry(void)
{
    if (nents == 0)
        return;
    fent_t *f = &ents[sel];
    if (f->is_dir) {
        go_into(f->name);
        return;
    }
    if (f->type == AK_FT_AUDIO) {
        play(false);
        return;
    }
    char p[512];
    sel_path(p, sizeof p);
    fv_view(p, f->type == AK_FT_BIN || f->type == AK_FT_ARCHIVE || f->type == AK_FT_IMAGE);
}

/* progress UI for long operations; Esc cancels */
typedef struct {
    const char *title;
    u64 last_ms;
    int frame;
    bool cancelled;
} prog_ctx_t;

static bool prog_cb(fops_progress_t *pr, const char *path)
{
    prog_ctx_t *c = pr->ctx;
    u64 now = cz_time_ms();
    if (now - c->last_ms < 120)
        return true;
    c->last_ms = now;
    int pct = -1;
    if (pr->bytes_total)
        pct = (int)(pr->bytes_done * 100 / pr->bytes_total);
    else if (pr->files_total)
        pct = pr->files_done * 100 / pr->files_total;
    char m[64];
    char nm[40];
    ak_fit(nm, sizeof nm, ak_basename(path), 30);
    snprintf(m, sizeof m, "%s  (Esc: cancel)", nm);
    ak_busy(c->title, m, pct, c->frame++);
    cz_ui_event_t ev;
    while (cz_ui_get_event(&ev, 0) != CZ_UI_EV_NONE) {
        if (ev.type == CZ_UI_EV_QUIT || (ak_key_down(&ev) && ev.key.code == CZ_KEY_ESC))
            c->cancelled = true;
    }
    if (cz_ui_should_quit())
        c->cancelled = true;
    return !c->cancelled;
}

static void err_msg(const char *what, int r)
{
    char m[96];
    const char *why = r == -CZ_EEXIST ? "it already exists" : r == -CZ_ENOSPC ? "the card is full"
                    : r == -CZ_EINVAL ? "invalid target" : r == -CZ_EAGAIN ? "cancelled"
                    : r == -CZ_ENODEV ? "the card was removed" : r == -CZ_ENOENT ? "not found" : r == -CZ_EPERM ? "not allowed" : "I/O error";
    snprintf(m, sizeof m, "%s failed: %s (%d).", what, why, r);
    ak_message("Files", m);
}

static void do_delete(void)
{
    if (nents == 0)
        return;
    fent_t *f = &ents[sel];
    char p[512], q[160], nm[48];
    sel_path(p, sizeof p);
    ak_fit(nm, sizeof nm, f->name, 40);
    if (f->is_dir)
        snprintf(q, sizeof q, "Delete folder \"%s\" and everything in it?", nm);
    else
        snprintf(q, sizeof q, "Delete \"%s\"?", nm);
    if (!ak_confirm("Delete", q))
        return;
    prog_ctx_t c = { .title = "Deleting" };
    fops_progress_t pr = { .cb = prog_cb, .ctx = &c };
    if (f->is_dir) {
        u64 b;
        fops_tree_size(p, &b, &pr.files_total);
    }
    int r = fops_delete(p, &pr);
    if (clip.valid && ak_path_inside(clip.path, p))
        clip.valid = false;
    if (r < 0)
        err_msg("Delete", r);
    else
        ak_toast("Deleted");
    reload_keep(NULL);
}

static void do_rename(void)
{
    if (nents == 0)
        return;
    char name[256], p[512], np[512];
    snprintf(name, sizeof name, "%s", ents[sel].name);
    if (ak_input("Rename", "New name", name, sizeof name, false) <= 0 || !strcmp(name, ents[sel].name))
        return;
    if (!ak_valid_filename(name)) {
        ak_message("Rename", "Invalid name. Do not use / \\ : * ? \" < > |");
        return;
    }
    sel_path(p, sizeof p);
    if (ak_path_join(np, sizeof np, cwd, name) < 0)
        return;
    int r = fops_move(p, np);
    if (r < 0) {
        err_msg("Rename", r);
        return;
    }
    if (clip.valid && !strcmp(clip.path, p))
        snprintf(clip.path, sizeof clip.path, "%s", np);
    reload_keep(name);
}

static void do_mkdir(void)
{
    char name[256] = "", p[512];
    if (ak_input("New folder", "Folder name", name, sizeof name, false) <= 0)
        return;
    if (!ak_valid_filename(name)) {
        ak_message("New folder", "Invalid name. Do not use / \\ : * ? \" < > |");
        return;
    }
    if (ak_path_join(p, sizeof p, cwd, name) < 0)
        return;
    int r = cz_mkdir(p);
    if (r < 0) {
        err_msg("New folder", r);
        return;
    }
    reload_keep(name);
}

static void do_clip(bool cut)
{
    if (nents == 0)
        return;
    sel_path(clip.path, sizeof clip.path);
    clip.cut = cut;
    clip.valid = true;
    char m[64], nm[40];
    ak_fit(nm, sizeof nm, ents[sel].name, 30);
    snprintf(m, sizeof m, "%s %s", cut ? "Cut" : "Copied", nm);
    ak_toast(m);
}

static void do_paste(void)
{
    if (!clip.valid) {
        ak_toast("Clipboard is empty");
        return;
    }
    if (!fops_exists(clip.path)) {
        clip.valid = false;
        ak_message("Paste", "The copied item no longer exists.");
        return;
    }
    char name[256], dst[512], src_dir[512];
    ak_dirname(src_dir, sizeof src_dir, clip.path);
    if (clip.cut && !strcmp(src_dir, cwd)) {
        clip.valid = false;            /* moving to the same folder: nothing to do */
        return;
    }
    if (fops_unique_name(name, sizeof name, cwd, ak_basename(clip.path)) < 0 ||
        ak_path_join(dst, sizeof dst, cwd, name) < 0) {
        err_msg("Paste", -CZ_EEXIST);
        return;
    }
    int r;
    if (clip.cut) {
        r = fops_move(clip.path, dst);
        if (r >= 0)
            clip.valid = false;
    } else {
        prog_ctx_t c = { .title = "Copying" };
        fops_progress_t pr = { .cb = prog_cb, .ctx = &c };
        fops_tree_size(clip.path, &pr.bytes_total, &pr.files_total);
        ak_busy("Copying", ak_basename(clip.path), 0, 0);
        r = fops_copy(clip.path, dst, &pr);
    }
    if (r < 0)
        err_msg(clip.cut ? "Move" : "Copy", r);
    reload_keep(name);
}

static void do_info(void)
{
    if (nents == 0)
        return;
    fent_t *f = &ents[sel];
    char p[512], m[256], sz[16], nm[40];
    sel_path(p, sizeof p);
    ak_fit(nm, sizeof nm, f->name, 36);
    cz_stat_t st;
    memset(&st, 0, sizeof st);
    cz_stat(p, &st);
    if (f->is_dir) {
        u64 bytes = 0;
        int files = 0;
        ak_busy("Info", "Counting...", -1, 0);
        fops_tree_size(p, &bytes, &files);
        ak_fmt_size(sz, sizeof sz, bytes);
        snprintf(m, sizeof m, "%s\nFolder: %d file%s, %s", nm, files, files == 1 ? "" : "s", sz);
    } else {
        ak_fmt_size(sz, sizeof sz, st.size ? st.size : f->size);
        snprintf(m, sizeof m, "%s\nSize: %s (%llu bytes)", nm, sz, (unsigned long long)(st.size ? st.size : f->size));
    }
    if (st.mtime > 0) {
        ak_tm_t tm;
        ak_time_split(st.mtime + (i64)ak_tz_minutes() * 60, &tm);
        size_t l = strlen(m);
        snprintf(m + l, sizeof m - l, "\nModified: %04d-%02d-%02d %02d:%02d", tm.year, tm.mon, tm.mday, tm.hour,
                 tm.min);
    }
    ak_message("Info", m);
}

static void do_eject(void)
{
    int r = cz_sd_eject(false);
    if (r == -CZ_EBUSY) {
        if (!ak_confirm("Eject SD card", "A program has files open on the card. Close them and eject?"))
            return;
        r = cz_sd_eject(true);
    }
    if (r < 0)
        err_msg("Eject", r);
}

enum { A_OPEN, A_PLAY, A_PLAYDIR, A_TEXT, A_HEX, A_MUSIC, A_RENAME, A_DELETE, A_COPY, A_CUT, A_PASTE,
       A_MKDIR, A_INFO, A_HIDDEN, A_EJECT };

static void action_menu(void)
{
    const char *items[16];
    int acts[16], n = 0;
    bool any = nents > 0;
    fent_t *f = any ? &ents[sel] : NULL;
#define ADD(a, s) do { items[n] = (s); acts[n++] = (a); } while (0)
    if (f && f->is_dir)
        ADD(A_OPEN, "Open folder");
    if (f && f->type == AK_FT_AUDIO) {
        ADD(A_PLAY, "Play");
        ADD(A_PLAYDIR, "Play all in this folder");
    } else if (f && f->is_dir) {
        ADD(A_PLAYDIR, "Play folder");
    }
    if (f && !f->is_dir) {
        ADD(A_TEXT, "View as text");
        ADD(A_HEX, "View as hex");
    }
    if (f && f->type == AK_FT_AUDIO && cz_app_find("music"))
        ADD(A_MUSIC, "Open Music app");
    if (clip.valid)
        ADD(A_PASTE, "Paste here");
    if (f) {
        ADD(A_COPY, "Copy");
        ADD(A_CUT, "Cut (move)");
        ADD(A_RENAME, "Rename");
        ADD(A_DELETE, "Delete");
    }
    ADD(A_MKDIR, "New folder");
    if (f)
        ADD(A_INFO, "Info");
    ADD(A_HIDDEN, show_hidden ? "Hide hidden files" : "Show hidden files");
    ADD(A_EJECT, "Eject SD card");
#undef ADD
    char title[48];
    ak_fit(title, sizeof title, f ? f->name : ak_basename(cwd), 30);
    int c = ak_menu(title, items, n, 0);
    if (c < 0 || cz_ui_should_quit())
        return;
    char p[512];
    switch (acts[c]) {
    case A_OPEN: open_entry(); break;
    case A_PLAY: play(false); break;
    case A_PLAYDIR: play(true); break;
    case A_TEXT: sel_path(p, sizeof p); fv_view(p, false); break;
    case A_HEX: sel_path(p, sizeof p); fv_view(p, true); break;
    case A_MUSIC: play(false); cz_app_launch("music", NULL); break;
    case A_RENAME: do_rename(); break;
    case A_DELETE: do_delete(); break;
    case A_COPY: do_clip(false); break;
    case A_CUT: do_clip(true); break;
    case A_PASTE: do_paste(); break;
    case A_MKDIR: do_mkdir(); break;
    case A_INFO: do_info(); break;
    case A_HIDDEN:
        show_hidden = !show_hidden;
        reload_keep(NULL);
        break;
    case A_EJECT: do_eject(); break;
    }
}

static void jump_letter(u32 ch)
{
    if (ch >= 'A' && ch <= 'Z')
        ch += 32;
    for (int n = 1; n <= nents; n++) {
        int i = (sel + n) % nents;
        u32 c = (u8)ents[i].name[0];
        if (c >= 'A' && c <= 'Z')
            c += 32;
        if (c == ch) {
            move_to(i);
            return;
        }
    }
}

/* ---------------------------------------------------------------- main --- */
static void files_main(void *arg)
{
    cz_stat_t st;
    cz_stat(ROOT, &st);                 /* looks for a card if there is none */
    bool mounted = cz_is_mounted(ROOT);
    u32 gen = cz_sd_media_gen();
    if (arg) {                          /* optional start folder */
        snprintf(cwd, sizeof cwd, "%s", (const char *)arg);
    }
    if (!ak_path_inside(cwd, ROOT))
        snprintf(cwd, sizeof cwd, ROOT);
    if (mounted) {
        load_dir();
        /* the remembered folder may be gone: walk up */
        while (load_err == -CZ_ENOENT && go_up())
            ;
        fix_scroll();
    }
    draw_all();
    cz_gfx_present();
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, mounted ? mq_timeout() : -1);
        if (type == CZ_UI_EV_QUIT || cz_ui_should_quit())
            break;
        bool now_mounted = cz_is_mounted(ROOT);
        if (now_mounted != mounted || (mounted && gen != cz_sd_media_gen())) {
            mounted = now_mounted;
            gen = cz_sd_media_gen();
            snprintf(cwd, sizeof cwd, ROOT);
            if (mounted)
                load_dir();
            else
                free_entries();
            draw_all();
            cz_gfx_present();
            continue;
        }
        if (type == CZ_UI_EV_REDRAW) {
            draw_all();
            cz_gfx_present();
            continue;
        }
        if (type == CZ_UI_EV_NONE || type == CZ_UI_EV_TICK) {
            mq_step();
            continue;
        }
        if (!ak_key_down(&ev))
            continue;
        const cz_key_event_t *k = &ev.key;
        bool full = false;       /* full redraw after dialogs / folder changes */
        bool press = k->action == CZ_KEY_PRESSED;
        bool ctrl = k->mods & CZ_MOD_CTRL;
        if (!mounted) {
            if (press && ak_key_is_back(k))
                break;
            if (press && k->code == CZ_KEY_ENTER) {
                int r = cz_sd_mount(NULL);  /* the redraw it asks for shows the card */
                if (r < 0)
                    ak_toast(r == -CZ_EBUSY ? "A PC has the card over USB" : "No card found");
                cz_ui_request_redraw();
            }
            continue;
        }
        if (ctrl && press) {
            switch (k->ch | 0x20) {
            case 'c': do_clip(false); full = true; break;
            case 'x': do_clip(true); full = true; break;
            case 'v': do_paste(); full = true; break;
            case 'r': do_rename(); full = true; break;
            case 'n': do_mkdir(); full = true; break;
            case 'd': do_delete(); full = true; break;
            case 'p': play(true); break;
            case 'h': show_hidden = !show_hidden; reload_keep(NULL); full = true; break;
            case 'i': do_info(); full = true; break;
            }
        } else {
            switch (k->code) {
            case CZ_KEY_UP:
                move_to(sel > 0 ? sel - 1 : (press ? nents - 1 : 0));
                break;
            case CZ_KEY_DOWN:
                move_to(sel < nents - 1 ? sel + 1 : (press ? 0 : sel));
                break;
            case CZ_KEY_PAGEUP:
                move_to(CZ_MAX(0, sel - (VISIBLE - 1)));
                break;
            case CZ_KEY_PAGEDOWN:
                move_to(CZ_MIN(nents - 1, sel + (VISIBLE - 1)));
                break;
            case CZ_KEY_HOME:
                move_to(0);
                break;
            case CZ_KEY_END:
                move_to(nents - 1);
                break;
            case CZ_KEY_RIGHT:
                if (press && nents && ents[sel].is_dir) {
                    go_into(ents[sel].name);
                    full = true;
                }
                break;
            case CZ_KEY_ENTER:
                if (press) {
                    open_entry();
                    full = true;
                }
                break;
            case CZ_KEY_TAB:
            case CZ_KEY_MENU:
                if (press) {
                    action_menu();
                    full = true;
                }
                break;
            case CZ_KEY_DELETE:
                if (press) {
                    do_delete();
                    full = true;
                }
                break;
            case CZ_KEY_LEFT:
            case CZ_KEY_BACKSPACE:
                if (press && go_up())
                    full = true;
                break;
            case CZ_KEY_ESC:
                if (press) {
                    if (!go_up())
                        goto out;
                    full = true;
                }
                break;
            default:
                if (k->code == CZ_KEY_SPACE && press) {
                    action_menu();
                    full = true;
                } else if (press && k->ch > ' ' && k->ch < 0x7f && !(k->mods & (CZ_MOD_ALT | CZ_MOD_FN))) {
                    jump_letter(k->ch);
                }
                break;
            }
        }
        if (cz_ui_should_quit())
            break;
        if (full && !cz_is_mounted(ROOT)) {
            cz_ui_request_redraw();     /* ejected or pulled: the next round shows it */
            continue;
        }
        if (full) {
            fix_scroll();
            draw_all();
        }
        cz_gfx_present();
    }
out:
    if (nents)
        snprintf(want_sel, sizeof want_sel, "%s", ents[sel].name);
    free_entries();
}

CZ_APP(files, .title = "Files", .main = files_main, .glyph = 'F', .color = CZ_RGB(230, 150, 30), .order = 20);
