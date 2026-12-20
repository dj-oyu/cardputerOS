/* Camera core: backend registry, open / frame / capture, the auto exposure
 * and white balance loops, BMP writer and the `camera` shell command.
 * Backends: imx219.c + unicam.c (hardware), pv_camera.c (emulator).  No
 * backend = no camera (Cardputer Zero Lite, plain QEMU, "lite" emulation). */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <cz/tty.h>
#include <cz/services.h>
#include <cz/power_pm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cam_priv.h"

static const cam_backend_t *be;
static cz_mutex_t lock = CZ_MUTEX_INIT(lock);

static struct {
    bool open;
    bool suspended;                  /* open, sensor stopped: display asleep */
    cz_camera_config_t cfg;
    bool hflip, vflip;               /* effective (settings ^ cfg)      */
    u8  *out;
    u32  out_stride;
    u8  *cap;
    size_t cap_size;
    u32  last_seq;
    isp_params_t isp;                /* white balance survives a close  */
    isp_ae_t ae;                     /* so does the exposure            */
    bool ae_valid;
    bool wb_fixed;                   /* camera.wb set: no auto white balance */
    u32  frames, ae_skip;
    u32  seq0;
    u64  t0;
    u32  fps_x10;
    int  last_error;
} cs;

/* Weak: works without services/power (no suspend on sleep then). */
extern __typeof__(cz_pm_add_listener) cz_pm_add_listener __attribute__((weak));

/* Display asleep: nobody looks at a viewfinder, stop the sensor.  The next
 * cz_camera_frame() / capture starts it again (a shell `camera snap` over
 * USB works with the screen off). */
static void pm_listener(int old_state, int new_state)
{
    (void)old_state;
    if (new_state != CZ_PM_SLEEP)
        return;
    cz_mutex_lock(&lock);
    if (cs.open && !cs.suspended) {
        be->stop();
        cs.suspended = true;
        CZ_LOGI(CAM_TAG, "display off: sensor stopped");
    }
    cz_mutex_unlock(&lock);
}

void cam_register_backend(const cam_backend_t *b)
{
    if (!be && cz_pm_add_listener)
        cz_pm_add_listener(pm_listener);
    be = b;
}

static int resume_locked(void)
{
    int r = be->start(cs.cfg.fps);
    if (r < 0) {
        cs.last_error = r;
        return r;
    }
    u32 e, g;
    be->set_exposure(cs.ae.exposure_us, cs.ae.gain_x256, &e, &g);
    cs.suspended = false;
    cs.last_seq = 0;
    cs.t0 = 0;
    cs.ae_skip = 2;
    return 0;
}

bool cz_camera_present(void)
{
    return be != NULL;
}

void cz_camera_info(cz_camera_info_t *o)
{
    memset(o, 0, sizeof(*o));
    if (be) {
        o->present = true;
        o->sensor = be->name;
        o->raw_w = be->raw_w;
        o->raw_h = be->raw_h;
    }
    o->streaming = cs.open;
    o->width = cs.cfg.width;
    o->height = cs.cfg.height;
    o->format = cs.cfg.format;
    o->fps = cs.cfg.fps;
    o->frames = cs.frames;
    if (cs.open && be && be->stats)
        be->stats(&o->sensor_frames, &o->errors);
    o->fps_x10 = cs.open ? cs.fps_x10 : 0;
    o->exposure_us = cs.ae.exposure_us;
    o->gain_x256 = (u16)cs.ae.gain_x256;
    o->wb_r_x256 = cs.isp.r_gain;
    o->wb_b_x256 = cs.isp.b_gain;
    o->wb_fixed = cs.wb_fixed;
    o->last_error = cs.last_error;
}

static size_t out_bytes(u16 w, u16 h, u8 fmt)
{
    return (size_t)w * h * (fmt == CZ_CAM_GRAY8 ? 1 : 2);
}

int cz_camera_open(const cz_camera_config_t *cfg)
{
    if (!be)
        return -CZ_ENODEV;
    cz_camera_config_t c = { .width = 320, .height = 240, .format = CZ_CAM_RGB565, .fps = 15 };
    if (cfg) {
        c = *cfg;
        if (!c.width || !c.height) {
            c.width = 320;
            c.height = 240;
        }
        if (!c.fps)
            c.fps = 15;
    }
    if (c.fps > 30)
        c.fps = 30;
    if (c.format != CZ_CAM_RGB565 && c.format != CZ_CAM_GRAY8)
        return -CZ_EINVAL;
    if (isp_factor(be->raw_w, be->raw_h, c.width, c.height) < 0)
        return -CZ_EINVAL;
    cz_mutex_lock(&lock);
    if (cs.open) {
        cz_mutex_unlock(&lock);
        return -CZ_EBUSY;
    }
    int r = 0;
    cs.out_stride = c.width * (c.format == CZ_CAM_GRAY8 ? 1u : 2u);
    cs.out = cz_memalign(64, out_bytes(c.width, c.height, c.format));
    if (!cs.out) {
        r = -CZ_ENOMEM;
        goto fail;
    }
    cs.cfg = c;
    cs.hflip = (cz_setting_get_int("camera.hflip", 0) != 0) ^ c.hflip;
    cs.vflip = (cz_setting_get_int("camera.vflip", 0) != 0) ^ c.vflip;
    if (!cs.ae_valid) {
        cs.isp.r_gain = be->wb_r_x256 ? be->wb_r_x256 : 256;
        cs.isp.b_gain = be->wb_b_x256 ? be->wb_b_x256 : 256;
        cs.ae.exposure_us = 10000;
        cs.ae.gain_x256 = 256;
        cs.ae_valid = true;
    }
    /* camera.wb = "R,B": fixed white balance gains (green = 1) */
    float wr, wb;
    const char *wbs = cz_setting_get("camera.wb", "");
    cs.wb_fixed = wbs && sscanf(wbs, "%f,%f", &wr, &wb) == 2 && wr >= 0.5f && wr <= 4.0f && wb >= 0.5f &&
                  wb <= 4.0f;
    if (cs.wb_fixed) {
        cs.isp.r_gain = (u16)(wr * 256.0f + 0.5f);
        cs.isp.b_gain = (u16)(wb * 256.0f + 0.5f);
    } else if (wbs && *wbs) {
        CZ_LOGW(CAM_TAG, "camera.wb=%s: want two gains 0.5..4, as in 1.8,1.4: ignored", wbs);
    }
    cs.isp.black = be->black;
    cs.ae.target = (u8)CZ_CLAMP(cz_setting_get_int("camera.ae_target", 46), 8, 160);
    cs.ae.gain_max_x256 = be->gain_max_x256;
    cs.ae.exp_min_us = 50;
    if ((r = be->start(c.fps)) < 0)
        goto fail;
    cs.ae.exp_max_us = be->frame_time_us ? be->frame_time_us() : 1000000u / c.fps;
    if (cs.ae.exposure_us > cs.ae.exp_max_us)
        cs.ae.exposure_us = cs.ae.exp_max_us;
    u32 e, g;
    be->set_exposure(cs.ae.exposure_us, cs.ae.gain_x256, &e, &g);
    cs.ae.exposure_us = e;
    cs.ae.gain_x256 = g;
    cs.open = true;
    cs.frames = 0;
    cs.last_seq = 0;
    cs.ae_skip = 0;
    cs.seq0 = 0;
    cs.t0 = 0;
    cs.fps_x10 = 0;
    cs.last_error = 0;
    cz_mutex_unlock(&lock);
    CZ_LOGI(CAM_TAG, "%s: %ux%u %s at %u fps", be->name, c.width, c.height,
            c.format == CZ_CAM_GRAY8 ? "grey" : "rgb565", c.fps);
    return 0;
fail:
    cz_free(cs.out);
    cs.out = NULL;
    cs.last_error = r;
    cz_mutex_unlock(&lock);
    CZ_LOGW(CAM_TAG, "open failed (%d)", r);
    return r;
}

/* Convert the next raw frame into buf; runs the control loops. */
static int next_frame(u8 *buf, u16 w, u16 h, u8 fmt, cz_camera_frame_t *out, int timeout_ms)
{
    cam_raw_t raw;
    int r = be->get(&raw, cs.last_seq, timeout_ms);
    if (r < 0) {
        cs.last_error = r;
        return r;
    }
    cs.last_seq = raw.seq;
    isp_params_t p = cs.isp;
    p.hflip = cs.hflip;
    p.vflip = cs.vflip;
    isp_stats_t st;
    u32 stride = (u32)w * (fmt == CZ_CAM_GRAY8 ? 1u : 2u);
    r = isp_convert(raw.data, be->raw_w, be->raw_h, raw.stride, be->bayer, buf, w, h, stride, fmt, &p, &st);
    be->put(&raw);
    if (r < 0)
        return r;
    cs.frames++;
    /* measured frame rate over ~1 s windows */
    if (!cs.t0) {
        cs.t0 = raw.time_us;
        cs.seq0 = raw.seq;
    } else if (raw.time_us - cs.t0 >= 1000000) {
        cs.fps_x10 = (u32)((u64)(raw.seq - cs.seq0) * 10000000ull / (raw.time_us - cs.t0));
        cs.t0 = raw.time_us;
        cs.seq0 = raw.seq;
    }
    if (!cs.wb_fixed && cz_setting_get_int("camera.awb", 1))
        isp_awb_update(&cs.isp, &st);
    /* the sensor applies new settings a frame or two later: let it settle */
    if (cs.ae_skip)
        cs.ae_skip--;
    else if (cz_setting_get_int("camera.ae", 1) && isp_ae_update(&cs.ae, &st)) {
        u32 e, g;
        be->set_exposure(cs.ae.exposure_us, cs.ae.gain_x256, &e, &g);
        cs.ae.exposure_us = e;
        cs.ae.gain_x256 = g;
        cs.ae_skip = 2;
    }
    memset(out, 0, sizeof(*out));
    out->data = buf;
    out->width = w;
    out->height = h;
    out->stride = stride;
    out->format = fmt;
    out->luma = isp_mean_luma(&st);
    out->gain_x256 = (u16)(raw.gain_x256 ? raw.gain_x256 : cs.ae.gain_x256);
    out->exposure_us = raw.exposure_us ? raw.exposure_us : cs.ae.exposure_us;
    out->seq = raw.seq;
    out->time_us = raw.time_us;
    return 0;
}

int cz_camera_frame(cz_camera_frame_t *out, int timeout_ms)
{
    if (!be)
        return -CZ_ENODEV;
    if (!out)
        return -CZ_EINVAL;
    cz_mutex_lock(&lock);
    int r = -CZ_EINVAL;
    if (cs.open && (!cs.suspended || (r = resume_locked()) == 0))
        r = next_frame(cs.out, cs.cfg.width, cs.cfg.height, cs.cfg.format, out, timeout_ms);
    cz_mutex_unlock(&lock);
    return r;
}

int cz_camera_capture(u16 w, u16 h, u8 fmt, cz_camera_frame_t *out, int timeout_ms)
{
    if (!be)
        return -CZ_ENODEV;
    if (!out || (fmt != CZ_CAM_RGB565 && fmt != CZ_CAM_GRAY8) || isp_factor(be->raw_w, be->raw_h, w, h) < 0)
        return -CZ_EINVAL;
    cz_mutex_lock(&lock);
    int r = -CZ_EINVAL;
    if (cs.open && (!cs.suspended || (r = resume_locked()) == 0)) {
        size_t need = out_bytes(w, h, fmt);
        if (cs.cap_size < need) {
            cz_free(cs.cap);
            cs.cap = cz_memalign(64, need);
            cs.cap_size = cs.cap ? need : 0;
        }
        r = cs.cap ? next_frame(cs.cap, w, h, fmt, out, timeout_ms) : -CZ_ENOMEM;
    }
    cz_mutex_unlock(&lock);
    return r;
}

void cz_camera_close(void)
{
    if (!be)
        return;
    cz_mutex_lock(&lock);
    if (cs.open) {
        if (!cs.suspended)
            be->stop();
        cs.open = false;
        cs.suspended = false;
        cz_free(cs.out);
        cs.out = NULL;
        cz_free(cs.cap);
        cs.cap = NULL;
        cs.cap_size = 0;
        CZ_LOGI(CAM_TAG, "closed after %u frames", (unsigned)cs.frames);
    }
    cz_mutex_unlock(&lock);
}

/* ---- BMP --------------------------------------------------------------------- */
static void le32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void le16w(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

int cz_camera_save_bmp(const char *path, const cz_camera_frame_t *f)
{
    if (!path || !f || !f->data || !f->width || !f->height)
        return -CZ_EINVAL;
    u32 row = ((u32)f->width * 3 + 3) & ~3u;
    u32 img = row * f->height;
    u8 h[54] = { 'B', 'M' };
    le32(h + 2, 54 + img);
    le32(h + 10, 54);
    le32(h + 14, 40);
    le32(h + 18, f->width);
    le32(h + 22, f->height);                 /* positive: bottom-up */
    le16w(h + 26, 1);
    le16w(h + 28, 24);
    le32(h + 34, img);
    le32(h + 38, 2835);                      /* 72 dpi */
    le32(h + 42, 2835);
    u8 *line = cz_malloc(row);
    if (!line)
        return -CZ_ENOMEM;
    cz_file_t *fp;
    int r = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &fp);
    if (r < 0) {
        cz_free(line);
        return r;
    }
    if (cz_write(fp, h, sizeof(h)) != (ssize_t)sizeof(h))
        r = -CZ_EIO;
    for (int y = f->height - 1; y >= 0 && r == 0; y--) {
        const u8 *src = (const u8 *)f->data + (size_t)y * f->stride;
        memset(line, 0, row);
        for (u32 x = 0; x < f->width; x++) {
            u8 rr, gg, bb;
            if (f->format == CZ_CAM_GRAY8) {
                rr = gg = bb = src[x];
            } else {
                u16 c = ((const u16 *)src)[x];
                rr = (u8)(((c >> 11) & 31) * 255 / 31);
                gg = (u8)(((c >> 5) & 63) * 255 / 63);
                bb = (u8)((c & 31) * 255 / 31);
            }
            line[x * 3] = bb;
            line[x * 3 + 1] = gg;
            line[x * 3 + 2] = rr;
        }
        if (cz_write(fp, line, row) != (ssize_t)row)
            r = -CZ_EIO;
    }
    int rc = cz_close(fp);
    if (r == 0 && rc < 0)
        r = rc;
    cz_free(line);
    if (r < 0)
        cz_unlink(path);
    return r;
}

int cz_camera_photo_path(char *out, size_t len)
{
    int r = cz_mkdir_p("/sd/DCIM");
    if (r < 0 && r != -CZ_EEXIST)
        return r;
    for (int n = 1; n <= 9999; n++) {
        snprintf(out, len, "/sd/DCIM/IMG_%04d.bmp", n);
        cz_stat_t st;
        if (cz_stat(out, &st) < 0)
            return 0;
    }
    return -CZ_ENOSPC;
}

/* ---- shell ------------------------------------------------------------------- */
static int no_camera(cz_tty_t *t)
{
    cz_tty_printf(t, "camera: no camera on this device (the Cardputer Zero Lite has none)\n");
    return 1;
}

static bool parse_size(const char *s, u16 *w, u16 *h)
{
    char *e;
    long a = strtol(s, &e, 10);
    if (*e != 'x' && *e != 'X')
        return false;
    long b = strtol(e + 1, &e, 10);
    if (*e || a <= 0 || b <= 0 || a > 4096 || b > 4096)
        return false;
    *w = (u16)a;
    *h = (u16)b;
    return true;
}

static void print_info(cz_tty_t *t)
{
    cz_camera_info_t i;
    cz_camera_info(&i);
    cz_tty_printf(t, "camera    %s, raw %ux%u RAW8\n", i.sensor, i.raw_w, i.raw_h);
    if (i.streaming)
        cz_tty_printf(t, "state     streaming %ux%u %s, %u fps set, %u.%u fps measured\n", i.width, i.height,
                      i.format == CZ_CAM_GRAY8 ? "grey" : "rgb565", i.fps, i.fps_x10 / 10, i.fps_x10 % 10);
    else
        cz_tty_printf(t, "state     off\n");
    cz_tty_printf(t, "frames    %u converted, %u received, %u errors\n", i.frames, i.sensor_frames, i.errors);
    if (!i.exposure_us)
        return;                               /* never streamed since boot */
    cz_tty_printf(t, "exposure  %u us, gain %u.%02ux, white balance r %u.%02u b %u.%02u%s\n", i.exposure_us,
                  i.gain_x256 / 256, (i.gain_x256 % 256) * 100 / 256, i.wb_r_x256 / 256,
                  (i.wb_r_x256 % 256) * 100 / 256, i.wb_b_x256 / 256, (i.wb_b_x256 % 256) * 100 / 256,
                  i.wb_fixed ? " (fixed, camera.wb)" : "");
    if (i.last_error)
        cz_tty_printf(t, "error     %d\n", i.last_error);
}

static int cmd_camera(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "info";
    if (!strcmp(sub, "info") || !strcmp(sub, "status")) {
        if (!cz_camera_present())
            return no_camera(t);
        print_info(t);
        return 0;
    }
    if (!strcmp(sub, "snap") || !strcmp(sub, "stream")) {
        if (!cz_camera_present())
            return no_camera(t);
        bool snap = !strcmp(sub, "snap");
        char path[64] = "";
        u16 w = 0, h = 0;
        u8 fmt = CZ_CAM_RGB565;
        int count = 30, fps = 15;
        for (int i = 2; i < argc; i++) {
            size_t al = strlen(argv[i]);
            if (!strcmp(argv[i], "gray") || !strcmp(argv[i], "grey"))
                fmt = CZ_CAM_GRAY8;
            else if (al > 3 && !strcmp(argv[i] + al - 3, "fps")) {
                fps = atoi(argv[i]);
                if (fps < 1 || fps > 30) {
                    cz_tty_printf(t, "camera: frame rate %s: 1fps to 30fps\n", argv[i]);
                    return 2;
                }
            }
            else if (parse_size(argv[i], &w, &h))
                ;
            else if (!snap && atoi(argv[i]) > 0)
                count = atoi(argv[i]);
            else if (snap && cz_shell_path(t, argv[i], path, sizeof(path)) == 0)
                ;
            else {
                cz_tty_printf(t, "camera: bad argument %s\n", argv[i]);
                return 2;
            }
        }
        cz_camera_info_t ci;
        cz_camera_info(&ci);
        if (!w) {
            w = snap ? ci.raw_w / 2 : 320;
            h = snap ? ci.raw_h / 2 : 240;
        }
        cz_camera_config_t cfg = { .width = 320, .height = 240, .format = CZ_CAM_RGB565, .fps = (u8)fps };
        if (!snap) {
            cfg.width = w;
            cfg.height = h;
            cfg.format = fmt;
        }
        int r = cz_camera_open(&cfg);
        if (r < 0)
            return cz_shell_error(t, "camera", "open", r);
        int rc = 0;
        u64 t0 = cz_time_us();
        cz_camera_frame_t f;
        u32 lsum = 0, n = 0;
        /* let auto exposure settle (snap) or stream count frames */
        int frames = snap ? 45 : count;
        u32 prev_e = 0, prev_g = 0, stable = 0;
        for (int i = 0; i < frames; i++) {
            r = cz_camera_frame(&f, 2000);
            if (r < 0) {
                rc = cz_shell_error(t, "camera", "frame", r);
                break;
            }
            lsum += f.luma;
            n++;
            if (snap) {
                stable = f.exposure_us == prev_e && f.gain_x256 == prev_g ? stable + 1 : 0;
                prev_e = f.exposure_us;
                prev_g = f.gain_x256;
                if (stable >= 4 && i >= 8)
                    break;
            }
            if (cz_shell_interrupted(t)) {
                rc = 130;
                break;
            }
        }
        if (rc == 0 && snap) {
            r = cz_camera_capture(w, h, fmt, &f, 2000);
            if (r < 0) {
                rc = cz_shell_error(t, "camera", "capture", r);
            } else {
                if (!path[0] && (r = cz_camera_photo_path(path, sizeof(path))) < 0)
                    rc = cz_shell_error(t, "camera", "photo path", r);
                else if ((r = cz_camera_save_bmp(path, &f)) < 0)
                    rc = cz_shell_error(t, "camera", path, r);
                else
                    cz_tty_printf(t, "%s: %ux%u, exposure %u us, gain %u.%02ux, brightness %u\n", path, f.width,
                                  f.height, f.exposure_us, f.gain_x256 / 256, (f.gain_x256 % 256) * 100 / 256,
                                  f.luma);
            }
        } else if (rc == 0) {
            u64 dt = cz_time_us() - t0;
            cz_tty_printf(t, "%u frames %ux%u in %u ms (%u.%u fps), mean brightness %u\n", n, w, h,
                          (unsigned)(dt / 1000), (unsigned)(n * 10000000ull / (dt ? dt : 1) / 10),
                          (unsigned)(n * 10000000ull / (dt ? dt : 1) % 10), n ? lsum / n : 0);
            print_info(t);
        }
        cz_camera_close();
        return rc;
    }
    cz_tty_printf(t, "usage: camera [info | snap [FILE] [WxH] [gray] [Nfps] | stream [N] [WxH] [gray] [Nfps]]\n");
    return 2;
}
CZ_SHELL_CMD(camera, "camera [info|snap [file] [WxH]|stream [n]] - camera status, take a photo (BMP)", cmd_camera);
