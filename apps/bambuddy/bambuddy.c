/* Bambuddy: a 3D-printer dashboard app drawn through the ShapoGFX render
 * path (owner: apps; UI via <cz/shapo.h>, see docs/modules/bambuddy.md).
 *
 * Settings: bambuddy.url / bambuddy.api_key / bambuddy.token /
 * bambuddy.poll_s.  HTTP polling runs ONLY while the app is open - when the
 * app quits there is no thread, no timer and no socket, so zero idle
 * wakeups.  Secrets are never printed (`bambuddy status` shows only the
 * auth mode name).  With no URL configured the app opens in the built-in
 * demo state (offline screenshots), toggled with D. */
#include "bb_data.h"

#include <cz/mem.h>
#include <cz/net.h>
#include <cz/services.h>
#include <cz/shapo.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/video.h>
#include <string.h>
#include <stdio.h>

#define BB_TAG        "bambuddy"
#define BB_REQ_MAX    1024
#define BB_BODY_MAX   16384
#define BB_CAM_MAX    (384u * 1024u)
#define BB_POLL_MIN   2
#define BB_POLL_MAX   300

static bb_printer_t s_printers[BB_MAX_PRINTERS];
static int s_np;                 /* printers known (demo: 1) */
static int s_sel;                /* selected printer index */
static char s_status_path[96];
static bb_status_t s_last;       /* last polled / shown state (also for shell) */
static bool s_demo;              /* rich built-in state */
static bool s_offline;           /* last fetch failed */
static bool s_cam_mode;          /* C key: live VideoCore IV HW JPEG view */
static bool s_cam_ok;

/* Cached static HUD background + camera RGB565 surface. */
static u16 s_bg[CZ_LCD_WIDTH * CZ_UI_APP_H];
static u16 s_cam_fb[CZ_LCD_WIDTH * CZ_UI_APP_H];
static bool s_bg_valid;
static bb_status_t s_prev;
static bool s_prev_valid, s_prev_offline, s_prev_demo;

/* ------------------------------------------------------------ helpers ---- */
static void settings_load(char *url, size_t url_n, int *poll_s)
{
    const char *u = cz_setting_get("bambuddy.url", "");
    snprintf(url, url_n, "%s", u);
    *poll_s = CZ_CLAMP(cz_setting_get_int("bambuddy.poll_s", 5), BB_POLL_MIN, BB_POLL_MAX);
}

static const char *api_key(void) { return cz_setting_get("bambuddy.api_key", ""); }
static const char *bearer(void)  { return cz_setting_get("bambuddy.token", ""); }

static const char *state_color_name(const char *state, cz_color_t *fg, cz_color_t *bgc)
{
    if (strcmp(state, "printing") == 0) { *fg = CZ_WHITE; *bgc = CZ_RGB(30, 140, 60); }
    else if (strcmp(state, "pause") == 0 || strcmp(state, "paused") == 0) { *fg = CZ_BLACK; *bgc = CZ_YELLOW; }
    else if (strcmp(state, "error") == 0) { *fg = CZ_WHITE; *bgc = CZ_RGB(200, 40, 40); }
    else if (strcmp(state, "idle") == 0) { *fg = CZ_BLACK; *bgc = CZ_CYAN; }
    else { *fg = CZ_WHITE; *bgc = CZ_DARKGRAY; }
    return state;
}

/* ------------------------------------------------------------ fetch ------ */
static size_t parse_content_length(const u8 *hdr, size_t hlen)
{
    for (size_t i = 0; i + 16 < hlen; i++) {
        if ((hdr[i] == 'C' || hdr[i] == 'c') &&
            (hdr[i + 7] == '-') &&
            (hdr[i + 8] == 'L' || hdr[i + 8] == 'l') &&
            strncasecmp((const char *)hdr + i, "Content-Length:", 15) == 0) {
            const char *p = (const char *)hdr + i + 15;
            while (*p == ' ' || *p == '\t') p++;
            size_t v = 0;
            while (*p >= '0' && *p <= '9') { v = v * 10u + (size_t)(*p - '0'); p++; }
            return v;
        }
    }
    return 0;
}

/* One HTTP GET. Returns a cz_malloc'ed body (caller frees) or NULL. */
static u8 *http_get_raw(const char *host, int port, const char *path,
                        size_t max_bytes, size_t *out_len)
{
    if (out_len) *out_len = 0;
    char *req = (char *)cz_malloc(BB_REQ_MAX);
    u8 *buf = (u8 *)cz_malloc(max_bytes + 1);
    if (!req || !buf) {
        cz_free(req);
        cz_free(buf);
        return NULL;
    }
    int rl = bb_build_request(host, port, path, api_key(), bearer(), req, BB_REQ_MAX);
    cz_sock_t *sk = NULL;
    u8 *body = NULL;
    if (rl > 0 && cz_tcp_connect(host, (u16)port, 4000, &sk) == 0) {
        if (cz_sock_write(sk, req, (size_t)rl) == rl) {
            size_t n = 0, clen = 0;
            u8 *hdr_end = NULL;
            while (n < max_bytes) {
                ssize_t r = cz_sock_read(sk, buf + n, max_bytes - n, 3500);
                if (r <= 0)
                    break;
                n += (size_t)r;
                if (!hdr_end && n >= 4) {
                    for (size_t i = 3; i < n; i++) {
                        if (memcmp(buf + i - 3, "\r\n\r\n", 4) == 0) {
                            hdr_end = buf + i + 1;
                            clen = parse_content_length(buf, (size_t)(hdr_end - buf));
                            break;
                        }
                    }
                }
                if (hdr_end && clen > 0 && n - (size_t)(hdr_end - buf) >= clen)
                    break;
            }
            bool ok_status = n >= 12 && strncmp((char *)buf, "HTTP/1.", 7) == 0 && buf[9] == '2';
            if (hdr_end && ok_status) {
                size_t bl = n - (size_t)(hdr_end - buf);
                if (clen > 0 && bl > clen)
                    bl = clen;
                if (bl > 0) {
                    body = (u8 *)cz_malloc(bl + 1);
                    if (body) {
                        memcpy(body, hdr_end, bl);
                        body[bl] = 0;
                        if (out_len) *out_len = bl;
                    }
                }
            }
        }
        cz_sock_close(sk);
    }
    cz_free(req);
    cz_free(buf);
    return body;
}

static char *http_get_json(const char *host, int port, const char *path)
{
    return (char *)http_get_raw(host, port, path, BB_BODY_MAX, NULL);
}

static int poll_camera(void)
{
    char url[96], host[96], path[96];
    int port, poll_s;
    settings_load(url, sizeof url, &poll_s);
    if (s_demo || bb_split_url(url, host, sizeof host, &port) != 0)
        return -CZ_EINVAL;
    const char *pid = (s_np > 0 && s_printers[s_sel].id[0]) ? s_printers[s_sel].id : "1";
    snprintf(path, sizeof path, "/api/v1/printers/%s/camera/snapshot", pid);
    size_t jlen = 0;
    u8 *jpg = http_get_raw(host, port, path, BB_CAM_MAX, &jlen);
    CZ_LOGI(BB_TAG, "cam snapshot: %u bytes", (unsigned)jlen);
    if (!jpg || jlen < 16u) {
        cz_free(jpg);
        s_cam_ok = false;
        return -CZ_EIO;
    }
    int r = cz_video_decode_jpeg(jpg, jlen, s_cam_fb, CZ_LCD_WIDTH, CZ_UI_APP_H, CZ_LCD_WIDTH);
    cz_free(jpg);
    s_cam_ok = (r == 0);
    return r;
}

static void poll_now(void)
{
    char url[96], host[96];
    int port, poll_s;
    settings_load(url, sizeof url, &poll_s);
    if (s_demo || bb_split_url(url, host, sizeof host, &port) != 0)
        return;
    char *json = http_get_json(host, port, s_status_path);
    if (!json) {
        s_offline = true;
        return;
    }
    bb_status_t st;
    if (bb_parse_status(json, &st) == 0) {
        s_last = st;
        s_offline = false;
    }
    cz_free(json);
}

/* -------------------------------------------------------------- HUD ------ */
static void hud_bg_draw(void)
{
    cz_shapo_t *w = cz_shapo_wrap(s_bg, CZ_LCD_WIDTH, CZ_UI_APP_H);
    if (!w)
        return;
    cz_shapo_clear(w, CZ_RGB(12, 16, 24));
    /* panel frames (app-local Y, blitted at CZ_UI_APP_Y): progress / temps / AMS */
    cz_shapo_fill_round_rect(w, 6, 4, 308, 56, 8, CZ_RGB(24, 30, 44), 255);
    cz_shapo_fill_round_rect(w, 6, 65, 150, 42, 8, CZ_RGB(24, 30, 44), 255);
    cz_shapo_fill_round_rect(w, 164, 65, 150, 42, 8, CZ_RGB(24, 30, 44), 255);
    cz_shapo_fill_round_rect(w, 6, 112, 308, 36, 8, CZ_RGB(24, 30, 44), 255);
    s_bg_valid = true;
}

static void draw_header(cz_shapo_t *s)
{
    int y0 = CZ_UI_APP_Y;
    char nm[BB_NAME_MAX];
    snprintf(nm, sizeof nm, "%s", s_demo ? (s_last.valid ? "Demo Printer" : "Demo")
                                         : (s_last.name[0] ? s_last.name : "Bambuddy"));
    cz_shapo_text(s, 14, y0 + 8, nm, CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    const char *state = s_offline ? "offline"
                                  : (s_last.state[0] ? s_last.state : (s_demo ? "demo" : "-"));
    cz_color_t fg, bgc;
    state_color_name(state, &fg, &bgc);
    if (s_demo && !strcmp(state, "printing"))
        fg = CZ_WHITE;
    int bw = 20 + 7 * (int)strlen(state);
    cz_shapo_fill_round_rect(s, 306 - bw, y0 + 8, bw, 16, 7, bgc, 220);
    int tw = cz_shapo_text_width(state, CZ_SHAPO_FONT_SMALL);
    cz_shapo_text(s, 306 - bw + (bw - tw) / 2, y0 + 11, state, CZ_SHAPO_FONT_SMALL, fg, NULL);
}

static void draw_progress(cz_shapo_t *s)
{
    int y0 = CZ_UI_APP_Y;
    int pct = s_last.valid && s_last.progress >= 0 ? s_last.progress : 0;
    char big[16], et[32], ly[24];
    snprintf(big, sizeof big, "%d%%", pct);
    if (s_last.remain_min >= 0) {
        int h = s_last.remain_min / 60, m = s_last.remain_min % 60;
        snprintf(et, sizeof et, "ETA %dh%02dm", h, m);
    } else {
        snprintf(et, sizeof et, "ETA -");
    }
    if (s_last.layer_cur >= 0 && s_last.layer_total >= 0)
        snprintf(ly, sizeof ly, "L %d/%d", s_last.layer_cur, s_last.layer_total);
    else
        snprintf(ly, sizeof ly, "L -");
    cz_shapo_text(s, 14, y0 + 27, big, CZ_SHAPO_FONT_UI, CZ_RGB(90, 220, 130), NULL);
    cz_shapo_text(s, 68, y0 + 30, et, CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    int lw = cz_shapo_text_width(ly, CZ_SHAPO_FONT_SMALL);
    cz_shapo_text(s, 306 - lw, y0 + 30, ly, CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    /* progress bar inside top card */
    cz_shapo_fill_round_rect(s, 14, y0 + 45, 292, 10, 5, CZ_RGB(40, 48, 64), 255);
    int fw = 292 * pct / 100;
    if (fw >= 10)
        cz_shapo_fill_round_rect(s, 14, y0 + 45, fw, 10, 5, CZ_RGB(70, 190, 110), 255);
    else if (fw > 0)
        cz_shapo_fill_circle(s, 14 + fw / 2, y0 + 50, fw / 2, CZ_RGB(70, 190, 110), 255);
}

static void draw_temp_panel(cz_shapo_t *s, int x, int y, const char *label,
                             int cur_x10, int tgt_x10, cz_color_t dot)
{
    cz_shapo_fill_circle(s, x + 6, y + 7, 4, dot, 255);
    cz_shapo_text(s, x + 15, y + 2, label, CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    char v[20];
    if (cur_x10 >= 0)
        snprintf(v, sizeof v, "%d.%d", cur_x10 / 10, cur_x10 % 10);
    else
        snprintf(v, sizeof v, "-");
    cz_shapo_text(s, x + 8, y + 17, v, CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    if (tgt_x10 >= 0) {
        snprintf(v, sizeof v, "/%dC", tgt_x10 / 10);
        cz_shapo_text(s, x + 66, y + 20, v, CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    }
}

static void draw_ams(cz_shapo_t *s)
{
    int y0 = CZ_UI_APP_Y;
    const int cx0 = 44, step = 76, cy = y0 + 124;
    for (int i = 0; i < 4; i++) {
        int cx = cx0 + i * step;
        const bb_ams_t *a = &s_last.ams[i];
        if (a->present)
            cz_shapo_fill_circle(s, cx, cy, 8, a->rgb, 255);
        else
            cz_shapo_draw_circle(s, cx, cy, 8, CZ_DARKGRAY);
        char lab[16];
        snprintf(lab, sizeof lab, "%s", a->present && a->material[0] ? a->material : "--");
        int lw = cz_shapo_text_width(lab, CZ_SHAPO_FONT_SMALL);
        cz_shapo_text(s, cx - lw / 2, cy + 11, lab, CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    }
}

static void blit_card(cz_shapo_t *s, int x, int y, int w, int h)
{
    cz_rect_t r = cz_rect_xywh(x, y, w, h);
    cz_shapo_blit(s, x, CZ_UI_APP_Y + y, s_bg, CZ_LCD_WIDTH, CZ_UI_APP_H, &r);
}

static bool top_card_changed(void)
{
    return s_prev_offline != s_offline ||
           strcmp(s_prev.name, s_last.name) != 0 ||
           strcmp(s_prev.state, s_last.state) != 0 ||
           s_prev.progress != s_last.progress ||
           s_prev.remain_min != s_last.remain_min ||
           s_prev.layer_cur != s_last.layer_cur ||
           s_prev.layer_total != s_last.layer_total;
}

static unsigned dirty_mask(bool full)
{
    if (full)
        return 0xFu;
    unsigned m = 0;
    if (top_card_changed()) m |= 1u;
    if (s_prev.nozzle_x10 != s_last.nozzle_x10 || s_prev.nozzle_target_x10 != s_last.nozzle_target_x10) m |= 2u;
    if (s_prev.bed_x10 != s_last.bed_x10 || s_prev.bed_target_x10 != s_last.bed_target_x10) m |= 4u;
    if (memcmp(s_prev.ams, s_last.ams, sizeof s_last.ams) != 0) m |= 8u;
    return m;
}

static void draw_cam_frame(void)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s) return;
    int y0 = CZ_UI_APP_Y;
    if (s_cam_ok) {
        cz_shapo_blit(s, 0, y0, s_cam_fb, CZ_LCD_WIDTH, CZ_UI_APP_H, NULL);
    } else {
        cz_shapo_fill_rect(s, 0, y0, CZ_LCD_WIDTH, CZ_UI_APP_H, CZ_RGB(12, 16, 24), 255);
        cz_shapo_text(s, 68, y0 + 68, "Camera unavailable", CZ_SHAPO_FONT_UI, CZ_GRAY, NULL);
    }
    cz_shapo_fill_rect(s, 0, y0 + CZ_UI_APP_H - 16, CZ_LCD_WIDTH, 16, CZ_BLACK, 180);
    char bar[64];
    snprintf(bar, sizeof bar, "%s  %s  N:%dC B:%dC  C:HUD",
             s_last.name[0] ? s_last.name : "Cam",
             s_last.state[0] ? s_last.state : "-",
             s_last.nozzle_x10 >= 0 ? s_last.nozzle_x10 / 10 : 0,
             s_last.bed_x10 >= 0 ? s_last.bed_x10 / 10 : 0);
    cz_shapo_text(s, 6, y0 + CZ_UI_APP_H - 13, bar, CZ_SHAPO_FONT_SMALL, CZ_WHITE, NULL);
    cz_ui_set_title("Bambuddy Cam (HW)");
    cz_gfx_present();
}

static void draw_frame(bool full)
{
    if (s_cam_mode) {
        draw_cam_frame();
        return;
    }
    if (!s_bg_valid) {
        hud_bg_draw();
        full = true;
    }
    if (!s_prev_valid || s_prev_demo != s_demo)
        full = true;
    cz_shapo_t *s = cz_shapo_screen();
    if (!s)
        return;
    int y0 = CZ_UI_APP_Y;
    unsigned m = dirty_mask(full);
    if (!m)
        return;
    if (full) {
        cz_shapo_blit(s, 0, y0, s_bg, CZ_LCD_WIDTH, CZ_UI_APP_H, NULL);
        cz_shapo_text(s, 12, y0 + 150, "L/R:prt  C:cam  R:ref  D:demo  Esc:back",
                      CZ_SHAPO_FONT_SMALL, CZ_DARKGRAY, NULL);
        cz_ui_set_title(s_demo ? "Bambuddy demo" : "Bambuddy");
    }
    if (m & 1u) {
        if (!full) blit_card(s, 6, 4, 308, 56);
        draw_header(s);
        draw_progress(s);
    }
    if (m & 2u) {
        if (!full) blit_card(s, 6, 65, 150, 42);
        draw_temp_panel(s, 14, y0 + 70, "Nozzle", s_last.nozzle_x10, s_last.nozzle_target_x10, CZ_ORANGE);
    }
    if (m & 4u) {
        if (!full) blit_card(s, 164, 65, 150, 42);
        draw_temp_panel(s, 172, y0 + 70, "Bed", s_last.bed_x10, s_last.bed_target_x10, CZ_CYAN);
    }
    if (m & 8u) {
        if (!full) blit_card(s, 6, 112, 308, 36);
        draw_ams(s);
    }
    s_prev = s_last;
    s_prev_offline = s_offline;
    s_prev_demo = s_demo;
    s_prev_valid = true;
    cz_gfx_present();
}

/* --------------------------------------------------------------- app ----- */
static void reload_printers(void)
{
    char url[96], host[96];
    int port, poll_s;
    settings_load(url, sizeof url, &poll_s);
    s_np = 0;
    if (s_demo || bb_split_url(url, host, sizeof host, &port) != 0) {
        snprintf(s_printers[0].id, BB_ID_MAX, "demo");
        snprintf(s_printers[0].name, BB_NAME_MAX, "Demo Printer");
        s_np = 1;
    } else {
        char *json = http_get_json(host, port, "/api/v1/printers/");
        if (json) {
            s_np = bb_parse_printers(json, s_printers, BB_MAX_PRINTERS);
            cz_free(json);
        }
        if (s_np <= 0) {
            /* fall back to the base URL as one unnamed printer */
            snprintf(s_printers[0].id, BB_ID_MAX, "0");
            snprintf(s_printers[0].name, BB_NAME_MAX, "Printer");
            s_np = 1;
        }
    }
    if (s_sel >= s_np)
        s_sel = 0;
    bb_status_path(s_printers[s_sel].id, s_status_path, sizeof s_status_path);
}

static void select_printer(int dir)
{
    if (s_np <= 1)
        return;
    s_sel = (s_sel + dir + s_np) % s_np;
    bb_status_path(s_printers[s_sel].id, s_status_path, sizeof s_status_path);
    memset(&s_last, 0, sizeof s_last);
    s_offline = false;
    if (s_demo)
        bb_demo_status(&s_last);
}

static void enter_demo(void)
{
    s_demo = true;
    s_offline = false;
    reload_printers();
    bb_demo_status(&s_last);
}

static void exit_demo(void)
{
    s_demo = false;
    s_bg_valid = false;
    memset(&s_last, 0, sizeof s_last);
    reload_printers();
    poll_now();
}

static int handle_key(u32 code, bool *redraw, bool *full)
{
    switch (code) {
    case CZ_KEY_ESC:
        return -1;
    case CZ_KEY_C:
        s_cam_mode = !s_cam_mode;
        if (s_cam_mode) (void)poll_camera();
        s_prev_valid = false;
        *full = *redraw = true;
        return 0;
    case CZ_KEY_LEFT:
        select_printer(-1);
        *redraw = true;
        return 0;
    case CZ_KEY_RIGHT:
        select_printer(+1);
        *redraw = true;
        return 0;
    case CZ_KEY_R:
        if (s_cam_mode) (void)poll_camera();
        else if (s_demo) bb_demo_status(&s_last);
        else poll_now();
        *full = *redraw = true;
        return 0;
    case CZ_KEY_D:
        s_cam_mode = false;
        if (s_demo) exit_demo();
        else enter_demo();
        s_bg_valid = false;
        *full = *redraw = true;
        return 0;
    default:
        return 0;
    }
}

static void bambuddy_main(void *arg)
{
    bool demo_mode = arg && strcmp((const char *)arg, "demo") == 0;
    s_cam_mode = arg && strcmp((const char *)arg, "cam") == 0;
    s_cam_ok = false;
    char url[96];
    int poll_s;
    settings_load(url, sizeof url, &poll_s);
    if (demo_mode || !url[0]) {
        s_cam_mode = false;
        enter_demo();
    } else {
        reload_printers();
        poll_now();
        if (s_cam_mode) (void)poll_camera();
    }
    cz_ui_set_tick(0);
    s_prev_valid = false;
    draw_frame(true);
    while (!cz_ui_should_quit()) {
        cz_ui_event_t ev;
        int wait_ms = s_demo ? -1 : (s_cam_mode ? 2000 : poll_s * 1000);
        int t = cz_ui_get_event(&ev, wait_ms);
        if (t == CZ_UI_EV_QUIT)
            break;
        bool redraw = (t == CZ_UI_EV_REDRAW || t == CZ_UI_EV_TICK);
        bool full = (t == CZ_UI_EV_REDRAW);
        if (t == CZ_UI_EV_TICK) {
            if (s_cam_mode) (void)poll_camera();
            else poll_now();
        }
        if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED) {
            if (handle_key(ev.key.code, &redraw, &full) < 0)
                break;
        }
        if (redraw)
            draw_frame(full);
    }
    cz_ui_set_tick(0);
}

CZ_APP(bambuddy, .title = "Bambuddy", .main = bambuddy_main, .glyph = 'B',
       .color = CZ_RGB(255, 120, 40), .order = 30);

/* ------------------------------------------------------------- shell ----- */
static int cmd_camfetch(cz_tty_t *tty)
{
    s_demo = false;
    char url[96], host[96], path[96];
    int port, poll_s;
    settings_load(url, sizeof url, &poll_s);
    if (bb_split_url(url, host, sizeof host, &port) != 0) {
        cz_tty_printf(tty, "bambuddy camfetch: bad url\n");
        return 1;
    }
    const char *pid = (s_np > 0 && s_printers[s_sel].id[0]) ? s_printers[s_sel].id : "1";
    snprintf(path, sizeof path, "/api/v1/printers/%s/camera/snapshot", pid);
    u64 t0 = cz_time_us();
    size_t jlen = 0;
    u8 *jpg = http_get_raw(host, port, path, BB_CAM_MAX, &jlen);
    u64 ms = (cz_time_us() - t0) / 1000u;
    cz_tty_printf(tty, "bambuddy camfetch: bytes=%u (%llu ms) hdr=%02x%02x\n",
                  (unsigned)jlen, (unsigned long long)ms,
                  (jpg && jlen >= 2) ? jpg[0] : 0, (jpg && jlen >= 2) ? jpg[1] : 0);
    cz_free(jpg);
    return (jpg && jlen >= 16u) ? 0 : 1;
}

static int cmd_bambuddy(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "open";
    if (strcmp(sub, "status") == 0) {
        char url[96];
        int poll_s;
        settings_load(url, sizeof url, &poll_s);
        CZ_LOGI(BB_TAG, "url %s auth %s", url[0] ? url : "(not set)",
                bb_auth_mode(api_key(), bearer()));
        cz_tty_printf(tty, "bambuddy: url=%s auth=%s poll=%ds\n",
                      url[0] ? url : "(not set)", bb_auth_mode(api_key(), bearer()), poll_s);
        char line[96];
        bb_status_line(&s_last, line, sizeof line);
        cz_tty_printf(tty, "state: %s%s\n", line, s_offline ? " (last fetch failed)" : "");
        return 0;
    }
    if (strcmp(sub, "fetch") == 0) {
        s_demo = false;
        reload_printers();
        poll_now();
        char line[96];
        bb_status_line(&s_last, line, sizeof line);
        cz_tty_printf(tty, "bambuddy fetch: printers=%d path=%s\nstate: %s%s\n",
                      s_np, s_status_path, line, s_offline ? " (fetch failed)" : "");
        return s_offline ? 1 : 0;
    }
    if (strcmp(sub, "camfetch") == 0)
        return cmd_camfetch(tty);
    if (strcmp(sub, "camtest") == 0) {
        s_demo = false;
        u64 t0 = cz_time_us();
        int r = poll_camera();
        u64 ms = (cz_time_us() - t0) / 1000u;
        cz_tty_printf(tty, "bambuddy camtest: r=%d (%llu ms) ok=%d\n",
                      r, (unsigned long long)ms, s_cam_ok ? 1 : 0);
        return r == 0 ? 0 : 1;
    }
    if (strcmp(sub, "cam") == 0)
        return cz_app_launch("bambuddy", (void *)"cam") == 0 ? 0 : 1;
    if (strcmp(sub, "demo") == 0)
        return cz_app_launch("bambuddy", (void *)"demo") == 0 ? 0 : 1;
    if (strcmp(sub, "open") == 0)
        return cz_app_launch("bambuddy", NULL) == 0 ? 0 : 1;
    cz_tty_printf(tty, "usage: bambuddy [status|fetch|cam|demo|open]\n");
    return 2;
}

CZ_SHELL_CMD(bambuddy, "bambuddy [status|fetch|cam|demo|open] - 3D printer dashboard & HW camera", cmd_bambuddy);
