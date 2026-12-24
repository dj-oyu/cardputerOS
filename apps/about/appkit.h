/* appkit: shared helpers for the launcher, settings, files and about apps
 * (owner: apps).  Pure helpers (formatting, time, paths, text) are portable
 * and unit tested on the host (tests/host/apps); the drawing / page helpers
 * sit on top of cz/gfx.h and cz/ui.h.                                       */
#pragma once
#include <cz/types.h>

/* ======================= optional APIs =================================== *
 * Other modules may not be implemented yet: unresolved symbols link as 0.
 * AK_HAVE(fn) is true when fn is really linked (the asm hides the address
 * from the optimiser, which would otherwise assume it is non-NULL).        */
static inline bool ak__nonnull(const void *p)
{
#if defined(__GNUC__)
    __asm__("" : "+r"(p));
#endif
    return p != NULL;
}
#define AK_HAVE(fn) ak__nonnull((const void *)&(fn))

/* ======================= portable helpers ================================ */
/* "512 B", "1.5 KiB", "23 MiB", "1.9 GiB" (units of 1024) */
void ak_fmt_size(char *out, size_t n, u64 bytes);
/* "45s", "3m 05s", "2h 03m", "4d 02h" */
void ak_fmt_duration(char *out, size_t n, u64 seconds);
/* "1d 02:03:04" or "02:03:04" */
void ak_fmt_uptime(char *out, size_t n, u64 seconds);
/* "UTC+05:30", "UTC" */
void ak_fmt_tz(char *out, size_t n, int tz_min);

typedef struct {
    int year, mon, mday;     /* mon 1..12 */
    int hour, min, sec;
    int wday;                /* 0 = Sunday */
    int yday;                /* 0..365 */
} ak_tm_t;
void ak_time_split(i64 t, ak_tm_t *tm);          /* seconds since 1970 -> civil (no TZ) */
i64  ak_time_make(const ak_tm_t *tm);            /* civil -> seconds (ignores wday/yday) */
const char *ak_wday_name(int wday, bool full);   /* "Sun"/"Sunday" */
const char *ak_month_name(int mon, bool full);   /* 1..12 */
/* Parse "YYYY-MM-DD HH:MM[:SS]" (also "HH:MM" alone keeps the date of *tm). */
int  ak_parse_datetime(const char *s, ak_tm_t *tm);

int  ak_rssi_bars(int rssi);                     /* 0..4 */
/* Signal bars from a BT/WiFi RSSI with a different scale (dBm). */

/* Paths (absolute, '/' separated). */
const char *ak_basename(const char *path);
void ak_dirname(char *out, size_t n, const char *path);   /* "/sd/a/b" -> "/sd/a", "/sd" -> "/" */
int  ak_path_join(char *out, size_t n, const char *dir, const char *name);  /* -CZ_EINVAL if too long */
const char *ak_ext(const char *path);            /* "mp3" (no dot) or "" */
bool ak_path_inside(const char *path, const char *dir);    /* path == dir or below dir */
bool ak_valid_filename(const char *name);        /* non-empty, no '/', not "." / ".." */

enum { AK_FT_OTHER = 0, AK_FT_DIR, AK_FT_TEXT, AK_FT_AUDIO, AK_FT_IMAGE, AK_FT_ARCHIVE, AK_FT_BIN };
int  ak_file_type(const char *name, bool is_dir);

/* Case-insensitive natural compare ("track2" < "track10"). */
int  ak_natcmp(const char *a, const char *b);

/* Fit text into max_chars columns: "Very long na.." (ellipsis "..").
 * ak_fit_left keeps the tail: "../music/album". */
void ak_fit(char *out, size_t n, const char *s, int max_chars);
void ak_fit_left(char *out, size_t n, const char *s, int max_chars);

/* Text viewer layout: split text into display lines of at most `cols`
 * columns (wrapping at spaces when possible, tabs expand to 4).  Fills
 * starts[] with byte offsets of each display line (and lens[]); returns the
 * number of lines (may exceed max: then only max are stored).             */
int  ak_wrap_lines(const char *text, size_t len, int cols, u32 *starts, u16 *lens, int max);
/* One line of the same wrapping, for text read in parts (the Files viewer):
 * false = the line reaches the end of text[] and !eof, supply more. */
#define AK_WRAP_MAX_LINE 0xFFF0
bool ak_wrap_one(const char *text, size_t len, size_t i, bool eof, int cols, size_t *end, size_t *next);
/* True if the buffer looks like text (UTF-8/ASCII, few control chars). */
bool ak_is_text(const u8 *buf, size_t len);

#ifndef AK_HOST_TEST
/* ======================= device-only part ================================ */
#include <cz/gfx.h>
#include <cz/ui.h>
#include <cz/keys.h>

/* ---- drawing helpers ------------------------------------------------------- */
cz_color_t ak_blend(cz_color_t fg, cz_color_t bg, u8 alpha);
/* Blend an 8-bit alpha mask in colour fg over solid bg (one blit). */
void ak_draw_alpha(int x, int y, int w, int h, const u8 *alpha, cz_color_t fg, cz_color_t bg);
void ak_draw_battery(int x, int y, int pct, bool charging, cz_color_t fg, cz_color_t bg);  /* 22x11 */
void ak_draw_bars(int x, int y, int bars, cz_color_t on, cz_color_t off);   /* 4 bars, 14x11 */
void ak_draw_lock(int x, int y, cz_color_t c);                              /* 8x10 */
void ak_draw_wired(int x, int y, cz_color_t c);                             /* network, 15x11 */
void ak_draw_toggle(int x, int y, bool on, cz_color_t bg);                  /* 26x14 */
void ak_draw_meter(int x, int y, int w, int h, int pct, cz_color_t fill, cz_color_t track);
void ak_draw_tri(int x, int y, int dir, cz_color_t c);    /* dir -1 left, +1 right, 2 down; 5x9 */
void ak_draw_check(int x, int y, cz_color_t c);           /* 10x8 tick */
/* Small 12x12 symbols for list rows. */
enum { AK_IC_NONE = 0, AK_IC_FOLDER, AK_IC_FILE, AK_IC_TEXT, AK_IC_AUDIO, AK_IC_IMAGE, AK_IC_ARCHIVE,
       AK_IC_BIN, AK_IC_UP, AK_IC_DISPLAY, AK_IC_WIFI, AK_IC_BT, AK_IC_SOUND, AK_IC_SSH, AK_IC_POWER,
       AK_IC_CLOCK, AK_IC_STORAGE, AK_IC_INFO, AK_IC_PLUS, AK_IC_DEVICE, AK_IC_KEYBOARD,
       AK_IC_PHONE, AK_IC_KEY, AK_IC_REMOTE, AK_IC_COUNT };
void ak_draw_icon(int x, int y, int icon, cz_color_t c, cz_color_t bg);
void ak_draw_icon_scaled(int x, int y, int icon, int scale, cz_color_t c, cz_color_t bg);
/* Text clipped to max_w pixels with ".." when too long.  Returns end x. */
int  ak_text_fit(int x, int y, const char *s, int max_w, const cz_font_t *f, cz_color_t fg, cz_color_t bg);
int  ak_text_right(int x_right, int y, const char *s, const cz_font_t *f, cz_color_t fg, cz_color_t bg);

/* ---- system information ------------------------------------------------------ */
int  ak_tz_minutes(void);                        /* settings "time.tz_offset_min" */
void ak_set_tz_minutes(int tz);
bool ak_clock_24h(void);                         /* settings "time.24h" (default 1) */
bool ak_clock_seconds(void);                     /* settings "time.seconds" (default 0) */
/* Milliseconds until the wall clock reaches the next multiple of period_s
 * seconds (1: next second, 60: next minute), plus 2 ms so the new value shows. */
int  ak_ms_to_next(int period_s);
i64  ak_local_time(void);                        /* wall clock + tz */
bool ak_time_valid(void);                        /* wall clock looks set (>= 2020) */
void ak_fmt_clock(char *out, size_t n, const ak_tm_t *tm, bool with_seconds);  /* "13:05" / "1:05 PM" */
/* "192.168.1.20" or "" when no address. Returns true if connected. */
/* the IPv4 address, or without one the IPv6 address if n >= AK_IP_STR */
#define AK_IP_STR 40
bool ak_ip_string(char *out, size_t n);
bool ak_net_wired(void);          /* the default route is wired Ethernet with link and an address */
int  ak_cpu_mhz(void);                           /* -1 unknown */
int  ak_cpu_temp_mc(void);                       /* millicelsius, INT32_MIN unknown */

/* ---- list pages ---------------------------------------------------------------- */
enum { AK_ROW_ACTION = 0, AK_ROW_NAV, AK_ROW_INFO, AK_ROW_TOGGLE, AK_ROW_RANGE, AK_ROW_CHOICE,
       AK_ROW_HEADER, AK_ROW_METER };
/* How a METER row is coloured: USAGE (the default: load, memory, disk) turns
 * the warning colour at >= 90 %, LEVEL (battery) at <= 15 %, CHARGING is the
 * "ok" colour (as the status bar's battery). */
enum { AK_METER_USAGE = 0, AK_METER_LEVEL, AK_METER_CHARGING };
#define AK_MAX_ROWS 48
#define AK_ROW_H    18
#define AK_ROWS_VISIBLE 8
#define AK_LIST_Y   (CZ_UI_APP_Y + 1)
#define AK_FOOTER_Y (CZ_LCD_HEIGHT - 11)

typedef struct {
    u8   kind;          /* AK_ROW_* */
    u8   icon;          /* AK_IC_* */
    bool on;            /* toggle state / "checked" mark for ACTION rows */
    bool disabled;      /* greyed out, not activatable */
    bool lock : 1;      /* lock symbol (secured WiFi) */
    u8   meter : 2;     /* METER: AK_METER_* (shares lock's byte: rows stay 100 bytes) */
    i8   bars;          /* -1 none, else 0..4 signal bars */
    i16  pct;           /* RANGE/METER: 0..100 */
    int  id;            /* caller defined */
    char label[40];
    char value[48];
} ak_row_t;

enum { AK_STAY = 0, AK_BACK = 1, AK_QUIT = 2, AK_REBUILD = 3 };

typedef struct ak_page ak_page_t;
struct ak_page {
    const char *title;              /* status bar title while the page is shown */
    const char *hint;               /* footer text ("Enter: select  Esc: back") */
    int   tick_ms;                  /* periodic rebuild (0 = only after actions) */
    bool  tick_on_second;           /* rebuild right after each wall-clock second instead
                                       (pages that show the time, like the status bar) */
    void *ctx;
    /* Fill rows (ak_page_clear + ak_row_add). Called on entry, on tick, after actions. */
    void (*build)(ak_page_t *p);
    /* Enter on a row: returns AK_STAY / AK_BACK / AK_QUIT. */
    int  (*on_enter)(ak_page_t *p, ak_row_t *r);
    /* Left/right on RANGE/CHOICE/TOGGLE rows (dir = -1/+1). */
    void (*on_adjust)(ak_page_t *p, ak_row_t *r, int dir);
    /* Other keys (row may be NULL): return true if handled (AK result in *res). */
    bool (*on_key)(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res);
    const char *empty_text;         /* shown when there are no rows */
    /* state */
    ak_row_t rows[AK_MAX_ROWS];
    int   nrows, sel, top;
    u32   drawn_hash[AK_ROWS_VISIBLE];
    int   drawn_top, drawn_sel, drawn_n;
    bool  need_full;
    int   ptr_row;                  /* row + 1 the mouse button went down on */
};
void      ak_page_clear(ak_page_t *p);
ak_row_t *ak_row_add(ak_page_t *p, int kind, int id, const char *label);
void      ak_row_value(ak_row_t *r, const char *fmt, ...) CZ_PRINTF(2, 3);
ak_row_t *ak_page_row(ak_page_t *p, int id);      /* find by id */
void      ak_page_select(ak_page_t *p, int id);   /* select row with id */
void      ak_page_invalidate(ak_page_t *p);       /* full redraw on next frame */
/* Run the page until the user goes back (AK_BACK) or the app must quit (AK_QUIT). */
int       ak_page_run(ak_page_t *p);
/* Draw helpers used by ak_page_run (exposed for custom screens). */
void      ak_draw_footer(const char *hint);
void      ak_page_draw(ak_page_t *p, bool full);

/* ---- busy / async ------------------------------------------------------------- */
/* Run fn(arg) in a worker thread while showing an animated progress dialog.
 * expect_ms drives the progress bar (0 = indeterminate).  Returns fn's
 * result.  Keys are swallowed; a quit request is remembered (cz_ui_should_quit). */
int  ak_job_run(const char *title, const char *msg, int (*fn)(void *arg), void *arg, int expect_ms);
/* The same with a real meter: the worker writes 0..100 into *pct (-1: sliding
 * block); msg may change too (it is read again every frame). */
int  ak_job_run_pct(const char *title, const char *msg, int (*fn)(void *arg), void *arg, const volatile int *pct);
void ak_text_screen(const char *title, const char *text);   /* full-screen wrapped text */
/* Draw a centred box with a message and a meter (pct < 0: sliding block
 * animated by frame); non blocking.  frame 0 draws the whole box, later
 * frames only repaint its inside (call with frame 0 again after the screen
 * was redrawn). */
void ak_busy(const char *title, const char *msg, int pct, int frame);

/* Key helpers */
static inline bool ak_key_down(const cz_ui_event_t *ev)
{
    return ev->type == CZ_UI_EV_KEY && ev->key.action != CZ_KEY_RELEASED;
}
bool ak_key_is_back(const cz_key_event_t *k);    /* Esc, Backspace */
bool ak_key_is_enter(const cz_key_event_t *k);   /* Enter, Space */
/* Choice menu (cz_ui_menu if available, otherwise cycling): returns index or -1. */
int  ak_menu(const char *title, const char *const *items, int count, int initial);
bool ak_confirm(const char *title, const char *msg);
void ak_message(const char *title, const char *msg);
int  ak_input(const char *title, const char *prompt, char *buf, size_t len, bool password);
void ak_toast(const char *msg);

/* ---- shared pages --------------------------------------------------------------- */
/* Rows of Settings > About (device, OS, CPU, memory, addresses). */
void ak_about_build(ak_page_t *p);
#endif /* AK_HOST_TEST */
