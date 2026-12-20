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
#include "bb_3d.h"

#include <cz/mem.h>
#include <cz/net.h>
#include <cz/services.h>
#include <cz/shapo.h>
#include <cz/tailscale.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/video.h>
#include <string.h>
#include <stdio.h>

#define BB_TAG        "bambuddy"
#define BB_REQ_MAX    1024
#define BB_BODY_MAX   16384
#define BB_ARCH_MAX   49152
#define BB_CAM_MAX    (384u * 1024u)
#define BB_POLL_MIN   2
#define BB_POLL_MAX   300

typedef enum {
    BB_VIEW_HUD = 0,
    BB_VIEW_CAM,
    BB_VIEW_HIST,
    BB_VIEW_3D,
} bb_view_t;

static bb_printer_t s_printers[BB_MAX_PRINTERS];
static int s_np;                 /* printers known (demo: 1) */
static int s_sel;                /* selected printer index */
static char s_status_path[96];
static bb_status_t s_last;       /* last polled / shown state (also for shell) */
static bool s_offline;           /* last fetch failed */
static char s_err_msg[48];       /* honest error status shown in UI */
static bb_view_t s_view;         /* active view: HUD / HW Cam / History / 3D */
static bool s_cam_ok;
static bool s_cam_hud = true;

/* Print history + ShapoGFX 3D STL/G-code preview state. */
static bb_archive_t s_archives[BB_MAX_ARCHIVES];
static int s_na;
static int s_asel;
static bb_mesh_t s_mesh;
static bb_cam3d_t s_cam3d = { 0.6f, 0.55f, 1.0f, -1, 0 };
static bool s_spin3d = true;

/* Cached static HUD background + camera RGB565 surface. */
static u16 s_bg[CZ_LCD_WIDTH * CZ_UI_APP_H];
static u16 s_cam_fb[CZ_LCD_WIDTH * CZ_UI_APP_H];
static bool s_bg_valid;
static bb_status_t s_prev;
static bool s_prev_valid, s_prev_offline;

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
static u8 *http_get_raw_to(const char *host, int port, const char *path,
                           size_t max_bytes, int read_ms, size_t *out_len)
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
    if (rl > 0 && cz_tcp_connect(host, (u16)port, 1500, &sk) == 0) {
        if (cz_sock_write(sk, req, (size_t)rl) == rl) {
            size_t n = 0, clen = 0;
            u8 *hdr_end = NULL;
            while (n < max_bytes) {
                ssize_t r = cz_sock_read(sk, buf + n, max_bytes - n, read_ms);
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

static u8 *http_get_raw(const char *host, int port, const char *path,
                        size_t max_bytes, size_t *out_len)
{
    return http_get_raw_to(host, port, path, max_bytes, 1500, out_len);
}

static char *http_get_json(const char *host, int port, const char *path)
{
    return (char *)http_get_raw(host, port, path, BB_BODY_MAX, NULL);
}

static void draw_loading_banner(const char *msg);

static void ensure_tailscale(void)
{
    cz_tailscale_status_t ts;
    if (cz_tailscale_status(&ts) == 0 && ts.state == CZ_TS_DISCONNECTED) {
        const char *ak = cz_setting_get("tailscale.authkey", "");
        if (ak && ak[0])
            (void)cz_tailscale_up();
    }
}

static int http_stream_gcode(const char *host, int port, const char *path,
                             const char *label, bb_mesh_t *mesh, bool show_ui)
{
    char *req = (char *)cz_malloc(BB_REQ_MAX);
    u8 *chunk = (u8 *)cz_malloc(4096);
    if (!req || !chunk) { cz_free(req); cz_free(chunk); return -CZ_ENOMEM; }
    int rl = bb_build_request(host, port, path, api_key(), bearer(), req, BB_REQ_MAX);
    cz_sock_t *sk = NULL;
    int rc = -CZ_EIO;
    if (rl > 0 && cz_tcp_connect(host, (u16)port, 2000, &sk) == 0) {
        if (cz_sock_write(sk, req, (size_t)rl) == rl) {
            bb_gcode_stream_t st;
            bb_gcode_begin(&st, mesh, label);
            bool in_body = false;
            size_t total = 0, clen = 0, next_ui = 131072u;
            u64 deadline = cz_time_ms() + 40000u;
            while (cz_time_ms() < deadline && total < 4u * 1024u * 1024u) {
                if (show_ui && cz_ui_should_quit()) break;
                ssize_t r = cz_sock_read(sk, chunk, 4096, 2000);
                if (r <= 0) break;
                if (!in_body) {
                    u8 *he = NULL;
                    for (ssize_t i = 3; i < r; i++) {
                        if (memcmp(chunk + i - 3, "\r\n\r\n", 4) == 0) {
                            he = chunk + i + 1;
                            break;
                        }
                    }
                    if (!he || r < 12 || chunk[9] != '2') break;
                    clen = parse_content_length(chunk, (size_t)(he - chunk));
                    in_body = true;
                    size_t bl = (size_t)r - (size_t)(he - chunk);
                    bb_gcode_feed(&st, he, bl);
                    total += bl;
                } else {
                    bb_gcode_feed(&st, chunk, (size_t)r);
                    total += (size_t)r;
                }
                if (show_ui && total >= next_ui) {
                    next_ui += 131072u;
                    char msg[32];
                    if (clen > 0) snprintf(msg, sizeof msg, "Loading 3D %u%%", (unsigned)(total * 100u / clen));
                    else snprintf(msg, sizeof msg, "Loading %uKB", (unsigned)(total / 1024u));
                    draw_loading_banner(msg);
                }
                if (clen > 0 && total >= clen) break;
            }
            if (in_body && bb_gcode_finish(&st) == 0)
                rc = 0;
        }
        cz_sock_close(sk);
    }
    cz_free(req);
    cz_free(chunk);
    return rc;
}

static int load_archives(void)
{
    s_na = 0;
    s_asel = 0;
    s_err_msg[0] = '\0';
    char url[96], host[96];
    int port, poll_s;
    settings_load(url, sizeof url, &poll_s);
    if (bb_split_url(url, host, sizeof host, &port) != 0) {
        snprintf(s_err_msg, sizeof s_err_msg, "bambuddy.url not set");
        return -CZ_EINVAL;
    }
    u8 *raw = http_get_raw(host, port, "/api/v1/archives/?limit=8", BB_ARCH_MAX, NULL);
    if (!raw) {
        snprintf(s_err_msg, sizeof s_err_msg, "Archives HTTP failed");
        return -CZ_EIO;
    }
    int n = bb_parse_archives((const char *)raw, s_archives, BB_MAX_ARCHIVES);
    cz_free(raw);
    if (n <= 0) {
        snprintf(s_err_msg, sizeof s_err_msg, "No archives (%d)", n);
        return -CZ_ENOENT;
    }
    s_na = n;
    return n;
}

static int load_preview_mesh(int archive_idx, bool show_ui)
{
    memset(&s_mesh, 0, sizeof s_mesh);
    s_err_msg[0] = '\0';
    s_cam3d.yaw = 0.65f;
    s_cam3d.pitch = 0.52f;
    s_cam3d.zoom = 1.0f;
    s_cam3d.progress_pct = -1;
    s_cam3d.tint = CZ_RGB(70, 210, 130);
    if (s_na <= 0 && load_archives() <= 0)
        return -CZ_ENOENT;
    int idx = (archive_idx >= 0 && archive_idx < s_na) ? archive_idx : 0;
    const bb_archive_t *a = &s_archives[idx];
    char url[96], host[96], path[96];
    int port, poll_s;
    settings_load(url, sizeof url, &poll_s);
    if (bb_split_url(url, host, sizeof host, &port) != 0) {
        snprintf(s_err_msg, sizeof s_err_msg, "bambuddy.url not set");
        return -CZ_EINVAL;
    }
    snprintf(path, sizeof path, "/api/v1/archives/%d/gcode", a->id);
    s_cam3d.tint = a->color_rgb;
    if (idx == 0 && strcmp(s_last.state, "printing") == 0 && s_last.progress >= 0)
        s_cam3d.progress_pct = s_last.progress;
    int r = http_stream_gcode(host, port, path, a->name, &s_mesh, show_ui);
    if (r < 0)
        snprintf(s_err_msg, sizeof s_err_msg, "G-code fetch failed (%d)", r);
    return r;
}

static void reload_printers(void);

static int poll_camera(void)
{
    char url[96], host[96], path[96];
    int port, poll_s;
    settings_load(url, sizeof url, &poll_s);
    if (bb_split_url(url, host, sizeof host, &port) != 0)
        return -CZ_EINVAL;
    if (s_np <= 0 || strcmp(s_printers[0].id, "0") == 0)
        reload_printers();
    const char *pid = (s_np > 0 && s_printers[s_sel].id[0] && strcmp(s_printers[s_sel].id, "0") != 0)
                      ? s_printers[s_sel].id : "1";
    snprintf(path, sizeof path, "/api/v1/printers/%s/camera/snapshot", pid);
    size_t jlen = 0;
    u8 *jpg = http_get_raw_to(host, port, path, BB_CAM_MAX, 3500, &jlen);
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
    if (bb_split_url(url, host, sizeof host, &port) != 0)
        return;
    if (s_np <= 0 || strcmp(s_printers[0].id, "0") == 0 || s_offline)
        reload_printers();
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
    snprintf(nm, sizeof nm, "%s", s_last.name[0] ? s_last.name : "Bambuddy");
    cz_shapo_text(s, 14, y0 + 8, nm, CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    const char *state = s_offline ? "offline"
                                  : (s_last.state[0] ? s_last.state : "-");
    cz_color_t fg, bgc;
    state_color_name(state, &fg, &bgc);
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
    if (s_cam_hud) {
        cz_shapo_fill_rect(s, 0, y0 + CZ_UI_APP_H - 16, CZ_LCD_WIDTH, 16, CZ_BLACK, 180);
        char bar[64];
        snprintf(bar, sizeof bar, "%.10s N:%d B:%d R:ref Spc:HUD V:back",
                 s_last.name[0] ? s_last.name : (s_np > 0 ? s_printers[s_sel].name : "Cam"),
                 s_last.nozzle_x10 >= 0 ? s_last.nozzle_x10 / 10 : 0,
                 s_last.bed_x10 >= 0 ? s_last.bed_x10 / 10 : 0);
        cz_shapo_text(s, 6, y0 + CZ_UI_APP_H - 13, bar, CZ_SHAPO_FONT_SMALL, CZ_WHITE, NULL);
    }
    cz_ui_set_title("Bambuddy Cam (HW)");
    cz_gfx_present();
}

static void draw_hist_frame(void)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s) return;
    int y0 = CZ_UI_APP_Y;
    cz_shapo_fill_rect(s, 0, y0, CZ_LCD_WIDTH, CZ_UI_APP_H, CZ_RGB(14, 18, 28), 255);
    if (s_na <= 0) {
        const char *m = s_err_msg[0] ? s_err_msg : "No archives";
        cz_shapo_text(s, 24, y0 + 62, m, CZ_SHAPO_FONT_UI, CZ_GRAY, NULL);
    } else {
        int show = s_na > 6 ? 6 : s_na;
        int start = s_asel >= show ? s_asel - show + 1 : 0;
        for (int i = 0; i < show && start + i < s_na; i++) {
            int idx = start + i;
            int ry = y0 + 6 + i * 21;
            bool sel = (idx == s_asel);
            if (sel)
                cz_shapo_fill_round_rect(s, 6, ry, 308, 19, 4, CZ_RGB(38, 54, 82), 255);
            cz_shapo_fill_circle(s, 16, ry + 9, 4, s_archives[idx].color_rgb, 255);
            char row[40];
            snprintf(row, sizeof row, "#%d %.22s", s_archives[idx].id, s_archives[idx].name);
            cz_shapo_text(s, 26, ry + 3, row, CZ_SHAPO_FONT_SMALL,
                          sel ? CZ_WHITE : CZ_RGB(190, 200, 215), NULL);
            char st[16];
            snprintf(st, sizeof st, "%.8s", s_archives[idx].status);
            int sw = cz_shapo_text_width(st, CZ_SHAPO_FONT_SMALL);
            cz_shapo_text(s, 308 - sw, ry + 3, st, CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
        }
    }
    cz_shapo_fill_rect(s, 0, y0 + CZ_UI_APP_H - 16, CZ_LCD_WIDTH, 16, CZ_RGB(22, 30, 46), 255);
    cz_shapo_text(s, 8, y0 + CZ_UI_APP_H - 13, "U/D:sel  Ent:3D  V:cam  R:ref  Esc:HUD",
                  CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
    cz_ui_set_title("Bambuddy History");
    cz_gfx_present();
}

static void draw_3d_frame(void)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s) return;
    int y0 = CZ_UI_APP_Y;
    cz_shapo_fill_rect(s, 0, y0, CZ_LCD_WIDTH, CZ_UI_APP_H, CZ_RGB(12, 16, 26), 255);
    if (s_mesh.kind != BB_MESH_NONE && s_mesh.count > 0) {
        bb_3d_render(s, &s_mesh, &s_cam3d, 0, y0, CZ_LCD_WIDTH, CZ_UI_APP_H - 16);
    } else {
        const char *m = s_err_msg[0] ? s_err_msg : "No 3D model loaded";
        cz_shapo_text(s, 24, y0 + 62, m, CZ_SHAPO_FONT_UI, CZ_GRAY, NULL);
    }
    cz_shapo_fill_rect(s, 0, y0 + CZ_UI_APP_H - 16, CZ_LCD_WIDTH, 16, CZ_BLACK, 190);
    char bar[64];
    snprintf(bar, sizeof bar, "%.14s (%d) L/R U/D I/O Spc",
             s_mesh.label[0] ? s_mesh.label : "-", s_mesh.count);
    cz_shapo_text(s, 6, y0 + CZ_UI_APP_H - 13, bar, CZ_SHAPO_FONT_SMALL, CZ_WHITE, NULL);
    cz_ui_set_title(s_mesh.kind == BB_MESH_STL ? "Bambuddy 3D STL" : "Bambuddy 3D Print");
    cz_gfx_present();
}

static void draw_frame(bool full)
{
    if (s_view == BB_VIEW_CAM) { draw_cam_frame(); return; }
    if (s_view == BB_VIEW_HIST) { draw_hist_frame(); return; }
    if (s_view == BB_VIEW_3D) { draw_3d_frame(); return; }
    if (!s_bg_valid) {
        hud_bg_draw();
        full = true;
    }
    if (!s_prev_valid)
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
        cz_shapo_fill_rect(s, 0, y0 + 148, CZ_LCD_WIDTH, 10, CZ_RGB(22, 30, 46), 255);
        cz_shapo_text(s, 14, y0 + 149, "P:3D  H:hist  V:cam  R:ref  Esc:back",
                      CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
        cz_ui_set_title("Bambuddy");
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
    if (bb_split_url(url, host, sizeof host, &port) == 0) {
        char *json = http_get_json(host, port, "/api/v1/printers/");
        if (json) {
            s_np = bb_parse_printers(json, s_printers, BB_MAX_PRINTERS);
            cz_free(json);
        }
    }
    if (s_np <= 0) {
        snprintf(s_printers[0].id, BB_ID_MAX, "0");
        snprintf(s_printers[0].name, BB_NAME_MAX, "Printer");
        s_np = 1;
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
}

static int handle_key_3d(u32 code, bool *redraw, bool *full)
{
    if (code == CZ_KEY_ESC) {
        s_view = BB_VIEW_HUD;
        s_prev_valid = false;
        *full = *redraw = true;
        return 0;
    }
    if (code == CZ_KEY_LEFT)  { s_spin3d = false; s_cam3d.yaw -= 0.25f; *redraw = true; }
    else if (code == CZ_KEY_RIGHT) { s_spin3d = false; s_cam3d.yaw += 0.25f; *redraw = true; }
    else if (code == CZ_KEY_UP)    { s_cam3d.pitch += 0.15f; if (s_cam3d.pitch > 1.4f) s_cam3d.pitch = 1.4f; *redraw = true; }
    else if (code == CZ_KEY_DOWN)  { s_cam3d.pitch -= 0.15f; if (s_cam3d.pitch < -0.2f) s_cam3d.pitch = -0.2f; *redraw = true; }
    else if (code == CZ_KEY_I || code == CZ_KEY_EQUAL) { s_cam3d.zoom *= 1.18f; if (s_cam3d.zoom > 2.6f) s_cam3d.zoom = 2.6f; *redraw = true; }
    else if (code == CZ_KEY_O || code == CZ_KEY_MINUS) { s_cam3d.zoom /= 1.18f; if (s_cam3d.zoom < 0.5f) s_cam3d.zoom = 0.5f; *redraw = true; }
    else if (code == CZ_KEY_0 || code == CZ_KEY_R) { s_cam3d.yaw = 0.65f; s_cam3d.pitch = 0.52f; s_cam3d.zoom = 1.0f; *redraw = true; }
    else if (code == CZ_KEY_SPACE) { s_spin3d = !s_spin3d; *redraw = true; }
    else if (code == CZ_KEY_H) {
        draw_loading_banner("Loading history...");
        (void)load_archives();
        s_view = BB_VIEW_HIST;
        *full = *redraw = true;
    }
    else if (code == CZ_KEY_V) {
        draw_loading_banner("Loading camera...");
        s_view = BB_VIEW_CAM;
        (void)poll_camera();
        *full = *redraw = true;
    }
    return 0;
}

static void draw_loading_banner(const char *msg)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s) return;
    int y0 = CZ_UI_APP_Y;
    cz_shapo_fill_round_rect(s, 72, y0 + 58, 176, 32, 8, CZ_RGB(20, 28, 44), 235);
    cz_shapo_draw_round_rect(s, 72, y0 + 58, 176, 32, 8, CZ_RGB(80, 140, 220));
    int tw = cz_shapo_text_width(msg, CZ_SHAPO_FONT_UI);
    cz_shapo_text(s, 160 - tw / 2, y0 + 67, msg, CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    cz_gfx_present();
}

static int handle_key_hist(u32 code, bool *redraw, bool *full)
{
    if (code == CZ_KEY_ESC) {
        s_view = BB_VIEW_HUD;
        s_prev_valid = false;
        *full = *redraw = true;
        return 0;
    }
    if (code == CZ_KEY_UP && s_na > 0) { s_asel = (s_asel - 1 + s_na) % s_na; *redraw = true; }
    else if (code == CZ_KEY_DOWN && s_na > 0) { s_asel = (s_asel + 1) % s_na; *redraw = true; }
    else if (code == CZ_KEY_R) { draw_loading_banner("Loading history..."); (void)load_archives(); *redraw = true; }
    else if (code == CZ_KEY_V) {
        draw_loading_banner("Loading camera...");
        (void)poll_camera();
        s_view = BB_VIEW_CAM;
        *full = *redraw = true;
    }
    else if (code == CZ_KEY_ENTER) {
        draw_loading_banner("Loading 3D...");
        (void)load_preview_mesh(s_asel, true);
        s_view = BB_VIEW_3D;
        s_spin3d = true;
        *full = *redraw = true;
    }
    return 0;
}

static int handle_key(u32 code, bool *redraw, bool *full)
{
    if (s_view == BB_VIEW_3D)   return handle_key_3d(code, redraw, full);
    if (s_view == BB_VIEW_HIST) return handle_key_hist(code, redraw, full);
    if (code == CZ_KEY_ESC) {
        if (s_view == BB_VIEW_CAM) {
            s_view = BB_VIEW_HUD;
            s_prev_valid = false;
            *full = *redraw = true;
            return 0;
        }
        return -1;
    }
    if (code == CZ_KEY_V) {
        s_view = (s_view == BB_VIEW_CAM) ? BB_VIEW_HUD : BB_VIEW_CAM;
        if (s_view == BB_VIEW_CAM) { draw_loading_banner("Loading camera..."); (void)poll_camera(); }
        s_prev_valid = false;
        *full = *redraw = true;
    } else if (code == CZ_KEY_P) {
        draw_loading_banner("Loading 3D...");
        (void)load_preview_mesh(0, true);
        s_view = BB_VIEW_3D;
        s_spin3d = true;
        *full = *redraw = true;
    } else if (code == CZ_KEY_H) {
        draw_loading_banner("Loading history...");
        (void)load_archives();
        s_view = BB_VIEW_HIST;
        *full = *redraw = true;
    } else if (code == CZ_KEY_SPACE && s_view == BB_VIEW_CAM) {
        s_cam_hud = !s_cam_hud;
        *full = *redraw = true;
    } else if (code == CZ_KEY_LEFT) {
        select_printer(-1); *redraw = true;
    } else if (code == CZ_KEY_RIGHT) {
        select_printer(+1); *redraw = true;
    } else if (code == CZ_KEY_R) {
        draw_loading_banner("Refreshing...");
        if (s_view == BB_VIEW_CAM) (void)poll_camera();
        else poll_now();
        *full = *redraw = true;
    }
    return 0;
}

static bb_view_t parse_launch_view(const char *arg)
{
    if (!arg) return BB_VIEW_HUD;
    if (strcmp(arg, "cam") == 0)     return BB_VIEW_CAM;
    if (strcmp(arg, "preview") == 0) return BB_VIEW_3D;
    if (strcmp(arg, "hist") == 0)    return BB_VIEW_HIST;
    return BB_VIEW_HUD;
}

static void bambuddy_deferred_sync(void)
{
    ensure_tailscale();
    if (s_np <= 0 || strcmp(s_printers[0].id, "0") == 0)
        reload_printers();
    poll_now();
    if (s_view == BB_VIEW_CAM)       (void)poll_camera();
    else if (s_view == BB_VIEW_HIST) (void)load_archives();
    else if (s_view == BB_VIEW_3D)   (void)load_preview_mesh(0, true);
}

static int bambuddy_wait_ms(bool need_sync, int poll_s)
{
    if (need_sync) return 10;
    if (s_view == BB_VIEW_3D && s_spin3d) return 65;
    return s_view == BB_VIEW_CAM ? 8000 : poll_s * 1000;
}

static void bambuddy_handle_tick(bool *need_sync, bool *redraw, bool *full)
{
    if (*need_sync) {
        *need_sync = false;
        bambuddy_deferred_sync();
        *full = *redraw = true;
    } else if (s_view == BB_VIEW_3D && s_spin3d) {
        s_cam3d.yaw += 0.08f;
        *redraw = true;
    } else if (s_view == BB_VIEW_CAM) {
        (void)poll_camera();
    } else if (s_view == BB_VIEW_HUD) {
        poll_now();
    }
}

static void bambuddy_main(void *arg)
{
    int poll_s = 5;
    char url[96];
    settings_load(url, sizeof url, &poll_s);
    s_view = parse_launch_view((const char *)arg);
    s_cam_ok = false;
    cz_ui_set_tick(0);
    s_prev_valid = false;
    /* Draw immediately (< 10 ms) BEFORE any network I/O so launch is instant. */
    draw_frame(true);
    bool need_sync = url[0] != '\0';
    if (need_sync)
        draw_loading_banner("Connecting...");
    while (!cz_ui_should_quit()) {
        cz_ui_event_t ev;
        int t = cz_ui_get_event(&ev, bambuddy_wait_ms(need_sync, poll_s));
        if (t == CZ_UI_EV_QUIT) break;
        bool redraw = (t == CZ_UI_EV_REDRAW || t == CZ_UI_EV_TICK || t == CZ_UI_EV_NONE);
        bool full = (t == CZ_UI_EV_REDRAW);
        if (t == CZ_UI_EV_NONE || t == CZ_UI_EV_TICK)
            bambuddy_handle_tick(&need_sync, &redraw, &full);
        if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED) {
            if (handle_key(ev.key.code, &redraw, &full) < 0) break;
        }
        if (redraw) draw_frame(full);
    }
    cz_ui_set_tick(0);
}

CZ_APP(bambuddy, .title = "Bambuddy", .main = bambuddy_main, .glyph = 'B',
       .color = CZ_RGB(255, 120, 40), .order = 30);

/* ------------------------------------------------------------- shell ----- */
static int cmd_camfetch(cz_tty_t *tty)
{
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
    u8 *jpg = http_get_raw_to(host, port, path, BB_CAM_MAX, 3500, &jlen);
    u64 ms = (cz_time_us() - t0) / 1000u;
    cz_tty_printf(tty, "bambuddy camfetch: bytes=%u (%llu ms) hdr=%02x%02x\n",
                  (unsigned)jlen, (unsigned long long)ms,
                  (jpg && jlen >= 2) ? jpg[0] : 0, (jpg && jlen >= 2) ? jpg[1] : 0);
    cz_free(jpg);
    return (jpg && jlen >= 16u) ? 0 : 1;
}

static int cmd_launch_view(const char *sub)
{
    static const char *const views[] = { "cam", "preview", "hist" };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(views); i++) {
        if (strcmp(sub, views[i]) == 0)
            return cz_app_launch("bambuddy", (void *)views[i]) == 0 ? 0 : 1;
    }
    if (strcmp(sub, "open") == 0)
        return cz_app_launch("bambuddy", NULL) == 0 ? 0 : 1;
    return -1;
}

static int cmd_diag(cz_tty_t *tty, const char *sub)
{
    if (strcmp(sub, "camfetch") == 0) return cmd_camfetch(tty);
    if (strcmp(sub, "camtest") == 0) {
        u64 t0 = cz_time_us();
        int r = poll_camera();
        cz_tty_printf(tty, "bambuddy camtest: r=%d (%llu ms) ok=%d\n",
                      r, (unsigned long long)((cz_time_us() - t0) / 1000u), s_cam_ok ? 1 : 0);
        return r == 0 ? 0 : 1;
    }
    if (strcmp(sub, "histtest") == 0) {
        u64 t0 = cz_time_us();
        int n = load_archives();
        cz_tty_printf(tty, "bambuddy histtest: n=%d (%llu ms) err=%s\n",
                      n, (unsigned long long)((cz_time_us() - t0) / 1000u), s_err_msg);
        for (int i = 0; i < s_na && i < 3; i++)
            cz_tty_printf(tty, "  #%d %s (%s, L%d)\n",
                          s_archives[i].id, s_archives[i].name, s_archives[i].status, s_archives[i].layers);
        return n > 0 ? 0 : 1;
    }
    if (strcmp(sub, "prevtest") == 0) {
        u64 t0 = cz_time_us();
        int r = load_preview_mesh(0, false);
        cz_tty_printf(tty, "bambuddy prevtest: r=%d (%llu ms) kind=%d count=%d layers=%d cx=%d cy=%d inv=%d err=%s\n",
                      r, (unsigned long long)((cz_time_us() - t0) / 1000u),
                      (int)s_mesh.kind, s_mesh.count, s_mesh.max_layer,
                      (int)s_mesh.cx, (int)s_mesh.cy, (int)(s_mesh.inv_radius * 1000.0f), s_err_msg);
        return r == 0 ? 0 : 1;
    }
    return -1;
}

static int cmd_bambuddy(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "open";
    int lr = cmd_launch_view(sub);
    if (lr >= 0) return lr;
    int dr = cmd_diag(tty, sub);
    if (dr >= 0) return dr;
    if (strcmp(sub, "status") == 0) {
        char url[96], line[96];
        int poll_s;
        settings_load(url, sizeof url, &poll_s);
        cz_tty_printf(tty, "bambuddy: url=%s auth=%s poll=%ds\n",
                      url[0] ? url : "(not set)", bb_auth_mode(api_key(), bearer()), poll_s);
        bb_status_line(&s_last, line, sizeof line);
        cz_tty_printf(tty, "state: %s%s\n", line, s_offline ? " (last fetch failed)" : "");
        return 0;
    }
    if (strcmp(sub, "fetch") == 0) {
        reload_printers();
        poll_now();
        char line[96];
        bb_status_line(&s_last, line, sizeof line);
        cz_tty_printf(tty, "bambuddy fetch: printers=%d path=%s\nstate: %s%s\n",
                      s_np, s_status_path, line, s_offline ? " (fetch failed)" : "");
        return s_offline ? 1 : 0;
    }
    cz_tty_printf(tty, "usage: bambuddy [status|fetch|cam|preview|hist|open|histtest|prevtest]\n");
    return 2;
}

CZ_SHELL_CMD(bambuddy, "bambuddy [status|fetch|cam|preview|hist|open] - 3D printer dashboard, 3D preview & HW camera", cmd_bambuddy);
