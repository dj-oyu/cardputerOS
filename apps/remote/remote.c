/* Remote app: an infrared remote control that learns.
 *
 * The first screen lists the remotes, one .ir file each in /sd/remotes (the
 * Flipper Zero's text format, so files from elsewhere work too).  A remote
 * opens as the key pad: the 7 x 4 keys in the middle of the keyboard, each of
 * them sends its button at once and repeats it while held; a free key learns one.
 * Tab opens the button list to edit them: N learns a new button from another
 * remote control, R learns the selected one again, K gives it another key.
 * Every change is saved at once.  An air conditioner is a preset instead: a
 * screen with its state (mode, temperature, fan), sent as a whole after each
 * change.  The receiver is on only while the
 * learning screen waits.  Docs: docs/modules/ir.md. */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/ir.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appkit.h"

#define MAX_REMOTES (AK_MAX_ROWS - 2)
#define LEARN_MS    30000
#define TICK_MS     100
enum { R_NEW = 1, R_FILES, R_FILE0 = 100 };

/* the button list */
#define COLS  3
#define ROWS  5
#define CW    101
#define CH    26
#define GX(c) (5 + (c) * (CW + 3))
#define GY(r) (CZ_UI_APP_Y + 3 + (r) * (CH + 2))

/* the key pad: CZ_IR_KEYS as they lie on the keyboard */
#define PX(c) (3 + (c) * 45)
#define PY(r) (CZ_UI_APP_Y + 2 + (r) * 36)
#define PW    44
#define PH    35
static const u16 pad_rows[] = { CZ_KEY_4, CZ_KEY_E, CZ_KEY_D, CZ_KEY_Z };   /* consecutive key codes from here */

static struct {
    char name[MAX_REMOTES][48];      /* without .ir */
    int  n;
    cz_ir_remote_t r;                /* the open one */
    char path[CZ_PATH_MAX];
    const char *title;
    int  sel, top;                   /* top: first row shown */
    cz_key_event_t next;             /* pressed while another key was sending; code 0: none */
    u32  cap[CZ_IR_MAX_RAW];
} A;

static const cz_theme_t *T(void) { return cz_theme(); }

static const char *err_text(int e)
{
    return e == -CZ_ENOSPC ? "Too large, or the card is full." : e == -CZ_EINVAL ? "This is not a valid .ir file."
         : e == -CZ_ENOSYS ? "This protocol is not supported." : strerror(-e);
}

/* ---- files ------------------------------------------------------------------------ */
static int by_name(const void *a, const void *b) { return ak_natcmp(a, b); }

static void remote_path(char *out, size_t n, const char *name) { snprintf(out, n, CZ_IR_DIR "/%s.ir", name); }

static void scan(void)
{
    A.n = 0;
    cz_dir_t *d;
    cz_dirent_t *e = malloc(sizeof(*e));
    if (!e || cz_opendir(CZ_IR_DIR, &d) < 0) {
        free(e);
        return;
    }
    while (A.n < MAX_REMOTES && cz_readdir(d, e) == 1) {
        size_t l = strlen(e->name);
        if (e->is_dir || e->name[0] == '.' || strcasecmp(ak_ext(e->name), "ir") || l - 3 >= sizeof(A.name[0]))
            continue;
        snprintf(A.name[A.n++], sizeof(A.name[0]), "%.*s", (int)(l - 3), e->name);
    }
    cz_closedir(d);
    free(e);
    qsort(A.name, (size_t)A.n, sizeof(A.name[0]), by_name);
}

static bool save(void)
{
    int r = cz_ir_save(A.path, &A.r);
    if (r < 0)
        ak_message("Not saved", err_text(r));
    return r == 0;
}

/* Ask for a name; false when cancelled or empty. */
static bool ask_name(const char *title, char *buf, size_t n)
{
    if (ak_input(title, "Name", buf, n, false) < 0)
        return false;
    char *s = buf;
    while (*s == ' ')
        s++;
    memmove(buf, s, strlen(s) + 1);
    for (size_t l = strlen(buf); l && buf[l - 1] == ' '; l--)
        buf[l - 1] = 0;
    return buf[0] != 0;
}

/* ... for a remote: a file name that is free (or keep, the current one). */
static bool ask_remote_name(const char *title, char *buf, size_t n, const char *keep)
{
    char p[CZ_PATH_MAX];
    cz_stat_t st;
    while (ask_name(title, buf, n)) {
        remote_path(p, sizeof(p), buf);
        if (!ak_valid_filename(buf) || buf[0] == '.' || strpbrk(buf, "\\:*?\"<>|"))
            ak_message(title, "A name cannot start with a dot or contain \\ / : * ? \" < > |");
        else if ((!keep || strcasecmp(buf, keep)) && cz_stat(p, &st) == 0)
            ak_message(title, "There is a remote with this name.");
        else
            return true;
    }
    return false;
}

/* ---- learning ------------------------------------------------------------------------ */
static void learn_frame(const char *title, const char *footer)
{
    cz_ui_set_title(title);
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, T()->bg);
    ak_draw_footer(footer);
}

/* A remote control and the waves that leave it. */
static void draw_waiting(int tick, int left_s, bool noise)
{
    const cz_theme_t *t = T();
    int cy = CZ_UI_APP_Y + 40, x = 108;
    cz_gfx_fill_rect(0, CZ_UI_APP_Y + 8, CZ_LCD_WIDTH, 64, t->bg);
    cz_gfx_round_rect(x, cy - 11, 50, 22, 6, t->panel, true);
    cz_gfx_round_rect(x, cy - 11, 50, 22, 6, t->border, false);
    for (int i = 0; i < 6; i++)
        cz_gfx_fill_rect(x + 9 + i % 3 * 9, cy - 5 + i / 3 * 7, 5, 3, t->dim);
    cz_gfx_circle(x + 42, cy, 2, t->warn, true);
    for (int i = 0; i < 3; i++) {
        int r = 12 + 12 * i;                   /* an arc of +-45 degrees, from points */
        cz_color_t c = tick / 3 % 4 > i ? t->accent : t->panel;
        for (int dy = -r * 7 / 10; dy <= r * 7 / 10; dy++) {
            int dx = r;
            while (dx * dx + dy * dy > r * r)
                dx--;
            cz_gfx_fill_rect(x + 48 + dx, cy + dy, 2, 1, c);
        }
    }
    char b[64];
    cz_gfx_fill_rect(0, CZ_UI_APP_Y + 112, CZ_LCD_WIDTH, 10, t->bg);
    if (noise)
        snprintf(b, sizeof(b), "No clear signal: hold it closer and try again");
    else
        snprintf(b, sizeof(b), "%d s", left_s);
    cz_gfx_text_center(CZ_UI_APP_Y + 112, b, &cz_font_6x8, noise ? t->warn : t->dim, t->bg);
    cz_gfx_present();
}

/* The start of the signal as a waveform. */
static void draw_wave(const u32 *d, int n, int y, int h)
{
    const cz_theme_t *t = T();
    int x0 = 12, w = CZ_LCD_WIDTH - 24;
    u32 total = 0;
    int m = 0;
    while (m < n && !(m & 1 && d[m] > 9000))   /* the first frame */
        total += d[m++];
    total = CZ_CLAMP(total, 1u, 70000u);
    cz_gfx_round_rect(x0 - 6, y - 6, w + 12, h + 12, 5, t->panel, true);
    cz_gfx_hline(x0, y + h - 1, w, t->dim);
    u32 at = 0;
    for (int i = 0; i < m && at < total; i++) {
        int a = x0 + (int)((u64)at * (u32)w / total);
        at += d[i];
        int b = x0 + (int)((u64)CZ_MIN(at, total) * (u32)w / total);
        if (!(i & 1))
            cz_gfx_fill_rect(a, y, CZ_MAX(b - a, 1), h, t->accent);
    }
}

enum { L_CANCEL = 0, L_OK, L_QUIT };

/* Wait for a signal: L_OK with *s and the capture (A.cap, *n), L_CANCEL, L_QUIT. */
static int wait_signal(const char *name, cz_ir_signal_t *s, int *n)
{
    int r = cz_ir_rx_open();
    if (r < 0) {
        ak_message("Learning", r == -CZ_EBUSY ? "The infrared receiver is in use." : strerror(-r));
        return cz_ui_should_quit() ? L_QUIT : L_CANCEL;
    }
    u64 end = cz_time_ms() + LEARN_MS, noise_until = 0;
    int res = -1;
    bool full = true;
    cz_ui_set_tick(TICK_MS);
    for (int tick = 0; res < 0;) {
        if (full) {
            char b[80];
            learn_frame("Learning", "Esc cancel");
            snprintf(b, sizeof(b), "Press \"%s\" on your remote", name);
            cz_gfx_text_center(CZ_UI_APP_Y + 76, b, &cz_font_8x16, T()->fg, T()->bg);
            cz_gfx_text_center(CZ_UI_APP_Y + 96, "Point it at this device from 5 to 20 cm away", &cz_font_6x8, T()->dim,
                               T()->bg);
            full = false;
        }
        u64 now = cz_time_ms();
        if (now >= end) {
            cz_ui_set_tick(0);
            cz_ir_rx_close();
            ak_message("Learning", "No signal received.");
            return cz_ui_should_quit() ? L_QUIT : L_CANCEL;
        }
        draw_waiting(tick, (int)((end - now + 999) / 1000), now < noise_until);
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, (int)(end - now));   /* no ticks while the display is off */
        if (type == CZ_UI_EV_QUIT)
            res = L_QUIT;
        else if (type == CZ_UI_EV_REDRAW)
            full = true;
        else if (ak_key_down(&ev) && ak_key_is_back(&ev.key))
            res = L_CANCEL;
        else if (type == CZ_UI_EV_TICK) {
            tick++;
            *n = cz_ir_rx_read(A.cap, CZ_IR_MAX_RAW, 0);
            if (*n > 0 && cz_ir_learn(A.cap, *n, s) == 0)
                res = L_OK;
            else if (*n > 4)
                noise_until = cz_time_ms() + 2500;     /* single flashes are the lamps in the room */
        }
    }
    cz_ui_set_tick(0);
    cz_ir_rx_close();
    return res;
}

/* Learn one signal for the button name, with a look at it and a test. */
static int learn(const char *name, cz_ir_signal_t *s)
{
    for (;;) {
        int n = 0, res = wait_signal(name, s, &n);
        if (res != L_OK)
            return res;
        bool full = true;
        const char *note = "Aim at the appliance and press T to try it";
        for (;;) {
            if (full) {
                char b[80];
                learn_frame("Signal received", "Enter keep  T test  R again  Esc cancel");
                draw_wave(A.cap, n, CZ_UI_APP_Y + 18, 44);
                cz_ir_describe(s, b, sizeof(b));
                cz_gfx_text_center(CZ_UI_APP_Y + 80, b, &cz_font_8x16, T()->fg, T()->bg);
                cz_gfx_text_center(CZ_UI_APP_Y + 108, note, &cz_font_6x8, T()->dim, T()->bg);
                cz_gfx_present();
                full = false;
            }
            cz_ui_event_t ev;
            int type = cz_ui_get_event(&ev, -1);
            if (type == CZ_UI_EV_QUIT) {
                cz_ir_signal_free(s);
                return L_QUIT;
            }
            if (type == CZ_UI_EV_REDRAW)
                full = true;
            if (!ak_key_down(&ev) || ev.key.action != CZ_KEY_PRESSED)
                continue;
            if (ev.key.ch == 't' || ev.key.ch == 'T') {
                int r = cz_ir_send(s, NULL, NULL);
                note = r < 0 ? "Sending failed" : "Sent. Did the device react?";
                full = true;
            } else if (ev.key.ch == 'r' || ev.key.ch == 'R') {
                cz_ir_signal_free(s);
                break;
            } else if (ak_key_is_back(&ev.key)) {
                cz_ir_signal_free(s);
                return L_CANCEL;
            } else if (ak_key_is_enter(&ev.key)) {
                return L_OK;
            }
        }
    }
}

/* ---- the buttons of a remote ------------------------------------------------------------ */
static void draw_cell(int i, bool sending)
{
    const cz_theme_t *t = T();
    int row = i / COLS - A.top;
    if (row < 0 || row >= ROWS || i > A.r.n)
        return;
    int x = GX(i % COLS), y = GY(row);
    bool sel = i == A.sel, add = i == A.r.n;
    bool dead = !add && A.r.b[i].sig.proto == CZ_IR_UNSUPPORTED;
    cz_color_t bg = sending ? t->warn : sel ? t->sel_bg : add ? t->bg : t->panel;
    cz_color_t fg = sending ? t->bg : sel ? t->sel_fg : add || dead ? t->dim : t->fg;
    cz_gfx_fill_rect(x, y, CW, CH, t->bg);
    cz_gfx_round_rect(x, y, CW, CH, 6, bg, true);
    if (add && !sel)
        cz_gfx_round_rect(x, y, CW, CH, 6, t->border, false);
    const char *s = add ? "+ Learn" : A.r.b[i].name;
    const cz_font_t *f = &cz_font_8x16;
    int w = cz_gfx_text_width(s, f), max = CW - 20, fh = 16;   /* the key is in the corner */
    if (w > max) {
        f = &cz_font_6x8;
        fh = 8;
        w = cz_gfx_text_width(s, f);
    }
    ak_text_fit(x + (CW - CZ_MIN(w, max)) / 2, y + (CH - fh) / 2, s, max, f, fg, bg);
    if (!add && A.r.b[i].key) {
        char k[2] = { A.r.b[i].key };
        cz_gfx_text(x + 4, y + 2, k, &cz_font_5x7, sending || sel ? fg : t->accent, bg);
    }
}

static void draw_grid(void)
{
    const cz_theme_t *t = T();
    int rows = A.r.n / COLS + 1, row = A.sel / COLS;
    A.top = CZ_CLAMP(A.top, row - ROWS + 1, row);
    cz_ui_set_title(A.title);
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, t->bg);
    for (int i = A.top * COLS; i < (A.top + ROWS) * COLS; i++)
        draw_cell(i, false);
    if (rows > ROWS) {
        int h = ROWS * (CH + 2) - 2, th = CZ_MAX(h * ROWS / rows, 12);
        cz_gfx_fill_rect(CZ_LCD_WIDTH - 2, GY(0) + (h - th) * A.top / (rows - ROWS), 2, th, t->dim);
    }
    ak_draw_footer(A.sel == A.r.n ? "Enter learn a button  Esc back"
                                  : "N new  R again  E rename  K key  D delete  Tab pad");
    cz_gfx_present();
}

typedef struct {
    u16  code;                       /* the key that is down */
    u64  since;
} held_t;

/* cz_ir_held_fn: is the key that sends still down?  Other events of that time
 * are dropped, but for the redraw that follows anyway. */
static bool key_held(void *arg, int wait_ms)
{
    held_t *h = arg;
    u64 end = cz_time_ms() + (u64)wait_ms;
    if (cz_time_ms() - h->since > 10000)       /* a release that got lost */
        return false;
    for (;;) {
        u64 now = cz_time_ms();
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, now < end ? (int)(end - now) : 0);
        if (type == CZ_UI_EV_NONE)
            return true;
        if (type == CZ_UI_EV_QUIT)
            return false;
        if (type == CZ_UI_EV_KEY && ev.key.code == h->code && ev.key.action == CZ_KEY_RELEASED)
            return false;
        if (type == CZ_UI_EV_KEY && ev.key.code != h->code && ev.key.action == CZ_KEY_PRESSED) {
            A.next = ev.key;                   /* its turn comes right after */
            return false;
        }
    }
}

static void send(u16 key)
{
    held_t h = { .code = key, .since = cz_time_ms() };
    cz_gfx_present();
    int r = cz_ir_send(&A.r.b[A.sel].sig, key ? key_held : NULL, &h);
    if (r < 0)
        ak_message("Not sent", err_text(r));
}

/* A new button (at < 0) for a key (0: a free one), or a new signal for button at. */
static int learn_button(int at, char key)
{
    char name[CZ_IR_NAME_MAX] = "";
    cz_ir_signal_t s;
    if (at < 0) {
        if (A.r.n >= CZ_IR_MAX_BUTTONS) {
            ak_message("Learning", "This remote is full.");
            return L_CANCEL;
        }
        if (!ask_name("New button", name, sizeof(name)))
            return cz_ui_should_quit() ? L_QUIT : L_CANCEL;
    } else {
        snprintf(name, sizeof(name), "%s", A.r.b[at].name);
    }
    int res = learn(name, &s);
    if (res != L_OK)
        return res;
    if (at >= 0) {
        cz_ir_signal_free(&A.r.b[at].sig);
        A.r.b[at].sig = s;
    } else {
        int r = cz_ir_remote_add(&A.r, name, &s);
        if (r < 0) {
            cz_ir_signal_free(&s);
            ak_message("Learning", strerror(-r));
            return L_CANCEL;
        }
        A.sel = A.r.n - 1;
        A.r.b[A.sel].key = key ? key : cz_ir_key_free(&A.r);
    }
    if (save())
        ak_toast("Saved");
    return L_OK;
}

/* ---- the key pad ------------------------------------------------------------------------- */
/* The place of key number i of CZ_IR_KEYS. */
static void pad_place(int i, int *x, int *y)
{
    *x = PX(i % CZ_IR_KEY_COLS);
    *y = PY(i / CZ_IR_KEY_COLS);
}

/* The key's place on the keyboard counts, not the character; 0: no such key. */
static char pad_char(const cz_key_event_t *k)
{
    if (k->mods & (CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_FN | CZ_MOD_SYM))
        return 0;
    for (int r = 0; r < (int)CZ_ARRAY_SIZE(pad_rows); r++)
        if (k->code >= pad_rows[r] && k->code < pad_rows[r] + CZ_IR_KEY_COLS)
            return CZ_IR_KEYS[r * CZ_IR_KEY_COLS + k->code - pad_rows[r]];
    return 0;
}

/* A name in up to three short lines, broken at spaces where that works. */
static void pad_text(int x, int y, const char *s, cz_color_t fg, cz_color_t bg)
{
    const cz_font_t *f = &cz_font_6x8;
    char line[3][CZ_IR_NAME_MAX];
    int n = 0, max = PW - 2;
    while (*s == ' ')
        s++;
    for (; *s && n < 3; n++) {
        size_t len = 0, brk = 0, l = strlen(s);
        while (len < l) {
            size_t c = len + 1;
            while (c < l && ((u8)s[c] & 0xC0) == 0x80)
                c++;
            if (cz_gfx_text_width_n(s, c, f) > max)
                break;
            len = c;
            if (s[len] == ' ' || !s[len])
                brk = len;
        }
        if (brk)
            len = brk;
        len = CZ_CLAMP(len, 1u, sizeof(line[0]) - 1);
        memcpy(line[n], s, len);
        line[n][len] = 0;
        for (s += len; *s == ' '; s++)
            ;
    }
    y += (24 - n * 8) / 2;
    for (int i = 0; i < n; i++)
        cz_gfx_text(x + (PW - cz_gfx_text_width(line[i], f)) / 2, y + i * 8, line[i], f, fg, bg);
}

static void draw_pad_key(int i, bool sending)
{
    const cz_theme_t *t = T();
    int x, y, b = cz_ir_key_find(&A.r, CZ_IR_KEYS[i]);
    char k[2] = { CZ_IR_KEYS[i] };
    pad_place(i, &x, &y);
    cz_color_t bg = sending ? t->warn : b >= 0 ? t->panel : t->bg;
    cz_gfx_fill_rect(x, y, PW, PH, t->bg);
    cz_gfx_round_rect(x, y, PW, PH, 4, b >= 0 ? bg : t->panel, b >= 0);
    cz_gfx_text(x + 3, y + 2, k, &cz_font_5x7, sending ? t->bg : b >= 0 ? t->accent : t->dim, bg);
    if (b >= 0)
        pad_text(x, y + 10, A.r.b[b].name,
                 sending ? t->bg : A.r.b[b].sig.proto == CZ_IR_UNSUPPORTED ? t->dim : t->fg, bg);
}

static void draw_pad(const char *title, const char *footer)
{
    cz_ui_set_title(title);
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, T()->bg);
    for (int i = 0; CZ_IR_KEYS[i]; i++)
        draw_pad_key(i, false);
    ak_draw_footer(footer);
    cz_gfx_present();
}

static char pad_at(int px, int py)
{
    for (int i = 0; CZ_IR_KEYS[i]; i++) {
        int x, y;
        pad_place(i, &x, &y);
        if (px >= x && px < x + PW && py >= y && py < y + PH)
            return CZ_IR_KEYS[i];
    }
    return 0;
}

/* Give button at another key; the button that has it takes the old one. */
static int choose_key(int at)
{
    char title[CZ_IR_NAME_MAX + 16];
    snprintf(title, sizeof(title), "Key for %s", A.r.b[at].name);
    bool was = cz_ui_set_text_input(true);
    int res = -1;
    draw_pad(title, "Press the new key  Esc cancel");
    while (res < 0) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        char key = 0;
        if (type == CZ_UI_EV_QUIT)
            res = L_QUIT;
        else if (type == CZ_UI_EV_REDRAW)
            draw_pad(title, "Press the new key  Esc cancel");
        else if (type == CZ_UI_EV_POINTER && ev.ptr.pressed == CZ_PTR_LEFT)
            key = pad_at(ev.ptr.x, ev.ptr.y);
        else if (type == CZ_UI_EV_POINTER && ev.ptr.pressed)
            res = L_CANCEL;
        else if (type == CZ_UI_EV_KEY && ev.key.action == CZ_KEY_PRESSED && !(key = pad_char(&ev.key)) &&
                 ak_key_is_back(&ev.key))
            res = L_CANCEL;
        if (key) {
            int other = cz_ir_key_find(&A.r, key);
            if (other >= 0)
                A.r.b[other].key = A.r.b[at].key;
            A.r.b[at].key = key;
            save();
            res = L_OK;
        }
    }
    cz_ui_set_text_input(was);
    return res;
}

static int grid_key(const cz_key_event_t *k)
{
    int n = A.r.n + 1;                         /* with "+ Learn" */
    bool press = k->action == CZ_KEY_PRESSED, on = A.sel < A.r.n;
    int ch = k->ch >= 'A' && k->ch <= 'Z' ? (int)k->ch + 32 : (int)k->ch;
    switch (k->code) {
    case CZ_KEY_LEFT:
        A.sel = CZ_MAX(A.sel - 1, 0);
        return AK_STAY;
    case CZ_KEY_RIGHT:
        A.sel = CZ_MIN(A.sel + 1, n - 1);
        return AK_STAY;
    case CZ_KEY_UP:
        if (A.sel >= COLS)
            A.sel -= COLS;
        return AK_STAY;
    case CZ_KEY_DOWN:
        if (A.sel / COLS < (n - 1) / COLS)
            A.sel = CZ_MIN(A.sel + COLS, n - 1);
        return AK_STAY;
    default:
        break;
    }
    if (!press)
        return AK_STAY;
    if (ak_key_is_back(k) || k->code == CZ_KEY_TAB)
        return AK_BACK;
    int res = L_OK;
    if (ak_key_is_enter(k)) {
        if (on) {
            draw_cell(A.sel, true);
            send(k->code);
        } else {
            res = learn_button(-1, 0);
        }
    } else if (ch == 'n') {
        res = learn_button(-1, 0);
    } else if (ch == 'r' && on) {
        res = learn_button(A.sel, 0);
    } else if (ch == 'k' && on) {
        res = choose_key(A.sel);
    } else if (ch == 'e' && on) {
        char name[CZ_IR_NAME_MAX];
        snprintf(name, sizeof(name), "%s", A.r.b[A.sel].name);
        if (ask_name("Rename button", name, sizeof(name))) {
            snprintf(A.r.b[A.sel].name, sizeof(A.r.b[A.sel].name), "%s", name);
            save();
        }
    } else if (ch == 'd' && on) {
        if (ak_confirm("Delete button?", A.r.b[A.sel].name)) {
            cz_ir_remote_remove(&A.r, A.sel);
            save();
        }
    }
    return res == L_QUIT ? AK_QUIT : AK_STAY;
}

/* A click selects a button and sends it; the wheel scrolls, right goes back. */
static int grid_pointer(const cz_ui_pointer_t *p)
{
    cz_key_event_t k = { .action = CZ_KEY_PRESSED };
    if (p->wheel) {
        k.code = p->wheel > 0 ? CZ_KEY_UP : CZ_KEY_DOWN;
        return grid_key(&k);
    }
    if (p->pressed == CZ_PTR_RIGHT || p->pressed == CZ_PTR_BACK)
        return AK_BACK;
    if (p->pressed != CZ_PTR_LEFT)
        return AK_STAY;
    for (int i = A.top * COLS; i <= A.r.n && i < (A.top + ROWS) * COLS; i++) {
        int x = GX(i % COLS), y = GY(i / COLS - A.top);
        if (p->x < x || p->x >= x + CW || p->y < y || p->y >= y + CH)
            continue;
        A.sel = i;
        draw_grid();
        if (i < A.r.n) {
            draw_cell(i, true);
            send(0);
        } else if (learn_button(-1, 0) == L_QUIT) {
            return AK_QUIT;
        }
        break;
    }
    return AK_STAY;
}

/* The button list, until Tab or Esc: AK_BACK, AK_QUIT. */
static int edit_buttons(void)
{
    int res = AK_STAY;
    draw_grid();
    while (res == AK_STAY) {
        cz_ui_event_t ev;
        int type = CZ_UI_EV_KEY;
        if (A.next.code)
            ev = (cz_ui_event_t){ .type = CZ_UI_EV_KEY, .key = A.next };
        else
            type = cz_ui_get_event(&ev, -1);
        A.next.code = 0;
        if (type == CZ_UI_EV_QUIT)
            res = AK_QUIT;
        else if (type == CZ_UI_EV_POINTER)
            res = grid_pointer(&ev.ptr);
        else if (ak_key_down(&ev))
            res = grid_key(&ev.key);
        else if (type != CZ_UI_EV_REDRAW)
            continue;
        if (cz_ui_should_quit())
            res = AK_QUIT;
        if (res == AK_STAY)
            draw_grid();
    }
    return res;
}

/* A key of the pad: send its button (code: the key that is held, 0 = a click),
 * or learn one for a free key. */
static int pad_press(char key, u16 code)
{
    int i = (int)(strchr(CZ_IR_KEYS, key) - CZ_IR_KEYS), b = cz_ir_key_find(&A.r, key);
    if (b < 0)
        return learn_button(-1, key) == L_QUIT ? AK_QUIT : AK_STAY;
    A.sel = b;
    draw_pad_key(i, true);
    ak_draw_footer(A.r.b[b].name);             /* in full */
    send(code);
    return AK_STAY;
}

/* ---- air conditioners -------------------------------------------------------------------- */
#define AC_SETTLE_MS 350                       /* several quick keys become one signal */
#define AC_ROW_X 172
#define AC_ROW_Y(i) (CZ_UI_APP_Y + 8 + (i) * 40)
#define AC_ROW_W 140
#define AC_ROW_H 34
enum { AC_POWER = 0, AC_MODE, AC_FAN, AC_ROWS };

/* A digit in seven segments, 34 x 64. */
static void seven_seg(int x, int y, int digit, cz_color_t c)
{
    static const u8 seg[] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
    static const struct { u8 x, y, w, h; } at[] = {
        { 4, 0, 26, 6 }, { 28, 4, 6, 26 }, { 28, 34, 6, 26 }, { 4, 58, 26, 6 },
        { 0, 34, 6, 26 }, { 0, 4, 6, 26 }, { 4, 29, 26, 6 },
    };
    for (int i = 0; i < 7; i++)
        if (digit < 0 ? i == 6 : seg[digit] >> i & 1)          /* -1: a dash */
            cz_gfx_round_rect(x + at[i].x, y + at[i].y, at[i].w, at[i].h, 3, c, true);
}

static void draw_ac(bool sending)
{
    static const char *const modes[] = { "Auto", "Cool", "Heat", "Dry", "Fan only" };
    static const char *const fans[] = { "Auto", "Low", "Medium", "High" };
    static const char *const labels[] = { "Power  Enter", "Mode  Left/Right", "Fan  W" };
    const cz_theme_t *t = T();
    const cz_ir_ac_t *a = &A.r.ac;
    cz_color_t mode_col[] = { t->ok, t->accent, t->warn, t->ok, t->fg };
    cz_color_t c = a->on ? mode_col[a->mode] : t->dim;
    int y = CZ_UI_APP_Y + 8, h = AC_ROW_Y(AC_ROWS - 1) + AC_ROW_H - y;
    cz_ui_set_title(A.title);
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, t->bg);
    cz_gfx_round_rect(8, y, 156, h, 8, t->panel, true);
    cz_gfx_text(18, y + 7, cz_ir_ac_brand_name(a->brand), &cz_font_6x8, t->dim, t->panel);
    bool temp = cz_ir_ac_has_temp(a);
    seven_seg(34, y + 24, temp ? a->temp / 10 : -1, c);
    seven_seg(76, y + 24, temp ? a->temp % 10 : -1, c);
    if (temp) {
        cz_gfx_circle(119, y + 28, 3, c, false);
        cz_gfx_text(125, y + 24, "C", &cz_font_8x16, c, t->panel);
    }
    const char *note = sending ? "Sending" : a->on ? "S sends it again" : "Off: Enter turns it on";
    cz_gfx_text(18, y + h - 14, note, &cz_font_6x8, sending ? t->warn : t->dim, t->panel);
    const char *val[] = { a->on ? "On" : "Off", modes[a->mode], fans[a->fan] };
    for (int i = 0; i < AC_ROWS; i++) {
        int ry = AC_ROW_Y(i);
        cz_gfx_round_rect(AC_ROW_X, ry, AC_ROW_W, AC_ROW_H, 6, t->panel, true);
        cz_gfx_text(AC_ROW_X + 9, ry + 4, labels[i], &cz_font_6x8, t->dim, t->panel);
        cz_gfx_text(AC_ROW_X + 9, ry + 15, val[i], &cz_font_8x16, a->on ? i ? t->fg : t->ok : t->dim, t->panel);
    }
    ak_draw_footer("Up/Down temperature  Left/Right mode  Esc back");
    cz_gfx_present();
}

/* Change the state; true: it has to be sent. */
static bool ac_change(int row, int dir)
{
    cz_ir_ac_t *a = &A.r.ac, old = *a;
    if (row == AC_POWER) {
        a->on = !a->on;
        return true;
    }
    if (row == AC_MODE) {
        do
            a->mode = (u8)((a->mode + CZ_IR_AC_MODES + dir) % CZ_IR_AC_MODES);
        while (!cz_ir_ac_has_mode(a->brand, a->mode));
    } else if (row == AC_FAN) {
        a->fan = (u8)((a->fan + 1) % CZ_IR_AC_FANS);
    } else if (cz_ir_ac_has_temp(a)) {
        a->temp = (u8)(a->temp + dir);
        cz_ir_ac_fix(a);
    }
    return a->on && memcmp(a, &old, sizeof(old));
}

static void ac_send(bool *was_on)
{
    cz_ir_signal_t s;
    draw_ac(true);
    int r = cz_ir_ac_encode(&A.r.ac, *was_on, &s);
    if (r == 0) {
        r = cz_ir_send(&s, NULL, NULL);
        cz_ir_signal_free(&s);
    }
    if (r < 0)
        ak_message("Not sent", err_text(r));
    else
        *was_on = A.r.ac.on;
}

static int ac_screen(void)
{
    bool was = cz_ui_set_pointer(true), was_on = A.r.ac.on, pending = false, dirty = false;
    int res = AK_STAY;
    draw_ac(false);
    while (res == AK_STAY) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, pending ? AC_SETTLE_MS : -1), row = -1, dir = 1;
        bool temp = false, again = false;
        if (type == CZ_UI_EV_NONE && pending) {
            ac_send(&was_on);
            pending = false;
            save();
            dirty = false;
        } else if (type == CZ_UI_EV_QUIT) {
            res = AK_QUIT;
        } else if (type == CZ_UI_EV_POINTER) {
            if (ev.ptr.pressed == CZ_PTR_RIGHT || ev.ptr.pressed == CZ_PTR_BACK)
                res = AK_BACK;
            else if (ev.ptr.wheel)
                temp = true, dir = ev.ptr.wheel > 0 ? 1 : -1;
            else if (ev.ptr.pressed == CZ_PTR_LEFT && ev.ptr.x >= AC_ROW_X && ev.ptr.x < AC_ROW_X + AC_ROW_W)
                for (int i = 0; i < AC_ROWS; i++)
                    if (ev.ptr.y >= AC_ROW_Y(i) && ev.ptr.y < AC_ROW_Y(i) + AC_ROW_H)
                        row = i;
        } else if (ak_key_down(&ev)) {
            int ch = ev.key.ch >= 'A' && ev.key.ch <= 'Z' ? (int)ev.key.ch + 32 : (int)ev.key.ch;
            bool press = ev.key.action == CZ_KEY_PRESSED;
            if (ev.key.code == CZ_KEY_UP || ev.key.code == CZ_KEY_DOWN)
                temp = true, dir = ev.key.code == CZ_KEY_UP ? 1 : -1;
            else if (!press)
                continue;
            else if (ev.key.code == CZ_KEY_LEFT || ev.key.code == CZ_KEY_RIGHT)
                row = AC_MODE, dir = ev.key.code == CZ_KEY_RIGHT ? 1 : -1;
            else if (ak_key_is_enter(&ev.key))
                row = AC_POWER;
            else if (ch == 'w')
                row = AC_FAN;
            else if (ch == 's')
                again = true;
            else if (ak_key_is_back(&ev.key))
                res = AK_BACK;
        } else if (type != CZ_UI_EV_REDRAW) {
            continue;
        }
        if (row >= 0 || temp) {
            pending |= ac_change(temp ? AC_ROWS : row, dir);
            dirty = true;
        }
        pending |= again;
        if (cz_ui_should_quit())
            res = AK_QUIT;
        if (res == AK_STAY)
            draw_ac(false);
    }
    if (pending)
        ac_send(&was_on);                      /* left right after a key */
    if (dirty)
        save();
    cz_ui_set_pointer(was);
    cz_ir_remote_free(&A.r);
    return res == AK_QUIT ? AK_QUIT : AK_REBUILD;
}

static int open_remote(const char *name)
{
    remote_path(A.path, sizeof(A.path), name);
    int r = cz_ir_load(A.path, &A.r);
    if (r < 0) {
        ak_message(name, err_text(r));
        return cz_ui_should_quit() ? AK_QUIT : AK_REBUILD;
    }
    if (A.r.ac.brand) {
        A.title = name;
        return ac_screen();
    }
    cz_ir_keys_assign(&A.r);                   /* kept in the file with the next change */
    static const char footer[] = "Key: send  Free key: learn  Tab edit  Esc back";
    A.title = name;
    A.sel = A.top = 0;
    A.next.code = 0;
    bool was = cz_ui_set_pointer(true);
    int res = AK_STAY;
    cz_ui_set_text_input(true);                /* F, Z, X, C are keys here, not arrows */
    draw_pad(A.title, footer);
    while (res == AK_STAY) {
        cz_ui_event_t ev;
        int type = CZ_UI_EV_KEY;
        if (A.next.code)
            ev = (cz_ui_event_t){ .type = CZ_UI_EV_KEY, .key = A.next };
        else
            type = cz_ui_get_event(&ev, -1);
        A.next.code = 0;
        char key = 0;
        if (type == CZ_UI_EV_QUIT) {
            res = AK_QUIT;
        } else if (type == CZ_UI_EV_POINTER) {
            if (ev.ptr.pressed == CZ_PTR_RIGHT || ev.ptr.pressed == CZ_PTR_BACK)
                res = AK_BACK;
            else if (ev.ptr.pressed == CZ_PTR_LEFT && (key = pad_at(ev.ptr.x, ev.ptr.y)))
                res = pad_press(key, 0);
            else
                continue;
        } else if (type == CZ_UI_EV_KEY && ev.key.action == CZ_KEY_PRESSED) {
            if ((key = pad_char(&ev.key))) {
                res = pad_press(key, ev.key.code);
            } else if (ev.key.code == CZ_KEY_TAB) {
                cz_ui_set_text_input(false);
                res = edit_buttons() == AK_QUIT ? AK_QUIT : AK_STAY;
                cz_ui_set_text_input(true);
            } else if (ak_key_is_back(&ev.key)) {
                res = AK_BACK;
            } else {
                continue;
            }
        } else if (type != CZ_UI_EV_REDRAW) {
            continue;
        }
        if (cz_ui_should_quit())
            res = AK_QUIT;
        if (res == AK_STAY)
            draw_pad(A.title, footer);
    }
    cz_ui_set_text_input(false);
    cz_ui_set_pointer(was);
    cz_ir_remote_free(&A.r);
    return res == AK_QUIT ? AK_QUIT : AK_REBUILD;
}

/* ---- the list of remotes ------------------------------------------------------------------- */
static void build(ak_page_t *p)
{
    ak_page_clear(p);
    ak_row_add(p, AK_ROW_ACTION, R_NEW, "New remote")->icon = AK_IC_PLUS;
    ak_row_add(p, AK_ROW_HEADER, R_FILES, A.n ? "Remotes" : "No remotes yet");
    for (int i = 0; i < A.n; i++) {
        ak_row_t *r = ak_row_add(p, AK_ROW_NAV, R_FILE0 + i, "");
        if (!r)
            break;
        ak_fit(r->label, sizeof(r->label), A.name[i], 38);
        r->icon = AK_IC_REMOTE;
    }
}

static void select_remote(ak_page_t *p, const char *name)
{
    build(p);
    for (int i = 0; i < A.n; i++)
        if (!strcasecmp(A.name[i], name))
            ak_page_select(p, R_FILE0 + i);
}

/* What a new remote is: 0 learned buttons, else the brand of an air conditioner; -1 cancelled. */
static int ask_kind(void)
{
    static const char *const kinds[] = { "Learn from a remote control", "Air conditioner" };
    const char *names[16];
    int n = 0;
    for (;;) {
        int k = ak_menu("New remote", kinds, 2, 0);
        if (k <= 0)
            return k;
        for (n = 0; n < 16 && cz_ir_ac_brand_name(n + 1); n++)
            names[n] = cz_ir_ac_brand_name(n + 1);
        k = ak_menu("Air conditioner", names, n, 0);
        if (k >= 0)
            return k + 1;
        if (cz_ui_should_quit())
            return -1;
    }
}

static int on_enter(ak_page_t *p, ak_row_t *r)
{
    char name[48] = "";
    if (r->id >= R_FILE0 && r->id < R_FILE0 + A.n) {
        snprintf(name, sizeof(name), "%s", A.name[r->id - R_FILE0]);
        return open_remote(name);
    }
    if (r->id != R_NEW)
        return AK_REBUILD;
    if (A.n >= MAX_REMOTES) {
        ak_message("New remote", "There are too many remotes.");
        return cz_ui_should_quit() ? AK_QUIT : AK_REBUILD;
    }
    int kind = ask_kind();
    if (kind > 0)
        snprintf(name, sizeof(name), "%s", cz_ir_ac_brand_name(kind));
    if (kind >= 0 && ask_remote_name("New remote", name, 33, NULL)) {
        char path[CZ_PATH_MAX];
        cz_ir_remote_t empty = { .ac = { .brand = (u8)kind, .mode = CZ_IR_AC_COOL, .temp = 26 } };
        remote_path(path, sizeof(path), name);
        int e = cz_mkdir_p(CZ_IR_DIR);
        if (e == 0)
            e = cz_ir_save(path, &empty);
        if (e < 0) {
            ak_message("New remote", strerror(-e));
        } else {
            scan();
            select_remote(p, name);
            return open_remote(name);
        }
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_REBUILD;
}

static bool on_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    int ch = k->ch >= 'A' && k->ch <= 'Z' ? (int)k->ch + 32 : (int)k->ch;
    if (k->action != CZ_KEY_PRESSED || !r || (ch != 'n' && ch != 'e' && ch != 'd'))
        return false;
    *res = AK_REBUILD;
    if (ch == 'n') {
        ak_row_t row = { .id = R_NEW };
        *res = on_enter(p, &row);
        ak_page_invalidate(p);
        return true;
    }
    if (r->id < R_FILE0 || r->id >= R_FILE0 + A.n)
        return false;
    char from[CZ_PATH_MAX], to[CZ_PATH_MAX], name[48];
    const char *old = A.name[r->id - R_FILE0];
    remote_path(from, sizeof(from), old);
    int e = 0;
    if (ch == 'd') {
        if (ak_confirm("Delete remote?", old)) {
            e = cz_unlink(from);
            scan();
        }
    } else {
        snprintf(name, sizeof(name), "%s", old);
        if (ask_remote_name("Rename remote", name, sizeof(name), old)) {
            remote_path(to, sizeof(to), name);
            e = cz_rename(from, to);
            scan();
            select_remote(p, name);
        }
    }
    if (e < 0)
        ak_message("Remote", strerror(-e));
    ak_page_invalidate(p);
    return true;
}

static void remote_main(void *arg)
{
    (void)arg;
    if (!cz_ir_present()) {
        ak_message("Remote", "This device has no infrared.");
        return;
    }
    scan();
    static ak_page_t p;
    memset(&p, 0, sizeof(p));
    p.title = "Remote";
    p.hint = "Enter open  N new  E rename  D delete  Esc back";
    p.build = build;
    p.on_enter = on_enter;
    p.on_key = on_key;
    ak_page_run(&p);
}

static bool remote_available(void) { return AK_HAVE(cz_ir_present) && cz_ir_present(); }

CZ_APP(remote, .title = "Remote", .glyph = 'I', .color = CZ_RGB(150, 70, 180), .main = remote_main, .order = 37,
       .available = remote_available);
