/* Camera app: live viewfinder, photos to /sd/DCIM (24-bit BMP), photo viewer.
 *
 * The launcher hides it when there is no camera (Cardputer Zero Lite); opened
 * anyway (`app camera`) it says so.  The viewfinder loop is paced by the
 * camera's frames (no timer).  Full screen, laid out like a camera's display
 * (see "drawing" below).  The sensor runs only while the viewfinder is
 * on screen: it stops in the photo viewer, when the display sleeps and when
 * the app quits.  Docs: docs/modules/camera.md, docs/USAGE.md. */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/camera.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appkit.h"

/* Full screen, black, like a camera's own display: the 4:3 viewfinder on the
 * left with the exposure laid over it, a control column on the right (time,
 * battery, photo size, shutter button, last photo), the key line below. */
#define SCR_W  CZ_LCD_WIDTH
#define VF_W   212                     /* 4:3 viewfinder, 212 x 159 */
#define VF_H   159
#define VF_X   0
#define VF_Y   0
#define COL_X  VF_W                    /* control column, 108 x 159 */
#define COL_W  (SCR_W - VF_W)
#define COL_CX (COL_X + COL_W / 2)
#define SHUT_Y 86                      /* shutter button centre */
#define TH_W   40                      /* last photo thumbnail */
#define TH_H   30
#define TH_X   (COL_X + 8)
#define TH_Y   114
#define PB_W   SCR_W                   /* playback: the photo fits 320 x 159 */
#define PB_H   VF_H
#define MAX_PHOTOS 512
#define DCIM   "/sd/DCIM"

#define C_BG     CZ_BLACK
#define C_FG     CZ_WHITE
#define C_DIM    CZ_RGB(160, 160, 160)
#define C_FAINT  CZ_RGB(90, 90, 90)
#define C_LINE   CZ_RGB(48, 48, 48)
#define C_HI     CZ_RGB(255, 196, 40)  /* selected size, status */
#define C_REC    CZ_RGB(230, 52, 40)   /* saving */

static struct {
    bool open;
    int  err;                  /* last open / frame error, 0 none */
    u16  raw_w, raw_h;
    int  size_idx;             /* photo size: raw >> size_idx */
    bool grid;
    bool saving;
    int  nphotos;
    char last[32];             /* newest photo name */
    bool thumb_ok;             /* thumb holds the newest photo */
    u32  thumb_gen;
    char panel_key[96];        /* what the column shows (redraw on change) */
    char errmsg[64];
    char note[48];            /* "Saved IMG_0001.bmp" in the viewfinder for a while */
    u16  note_col;
    u64  note_until;
    int  batt;                 /* percent, -1 unknown */
    bool batt_chg;
    u64  batt_ms;
    cz_camera_frame_t f;
    u16  xmap[VF_W], ymap[VF_H];
    u16  buf[PB_W * PB_H];     /* viewfinder (VF_W stride) or playback (PB_W stride) */
    u16  thumb[TH_W * TH_H];
    char names[MAX_PHOTOS][16];
} st;

static bool cam_available(void)
{
    return AK_HAVE(cz_camera_present) && cz_camera_present();
}

static void photo_size(int idx, u16 *w, u16 *h)
{
    *w = (u16)(st.raw_w >> idx);
    *h = (u16)(st.raw_h >> idx);
}

/* ---- BMP reading -------------------------------------------------------------------- */
static u32 rd32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* Decode a 24-bit (or 16-bit 565 bit-field, as `screenshot` writes) BMP,
 * scaled to fit bw x bh, centred on black, into out.  0 or -CZ_E*. */
static int load_bmp(const char *path, u16 *out, int bw, int bh, u16 *iw, u16 *ih)
{
    cz_file_t *fp;
    int r = cz_open(path, CZ_O_RDONLY, &fp);
    if (r < 0)
        return r;
    u8 hd[54];
    r = -CZ_EINVAL;
    u8 *row = NULL;
    if (cz_read(fp, hd, sizeof(hd)) != (ssize_t)sizeof(hd) || hd[0] != 'B' || hd[1] != 'M')
        goto out;
    u32 off = rd32(hd + 10), comp = rd32(hd + 30);
    i32 w = (i32)rd32(hd + 18), h = (i32)rd32(hd + 22);
    u16 bpp = (u16)(hd[28] | hd[29] << 8);
    bool topdown = h < 0;
    if (h < 0)
        h = -h;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || !((bpp == 24 && comp == 0) || (bpp == 16 && comp == 3)))
        goto out;
    u32 rowbytes = ((u32)w * (bpp / 8u) + 3u) & ~3u;
    row = cz_malloc(rowbytes);
    if (!row) {
        r = -CZ_ENOMEM;
        goto out;
    }
    int dw = bw, dh = (int)((i64)h * bw / w);
    if (dh > bh) {
        dh = bh;
        dw = (int)((i64)w * bh / h);
    }
    if (dw < 1)
        dw = 1;
    if (dh < 1)
        dh = 1;
    int ox = (bw - dw) / 2, oy = (bh - dh) / 2;
    for (int i = 0; i < bw * bh; i++)
        out[i] = CZ_BLACK;
    for (int y = 0; y < dh; y++) {
        i32 sy = (i32)((i64)y * h / dh);
        i32 fy = topdown ? sy : h - 1 - sy;
        if (cz_seek(fp, (i64)off + (i64)fy * rowbytes, CZ_SEEK_SET) < 0 || cz_read(fp, row, rowbytes) != (ssize_t)rowbytes) {
            r = -CZ_EIO;
            goto out;
        }
        u16 *dst = out + (oy + y) * bw + ox;
        for (int x = 0; x < dw; x++) {
            i32 sx = (i32)((i64)x * w / dw);
            if (bpp == 24) {
                const u8 *p = row + sx * 3;
                dst[x] = CZ_RGB(p[2], p[1], p[0]);
            } else {
                dst[x] = (u16)(row[sx * 2] | row[sx * 2 + 1] << 8);
            }
        }
        if ((y & 15) == 15)
            cz_yield();
    }
    *iw = (u16)w;
    *ih = (u16)h;
    r = 0;
out:
    cz_free(row);
    cz_close(fp);
    return r;
}

/* ---- photo list ----------------------------------------------------------------- */
static int name_cmp(const void *a, const void *b)
{
    return ak_natcmp((const char *)a, (const char *)b);
}

static void scan_photos(void)
{
    char before[sizeof(st.last)];
    memcpy(before, st.last, sizeof(before));
    st.nphotos = 0;
    cz_dir_t *d;
    if (cz_opendir(DCIM, &d) == 0) {
        cz_dirent_t e;
        while (cz_readdir(d, &e) == 1 && st.nphotos < MAX_PHOTOS) {
            size_t n = strlen(e.name);
            if (e.is_dir || n < 5 || n >= sizeof(st.names[0]) || strcasecmp(e.name + n - 4, ".bmp"))
                continue;
            memcpy(st.names[st.nphotos++], e.name, n + 1);
        }
        cz_closedir(d);
    }
    qsort(st.names, (size_t)st.nphotos, sizeof(st.names[0]), name_cmp);
    snprintf(st.last, sizeof(st.last), "%s", st.nphotos ? st.names[st.nphotos - 1] : "");
    if (strcmp(before, st.last) || !st.thumb_ok) {
        /* the newest photo changed (deleted, or another app wrote one): its thumbnail */
        st.thumb_ok = false;
        if (st.last[0]) {
            char path[64];
            u16 w, h;
            snprintf(path, sizeof(path), "%s/%s", DCIM, st.last);
            st.thumb_ok = load_bmp(path, st.thumb, TH_W, TH_H, &w, &h) == 0;
        }
        st.thumb_gen++;
    }
}

/* ---- drawing -------------------------------------------------------------------- */
/* The key line (the bottom line of every screen), in the camera's colours. */
static void draw_keys(const char *hint)
{
    cz_gfx_fill_rect(0, AK_FOOTER_Y, SCR_W, CZ_LCD_HEIGHT - AK_FOOTER_Y, C_BG);
    cz_gfx_hline(0, AK_FOOTER_Y, SCR_W, C_LINE);
    ak_text_fit(6, AK_FOOTER_Y + 2, hint, SCR_W - 12, &cz_font_6x8, C_DIM, C_BG);
}

static void draw_message(const char *title, const char *line1, const char *line2)
{
    cz_gfx_fill_rect(0, 0, SCR_W, AK_FOOTER_Y, C_BG);
    cz_gfx_text_center(40, title, &cz_font_8x16, C_FG, C_BG);
    if (line1)
        cz_gfx_text_center(66, line1, &cz_font_6x8, C_DIM, C_BG);
    if (line2)
        cz_gfx_text_center(80, line2, &cz_font_6x8, C_DIM, C_BG);
    draw_keys("Esc back");
    cz_gfx_present();
}

/* Text on a dark see-through backing, over the picture. */
static int pill(int x, int y, const char *s, const cz_font_t *f, cz_color_t fg)
{
    int w = cz_gfx_text_width(s, f) + 8;
    cz_gfx_fill_rect_alpha(x, y, w, f->height + 4, CZ_BLACK, 150);
    cz_gfx_text(x + 4, y + 2, s, f, fg, fg);
    return x + w;
}

/* A message in the viewfinder's corner label for ms (at most 34 characters fit). */
static void note(const char *msg, cz_color_t col, u32 ms)
{
    snprintf(st.note, sizeof(st.note), "%.34s", msg);
    st.note_col = col;
    st.note_until = cz_time_us() + (u64)ms * 1000u;
}

/* Exposure as a shutter speed: "1/154", "1/8", "0.5"" (seconds). */
static void fmt_shutter(char *out, size_t n, u32 us)
{
    if (!us)
        snprintf(out, n, "-");
    else if (us < 250000)
        snprintf(out, n, "1/%u", (unsigned)((1000000u + us / 2) / us));
    else
        snprintf(out, n, "%u.%u\"", (unsigned)(us / 1000000u), (unsigned)(us % 1000000u / 100000u));
}

/* Over the viewfinder: frame rate (or a status), focus marks, grid, exposure. */
static void draw_vf_overlay(const char *status)
{
    cz_camera_info_t ci;
    cz_camera_info(&ci);
    char s[32];
    if (st.note[0] && cz_time_us() >= st.note_until)
        st.note[0] = 0;
    if (status)
        pill(VF_X + 4, VF_Y + 4, status, &cz_font_6x8, C_HI);
    else if (st.note[0])
        pill(VF_X + 4, VF_Y + 4, st.note, &cz_font_6x8, st.note_col);
    else {
        snprintf(s, sizeof(s), "%u.%u fps", ci.fps_x10 / 10, ci.fps_x10 % 10);
        pill(VF_X + 4, VF_Y + 4, s, &cz_font_6x8, C_FG);
    }
    if (st.grid) {                          /* rule of thirds */
        for (int i = 1; i < 3; i++) {
            cz_gfx_vline(VF_X + VF_W * i / 3, VF_Y, VF_H, C_DIM);
            cz_gfx_hline(VF_X, VF_Y + VF_H * i / 3, VF_W, C_DIM);
        }
    }
    /* focus marks: the corners of a 4:3 box in the middle */
    int bw = 44, bh = 33, l = 7;
    int x0 = VF_X + (VF_W - bw) / 2, y0 = VF_Y + (VF_H - bh) / 2, x1 = x0 + bw - 1, y1 = y0 + bh - 1;
    for (int t = 0; t < 2; t++) {
        cz_gfx_hline(x0, y0 + t, l, C_FG);
        cz_gfx_vline(x0 + t, y0, l, C_FG);
        cz_gfx_hline(x1 - l + 1, y0 + t, l, C_FG);
        cz_gfx_vline(x1 - t, y0, l, C_FG);
        cz_gfx_hline(x0, y1 - t, l, C_FG);
        cz_gfx_vline(x0 + t, y1 - l + 1, l, C_FG);
        cz_gfx_hline(x1 - l + 1, y1 - t, l, C_FG);
        cz_gfx_vline(x1 - t, y1 - l + 1, l, C_FG);
    }
    /* exposure band, as on a camera's display */
    int by = VF_Y + VF_H - 19;
    cz_gfx_fill_rect_alpha(VF_X, by, VF_W, 19, CZ_BLACK, 150);
    fmt_shutter(s, sizeof(s), ci.exposure_us);
    int x = cz_gfx_text(VF_X + 6, by + 2, s, &cz_font_8x16, C_FG, C_FG);
    snprintf(s, sizeof(s), "ISO %u", (unsigned)((ci.gain_x256 * 100u + 128u) / 256u));
    cz_gfx_text(x + 14, by + 2, s, &cz_font_8x16, C_FG, C_FG);
    cz_gfx_text_right(VF_X + VF_W - 6, by + 6, "AUTO", &cz_font_6x8, C_DIM, C_DIM);   /* exposure mode */
}

static void draw_battery(int xr, int y)
{
    char s[8];
    if (st.batt < 0)
        snprintf(s, sizeof(s), "--");
    else
        snprintf(s, sizeof(s), "%d%%", st.batt);
    int bx = xr - 13;                          /* body 11 x 6, tip 1 x 2 */
    cz_gfx_rect(bx, y + 1, 11, 6, C_DIM);
    cz_gfx_fill_rect(bx + 11, y + 3, 1, 2, C_DIM);
    if (st.batt > 0)
        cz_gfx_fill_rect(bx + 1, y + 2, (st.batt * 9 + 50) / 100, 4,
                         st.batt_chg ? CZ_RGB(80, 200, 90) : st.batt <= 15 ? C_REC : C_FG);
    cz_gfx_text_right(bx - 3, y, s, &cz_font_6x8, C_DIM, C_BG);
}

/* The control column; redrawn only when something on it changes. */
static void draw_column(void)
{
    u64 now = cz_time_ms();
    if (!st.batt_ms || now - st.batt_ms >= 10000) {
        cz_battery_t b;
        st.batt = cz_battery_get(&b) == 0 ? b.percent : -1;
        st.batt_chg = st.batt >= 0 && b.charging;
        st.batt_ms = now ? now : 1;
    }
    char clk[8] = "";
    i64 wall = cz_wallclock();
    if (wall >= 1577836800) {               /* the clock is set */
        i64 local = wall + (i64)cz_setting_get_int("time.tz_offset_min", cz_setting_get_int("time.tz_min", 0)) * 60;
        i64 day = ((local % 86400) + 86400) % 86400;
        snprintf(clk, sizeof(clk), "%02d:%02d", (int)(day / 3600), (int)(day / 60 % 60));
    }
    char key[sizeof(st.panel_key)];
    snprintf(key, sizeof(key), "%s|%d|%d|%d|%d|%d|%s|%u|%d", clk, st.batt, st.batt_chg, st.size_idx, st.saving,
             st.nphotos, st.last, st.thumb_gen, st.thumb_ok);
    if (!strcmp(key, st.panel_key))
        return;
    memcpy(st.panel_key, key, sizeof(key));

    cz_gfx_fill_rect(COL_X, 0, COL_W, AK_FOOTER_Y, C_BG);
    cz_gfx_vline(COL_X, 0, AK_FOOTER_Y, C_LINE);
    /* time and battery */
    if (clk[0])
        cz_gfx_text(COL_X + 7, 4, clk, &cz_font_6x8, C_DIM, C_BG);
    draw_battery(SCR_W - 5, 4);
    /* photo size: the three sizes as dots, the chosen one lit */
    u16 w, h;
    photo_size(st.size_idx, &w, &h);
    char s[32];
    cz_gfx_text(COL_CX - cz_gfx_text_width("PHOTO SIZE", &cz_font_5x7) / 2, 19, "PHOTO SIZE", &cz_font_5x7,
                C_FAINT, C_BG);
    snprintf(s, sizeof(s), "%ux%u", w, h);
    cz_gfx_text(COL_CX - cz_gfx_text_width(s, &cz_font_8x16) / 2, 28, s, &cz_font_8x16, C_FG, C_BG);
    u32 px = (u32)w * h;
    if (px >= 1000000u)
        snprintf(s, sizeof(s), "%u.%u MP", (unsigned)(px / 1000000u), (unsigned)(px % 1000000u / 100000u));
    else
        snprintf(s, sizeof(s), "0.%02u MP", (unsigned)((px + 5000u) / 10000u));
    cz_gfx_text(COL_CX - cz_gfx_text_width(s, &cz_font_6x8) / 2, 45, s, &cz_font_6x8, C_DIM, C_BG);
    for (int i = 0; i < 3; i++) {
        int cx = COL_CX - 10 + i * 10;
        if (i == st.size_idx)
            cz_gfx_circle(cx, 59, 2, C_HI, true);
        else
            cz_gfx_circle(cx, 59, 2, C_FAINT, false);
    }
    /* shutter button */
    cz_gfx_circle(COL_CX, SHUT_Y, 20, C_FG, true);
    cz_gfx_circle(COL_CX, SHUT_Y, 17, C_BG, true);
    cz_gfx_circle(COL_CX, SHUT_Y, 14, st.saving ? C_REC : C_FG, true);
    /* last photo and the count */
    if (st.thumb_ok)
        cz_gfx_blit(TH_X, TH_Y, TH_W, TH_H, st.thumb);
    else
        cz_gfx_fill_rect(TH_X, TH_Y, TH_W, TH_H, CZ_RGB(24, 24, 24));
    cz_gfx_rect(TH_X - 1, TH_Y - 1, TH_W + 2, TH_H + 2, C_FAINT);
    snprintf(s, sizeof(s), "%d", st.nphotos);
    cz_gfx_text(TH_X + TH_W + 8, TH_Y + 1, s, &cz_font_8x16, C_FG, C_BG);
    cz_gfx_text(TH_X + TH_W + 8, TH_Y + 19, st.nphotos == 1 ? "PHOTO" : "PHOTOS", &cz_font_5x7, C_FAINT, C_BG);
    if (st.last[0])
        ak_text_fit(COL_X + 7, TH_Y + TH_H + 5, st.last, COL_W - 12, &cz_font_6x8, C_DIM, C_BG);
}

static void build_maps(u16 fw, u16 fh)
{
    for (int x = 0; x < VF_W; x++)
        st.xmap[x] = (u16)(((u32)x * fw + fw / (2 * VF_W)) / VF_W);
    for (int y = 0; y < VF_H; y++)
        st.ymap[y] = (u16)(((u32)y * fh + fh / (2 * VF_H)) / VF_H);
}

static void draw_frame(const char *status)
{
    const cz_camera_frame_t *f = &st.f;
    if (f->data) {
        for (int y = 0; y < VF_H; y++) {
            const u16 *src = (const u16 *)((const u8 *)f->data + (size_t)st.ymap[y] * f->stride);
            u16 *dst = st.buf + y * VF_W;
            for (int x = 0; x < VF_W; x++)
                dst[x] = src[st.xmap[x]];
        }
        cz_gfx_blit(VF_X, VF_Y, VF_W, VF_H, st.buf);
    } else {
        cz_gfx_fill_rect(VF_X, VF_Y, VF_W, VF_H, C_BG);
    }
    draw_vf_overlay(status);
    draw_column();
    cz_gfx_present();
}

/* ---- camera control --------------------------------------------------------------- */
static void cam_stop(void)
{
    if (st.open)
        cz_camera_close();
    st.open = false;
}

static void cam_start(void)
{
    if (st.open)
        return;
    cz_camera_config_t cfg = { .width = 320, .height = 240, .format = CZ_CAM_RGB565, .fps = 15 };
    if (st.raw_w < 640) {                  /* any sensor: a quarter of the raw size */
        cfg.width = st.raw_w / 2;
        cfg.height = st.raw_h / 2;
    }
    st.err = cz_camera_open(&cfg);
    st.open = st.err == 0;
    build_maps(cfg.width, cfg.height);
    if (!st.open) {
        snprintf(st.errmsg, sizeof(st.errmsg), "The camera did not start (%s).", strerror(st.err));
        draw_message("Camera error", st.errmsg, NULL);
        return;
    }
    st.f.data = NULL;                      /* dark viewfinder until the first frame */
    draw_frame("Starting");
}

static void full_redraw(void)
{
    cz_gfx_clear(C_BG);
    st.panel_key[0] = 0;
    draw_keys("Enter shoot  Tab size  G grid  V photos  Esc back");
    draw_frame(st.open ? NULL : "Starting");
}

/* ---- shooting ----------------------------------------------------------------------- */
/* The thumbnail of a photo just taken, from its frame. */
static void thumb_from(const cz_camera_frame_t *pf)
{
    for (int y = 0; y < TH_H; y++) {
        const u16 *src = (const u16 *)((const u8 *)pf->data + (size_t)(y * pf->height / TH_H) * pf->stride);
        for (int x = 0; x < TH_W; x++)
            st.thumb[y * TH_W + x] = src[x * pf->width / TH_W];
    }
    st.thumb_ok = true;
    st.thumb_gen++;
}

static void shoot(void)
{
    if (!st.open)
        return;
    u16 w, h;
    photo_size(st.size_idx, &w, &h);
    st.saving = true;
    draw_column();
    cz_gfx_fill_rect_alpha(VF_X, VF_Y, VF_W, VF_H, CZ_WHITE, 150);   /* shutter flash */
    pill(VF_X + 4, VF_Y + 4, "Saving", &cz_font_6x8, C_HI);
    cz_gfx_present();
    cz_camera_frame_t pf;
    char path[64];
    int r = cz_camera_capture(w, h, CZ_CAM_RGB565, &pf, 2000);
    if (r == 0)
        r = cz_camera_photo_path(path, sizeof(path));
    if (r == 0)
        r = cz_camera_save_bmp(path, &pf);
    if (r == 0) {
        CZ_LOGI("camera", "photo %s (%ux%u)", path, pf.width, pf.height);
        thumb_from(&pf);
        snprintf(st.last, sizeof(st.last), "%s", ak_basename(path));   /* scan_photos keeps the thumbnail */
        scan_photos();
        snprintf(path, sizeof(path), "Saved %s", ak_basename(st.last));
        note(path, C_HI, 2000);
    } else {
        CZ_LOGW("camera", "photo not saved: %d", r);
        snprintf(path, sizeof(path), "Not saved: %s", r == -CZ_ENOSPC ? "card full" : strerror(r));
        note(path, C_REC, 4000);
    }
    st.saving = false;
    st.panel_key[0] = 0;
}

/* ---- playback ------------------------------------------------------------------------ */
static void viewer_draw(int idx)
{
    char path[96], line[48];
    snprintf(path, sizeof(path), "%s/%s", DCIM, st.names[idx]);
    pill(4, 4, "Loading", &cz_font_6x8, C_HI);
    cz_gfx_present();
    u16 w = 0, h = 0;
    int r = load_bmp(path, st.buf, PB_W, PB_H, &w, &h);
    if (r < 0)
        for (int i = 0; i < PB_W * PB_H; i++)
            st.buf[i] = CZ_BLACK;
    cz_gfx_blit(0, 0, PB_W, PB_H, st.buf);
    /* name and position on top, size below, as a camera's playback shows them */
    cz_gfx_fill_rect_alpha(0, 0, PB_W, 18, CZ_BLACK, 150);
    cz_gfx_text(6, 1, st.names[idx], &cz_font_8x16, C_FG, C_FG);
    snprintf(line, sizeof(line), "%d / %d", idx + 1, st.nphotos);
    cz_gfx_text_right(PB_W - 6, 1, line, &cz_font_8x16, C_FG, C_FG);
    cz_gfx_fill_rect_alpha(0, PB_H - 16, PB_W, 16, CZ_BLACK, 150);
    if (r < 0) {
        snprintf(line, sizeof(line), "Cannot show: %s", strerror(r));
        cz_gfx_text(6, PB_H - 12, line, &cz_font_6x8, C_REC, C_REC);
    } else {
        snprintf(line, sizeof(line), "%ux%u", w, h);
        cz_gfx_text(6, PB_H - 12, line, &cz_font_6x8, C_DIM, C_DIM);
    }
    cz_stat_t sst;
    if (cz_stat(path, &sst) == 0) {
        ak_fmt_size(line, sizeof(line), sst.size);
        cz_gfx_text_right(PB_W - 6, PB_H - 12, line, &cz_font_6x8, C_DIM, C_DIM);
    }
    draw_keys("Left/Right photo  D delete  Esc camera");
    cz_gfx_present();
}

/* The photos found by scan_photos() (at least one).  Returns true when the
 * app must quit. */
static bool viewer(void)
{
    cam_stop();
    int idx = st.nphotos - 1;
    cz_gfx_clear(C_BG);
    viewer_draw(idx);
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            return true;
        if (type == CZ_UI_EV_REDRAW) {
            viewer_draw(idx);
            continue;
        }
        if (!ak_key_down(&ev) || cz_key_is_modifier(ev.key.code))
            continue;
        const cz_key_event_t *k = &ev.key;
        bool browse = k->code == CZ_KEY_LEFT || k->code == CZ_KEY_UP || k->code == CZ_KEY_PAGEUP ||
                      k->code == CZ_KEY_RIGHT || k->code == CZ_KEY_DOWN || k->code == CZ_KEY_PAGEDOWN ||
                      ak_key_is_enter(k);
        if (k->action == CZ_KEY_REPEAT && !browse)
            continue;                       /* a held V or Esc leaves once */
        if (ak_key_is_back(k) || k->ch == 'v' || k->ch == 'V')
            return false;
        int n = idx;
        if (k->code == CZ_KEY_LEFT || k->code == CZ_KEY_UP || k->code == CZ_KEY_PAGEUP)
            n = idx > 0 ? idx - 1 : st.nphotos - 1;
        else if (k->code == CZ_KEY_RIGHT || k->code == CZ_KEY_DOWN || k->code == CZ_KEY_PAGEDOWN ||
                 ak_key_is_enter(k))
            n = idx + 1 < st.nphotos ? idx + 1 : 0;
        else if (k->code == CZ_KEY_DELETE || k->ch == 'd' || k->ch == 'D') {
            char path[96], q[64];
            snprintf(path, sizeof(path), "%s/%s", DCIM, st.names[idx]);
            snprintf(q, sizeof(q), "Delete %s?", st.names[idx]);
            if (ak_confirm("Delete photo", q)) {
                int r = cz_unlink(path);
                if (r < 0) {
                    snprintf(q, sizeof(q), "Not deleted: %s", strerror(r));
                    ak_toast(q);
                }
                scan_photos();
                if (!st.nphotos)
                    return false;
                n = idx < st.nphotos ? idx : st.nphotos - 1;
                cz_gfx_clear(C_BG);
                viewer_draw(n);
                idx = n;
            }
            continue;
        }
        if (n != idx) {
            idx = n;
            viewer_draw(idx);
        }
    }
}

/* ---- main ------------------------------------------------------------------------------ */
static void camera_main(void *arg)
{
    (void)arg;
    memset(&st.f, 0, sizeof(st.f));
    st.open = false;
    if (!cam_available()) {
        draw_message("No camera", "This device has no camera", "(the Cardputer Zero Lite has none).");
        for (;;) {
            cz_ui_event_t ev;
            int type = cz_ui_get_event(&ev, -1);
            if (type == CZ_UI_EV_QUIT || (ak_key_down(&ev) && ak_key_is_back(&ev.key)))
                return;
            if (type == CZ_UI_EV_REDRAW)
                draw_message("No camera", "This device has no camera", "(the Cardputer Zero Lite has none).");
        }
    }
    cz_camera_info_t ci;
    cz_camera_info(&ci);
    st.raw_w = ci.raw_w;
    st.raw_h = ci.raw_h;
    st.size_idx = CZ_CLAMP(cz_setting_get_int("camera.photo_size", 0), 0, 2);
    scan_photos();
    full_redraw();
    cam_start();
    for (;;) {
        if (st.open) {
            if (cz_pm_state() == CZ_PM_SLEEP) {
                cam_stop();                 /* display off: REDRAW on wake restarts it */
            } else {
                int r = cz_camera_frame(&st.f, 500);
                if (r == 0)
                    draw_frame(NULL);
                else if (r == -CZ_ETIMEDOUT) {
                    draw_frame("No signal");
                } else {
                    cam_stop();
                    st.err = r;
                    snprintf(st.errmsg, sizeof(st.errmsg), "No frames from the camera (%s).", strerror(r));
                    draw_message("Camera error", st.errmsg, NULL);
                }
            }
        }
        cz_ui_event_t ev;
        int wait = st.open ? 0 : -1;
        int type;
        while ((type = cz_ui_get_event(&ev, wait)) != CZ_UI_EV_NONE) {
            wait = 0;
            if (type == CZ_UI_EV_QUIT) {
                cam_stop();
                return;
            }
            if (type == CZ_UI_EV_REDRAW) {
                if (st.err && !st.open) {
                    draw_message("Camera error", st.errmsg, NULL);
                    continue;
                }
                full_redraw();
                if (!st.open)
                    cam_start();
                continue;
            }
            if (!ak_key_down(&ev) || cz_key_is_modifier(ev.key.code))
                continue;
            const cz_key_event_t *k = &ev.key;
            if (k->action == CZ_KEY_REPEAT)
                continue;                   /* one action per press: a held V must not toggle the viewer */
            if (ak_key_is_back(k)) {
                cam_stop();
                cz_ui_home();
                return;
            }
            if (st.err && !st.open)
                continue;                   /* error screen: only Esc */
            if (k->code == CZ_KEY_ENTER || k->code == CZ_KEY_SPACE) {
                shoot();
            } else if (k->code == CZ_KEY_TAB) {
                st.size_idx = (st.size_idx + 1) % 3;
                cz_setting_set_int("camera.photo_size", st.size_idx);
                draw_column();
                cz_gfx_present();
            } else if (k->ch == 'g' || k->ch == 'G') {
                st.grid = !st.grid;
            } else if (k->ch == 'v' || k->ch == 'V') {
                scan_photos();
                if (!st.nphotos) {
                    note("No photos yet", C_FG, 2000);   /* the viewfinder keeps running */
                } else if (viewer()) {
                    cam_stop();
                    return;
                } else {
                    st.f.data = NULL;
                    full_redraw();
                    cam_start();
                }
            }
        }
    }
}

CZ_APP(camera, .title = "Camera", .glyph = 'C', .color = CZ_RGB(60, 70, 90), .main = camera_main, .order = 35,
       .flags = CZ_APP_F_FULLSCREEN, .available = cam_available);
