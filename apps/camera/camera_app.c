/* Camera app: live viewfinder, photos to /sd/DCIM (24-bit BMP), photo viewer.
 *
 * The launcher hides it when there is no camera (Cardputer Zero Lite); opened
 * anyway (`app camera`) it says so.  The viewfinder loop is paced by the
 * camera's frames (no timer).  The sensor runs only while the viewfinder is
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

#define VF_W   196                     /* 4:3 viewfinder, 196 x 147 */
#define VF_H   147
#define VF_X   0
#define VF_Y   CZ_UI_APP_Y
#define PX     (VF_W + 6)              /* info panel */
#define PW     (CZ_LCD_WIDTH - PX - 4)
#define MAX_PHOTOS 512
#define DCIM   "/sd/DCIM"

static struct {
    bool open;
    int  err;                  /* last open / frame error, 0 none */
    u16  raw_w, raw_h;
    int  size_idx;             /* photo size: raw >> size_idx */
    bool grid;
    int  nphotos;
    char last[32];             /* newest photo name */
    char panel_key[96];        /* what the panel shows (redraw on change) */
    cz_camera_frame_t f;
    u16  xmap[VF_W], ymap[VF_H];
    u16  vf[VF_W * VF_H];
    char names[MAX_PHOTOS][16];
} st;

static const cz_theme_t *T(void) { return cz_theme(); }

static bool cam_available(void)
{
    return AK_HAVE(cz_camera_present) && cz_camera_present();
}

static void photo_size(int idx, u16 *w, u16 *h)
{
    *w = (u16)(st.raw_w >> idx);
    *h = (u16)(st.raw_h >> idx);
}

/* ---- photo list ----------------------------------------------------------------- */
static int name_cmp(const void *a, const void *b)
{
    return ak_natcmp((const char *)a, (const char *)b);
}

static void scan_photos(void)
{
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
}

/* ---- drawing -------------------------------------------------------------------- */
static void draw_footer(bool viewer)
{
    ak_draw_footer(viewer ? "Left/Right photo  D delete  Esc camera"
                          : "Enter shoot  Tab size  G grid  V photos  Esc back");
}

static void clear_panel(void)
{
    cz_gfx_fill_rect(VF_W, VF_Y, CZ_LCD_WIDTH - VF_W, AK_FOOTER_Y - VF_Y, T()->bg);
    st.panel_key[0] = 0;
}

static void draw_message(const char *title, const char *line1, const char *line2)
{
    const cz_theme_t *t = T();
    cz_gfx_fill_rect(0, VF_Y, CZ_LCD_WIDTH, AK_FOOTER_Y - VF_Y, t->bg);
    cz_gfx_text_center(VF_Y + 40, title, &cz_font_8x16, t->fg, t->bg);
    if (line1)
        cz_gfx_text_center(VF_Y + 66, line1, &cz_font_6x8, t->dim, t->bg);
    if (line2)
        cz_gfx_text_center(VF_Y + 80, line2, &cz_font_6x8, t->dim, t->bg);
    ak_draw_footer("Esc back");
    cz_gfx_present();
}

/* Exposure as a shutter speed: "1/154 s", "1/8 s", "0.5 s". */
static void fmt_shutter(char *out, size_t n, u32 us)
{
    if (!us)
        snprintf(out, n, "-");
    else if (us < 250000)
        snprintf(out, n, "1/%u s", (unsigned)((1000000u + us / 2) / us));
    else
        snprintf(out, n, "%u.%u s", (unsigned)(us / 1000000u), (unsigned)(us % 1000000u / 100000u));
}

static void draw_panel(const char *status)
{
    const cz_theme_t *t = T();
    cz_camera_info_t ci;
    cz_camera_info(&ci);
    char fps[16], shut[16], iso[16], size[16], count[24];
    if (status)
        snprintf(fps, sizeof(fps), "%s", status);
    else
        snprintf(fps, sizeof(fps), "%u.%u fps", ci.fps_x10 / 10, ci.fps_x10 % 10);
    fmt_shutter(shut, sizeof(shut), ci.exposure_us);
    snprintf(iso, sizeof(iso), "ISO %u", (unsigned)((ci.gain_x256 * 100u + 128u) / 256u));
    u16 w, h;
    photo_size(st.size_idx, &w, &h);
    snprintf(size, sizeof(size), "%ux%u", w, h);
    snprintf(count, sizeof(count), "%d photo%s", st.nphotos, st.nphotos == 1 ? "" : "s");
    char key[sizeof(st.panel_key)];
    snprintf(key, sizeof(key), "%s|%s|%s|%s|%s|%s", fps, shut, iso, size, count, st.last);
    if (!strcmp(key, st.panel_key))
        return;
    memcpy(st.panel_key, key, sizeof(key));
    cz_gfx_fill_rect(VF_W, VF_Y, CZ_LCD_WIDTH - VF_W, AK_FOOTER_Y - VF_Y, t->bg);
    int y = VF_Y + 4;
    cz_gfx_text(PX, y, fps, &cz_font_8x16, status ? t->accent : t->fg, t->bg);
    y += 18;
    cz_gfx_text(PX, y, shut, &cz_font_8x16, t->fg, t->bg);
    y += 18;
    cz_gfx_text(PX, y, iso, &cz_font_6x8, t->dim, t->bg);
    y += 16;
    cz_gfx_hline(PX, y, PW, ak_blend(t->dim, t->bg, 70));
    y += 6;
    cz_gfx_text(PX, y, "Photo size", &cz_font_6x8, t->dim, t->bg);
    y += 10;
    cz_gfx_text(PX, y, size, &cz_font_8x16, t->fg, t->bg);
    y += 22;
    cz_gfx_text(PX, y, count, &cz_font_6x8, t->dim, t->bg);
    y += 10;
    if (st.last[0])
        ak_text_fit(PX, y, st.last, PW, &cz_font_6x8, t->dim, t->bg);
}

static void build_maps(u16 fw, u16 fh)
{
    for (int x = 0; x < VF_W; x++)
        st.xmap[x] = (u16)(((u32)x * fw + fw / (2 * VF_W)) / VF_W);
    for (int y = 0; y < VF_H; y++)
        st.ymap[y] = (u16)(((u32)y * fh + fh / (2 * VF_H)) / VF_H);
}

static void draw_frame(void)
{
    const cz_camera_frame_t *f = &st.f;
    for (int y = 0; y < VF_H; y++) {
        const u16 *src = (const u16 *)((const u8 *)f->data + (size_t)st.ymap[y] * f->stride);
        u16 *dst = st.vf + y * VF_W;
        for (int x = 0; x < VF_W; x++)
            dst[x] = src[st.xmap[x]];
    }
    cz_gfx_blit(VF_X, VF_Y, VF_W, VF_H, st.vf);
    if (st.grid) {                          /* rule of thirds */
        cz_color_t c = CZ_RGB(200, 200, 200);
        for (int i = 1; i < 3; i++) {
            cz_gfx_vline(VF_X + VF_W * i / 3, VF_Y, VF_H, c);
            cz_gfx_hline(VF_X, VF_Y + VF_H * i / 3, VF_W, c);
        }
    }
    draw_panel(NULL);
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
    if (st.open) {
        /* starting: dark viewfinder until the first frame */
        cz_gfx_fill_rect(VF_X, VF_Y, VF_W, VF_H, CZ_BLACK);
        draw_panel("Starting");
    } else {
        char l[48];
        snprintf(l, sizeof(l), "The camera did not start (%s).", strerror(st.err));
        draw_message("Camera error", l, "Esc: back");
        return;
    }
    cz_gfx_present();
}

static void full_redraw(void)
{
    cz_gfx_clear(T()->bg);
    clear_panel();
    draw_footer(false);
    if (st.open && st.f.data)
        draw_frame();
    else
        cz_gfx_present();
}

/* ---- shooting ----------------------------------------------------------------------- */
static void shoot(void)
{
    if (!st.open)
        return;
    u16 w, h;
    photo_size(st.size_idx, &w, &h);
    draw_panel("Saving");
    cz_gfx_fill_rect_alpha(VF_X, VF_Y, VF_W, VF_H, CZ_WHITE, 150);   /* shutter flash */
    cz_gfx_present();
    cz_camera_frame_t pf;
    char path[64], msg[80];
    int r = cz_camera_capture(w, h, CZ_CAM_RGB565, &pf, 2000);
    if (r == 0)
        r = cz_camera_photo_path(path, sizeof(path));
    if (r == 0)
        r = cz_camera_save_bmp(path, &pf);
    if (r == 0) {
        CZ_LOGI("camera", "photo %s (%ux%u)", path, pf.width, pf.height);
        scan_photos();
        snprintf(msg, sizeof(msg), "Saved %s", ak_basename(path));
    } else if (r == -CZ_ENOSPC) {
        snprintf(msg, sizeof(msg), "Card full");
    } else {
        snprintf(msg, sizeof(msg), "Photo not saved: %s", strerror(r));
    }
    if (r)
        CZ_LOGW("camera", "photo not saved: %d", r);
    ak_toast(msg);
    st.panel_key[0] = 0;
}

/* ---- photo viewer ------------------------------------------------------------------- */
static u32 rd32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* Decode a 24-bit (or 16-bit 565 bit-field, as `screenshot` writes) BMP,
 * scaled to fit the viewfinder box, into st.vf.  0 or -CZ_E*. */
static int load_bmp(const char *path, u16 *iw, u16 *ih)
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
    /* fit into VF_W x VF_H, centred, black around */
    int dw = VF_W, dh = (int)((i64)h * VF_W / w);
    if (dh > VF_H) {
        dh = VF_H;
        dw = (int)((i64)w * VF_H / h);
    }
    if (dw < 1)
        dw = 1;
    if (dh < 1)
        dh = 1;
    int ox = (VF_W - dw) / 2, oy = (VF_H - dh) / 2;
    for (int i = 0; i < VF_W * VF_H; i++)
        st.vf[i] = CZ_BLACK;
    for (int y = 0; y < dh; y++) {
        i32 sy = (i32)((i64)y * h / dh);
        i32 fy = topdown ? sy : h - 1 - sy;
        if (cz_seek(fp, (i64)off + (i64)fy * rowbytes, CZ_SEEK_SET) < 0 || cz_read(fp, row, rowbytes) != (ssize_t)rowbytes) {
            r = -CZ_EIO;
            goto out;
        }
        u16 *dst = st.vf + (oy + y) * VF_W + ox;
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

static void viewer_draw(int idx)
{
    const cz_theme_t *t = T();
    char path[96], line[48];
    snprintf(path, sizeof(path), "%s/%s", DCIM, st.names[idx]);
    clear_panel();
    cz_gfx_text(PX, VF_Y + 4, "Loading", &cz_font_8x16, t->accent, t->bg);
    cz_gfx_present();
    u16 w = 0, h = 0;
    int r = load_bmp(path, &w, &h);
    if (r < 0) {
        for (int i = 0; i < VF_W * VF_H; i++)
            st.vf[i] = CZ_BLACK;
    }
    cz_gfx_blit(VF_X, VF_Y, VF_W, VF_H, st.vf);
    clear_panel();
    int y = VF_Y + 4;
    ak_text_fit(PX, y, st.names[idx], PW, &cz_font_8x16, t->fg, t->bg);
    y += 20;
    if (r < 0) {
        snprintf(line, sizeof(line), "Cannot show: %s", strerror(r));
        cz_gfx_text_box(&(cz_rect_t){ PX, y, PX + PW, y + 40 }, line, &cz_font_6x8, t->warn, t->bg, 0, 10, true);
    } else {
        snprintf(line, sizeof(line), "%ux%u", w, h);
        cz_gfx_text(PX, y, line, &cz_font_6x8, t->dim, t->bg);
    }
    y += 12;
    cz_stat_t sst;
    if (cz_stat(path, &sst) == 0) {
        ak_fmt_size(line, sizeof(line), sst.size);
        cz_gfx_text(PX, y, line, &cz_font_6x8, t->dim, t->bg);
    }
    y += 22;
    snprintf(line, sizeof(line), "%d / %d", idx + 1, st.nphotos);
    cz_gfx_text(PX, y, line, &cz_font_8x16, t->fg, t->bg);
    draw_footer(true);
    cz_gfx_present();
}

/* Returns true when the app must quit. */
static bool viewer(void)
{
    cam_stop();
    scan_photos();
    if (!st.nphotos) {
        ak_toast("No photos yet");
        return false;
    }
    int idx = st.nphotos - 1;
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
                    draw_frame();
                else if (r == -CZ_ETIMEDOUT) {
                    draw_panel("No signal");
                    cz_gfx_present();
                } else {
                    cam_stop();
                    st.err = r;
                    char l[48];
                    snprintf(l, sizeof(l), "No frames from the camera (%s).", strerror(r));
                    draw_message("Camera error", l, NULL);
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
                full_redraw();
                if (!st.open && !st.err)
                    cam_start();
                continue;
            }
            if (!ak_key_down(&ev) || cz_key_is_modifier(ev.key.code))
                continue;
            const cz_key_event_t *k = &ev.key;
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
                st.panel_key[0] = 0;
                draw_panel(NULL);
                cz_gfx_present();
            } else if (k->ch == 'g' || k->ch == 'G') {
                st.grid = !st.grid;
            } else if (k->ch == 'v' || k->ch == 'V') {
                if (viewer()) {
                    cam_stop();
                    return;
                }
                st.f.data = NULL;
                full_redraw();
                cam_start();
            }
        }
    }
}

CZ_APP(camera, .title = "Camera", .glyph = 'C', .color = CZ_RGB(60, 70, 90), .main = camera_main, .order = 35,
       .available = cam_available);
