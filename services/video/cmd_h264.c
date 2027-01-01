/* services/video: the `h264` shell command.
 *
 *   h264 bench <file>   decode + colour-convert every frame off-screen
 *   h264 play  <file>   the same, pushed to the 320x170 panel
 *   h264 hash  <file>   CRC-32 over the visible I420 pictures, as of a raw file
 *                       made by: ffmpeg -i <file> -f rawvideo -pix_fmt yuv420p
 *   h264 info  <file>   NAL / access-unit census without a decoder
 *
 * bench, play and hash take copy or zero after the file (include/cz/video.h, cz_video_way_t).
 *
 * bench never touches the LCD, so its numbers stay comparable across the
 * tuning rounds recorded in .pi/perf-log.json; play uses the panel.  Ctrl+C
 * interrupts both through cz_shell_interrupted().                          */
#include <cz/types.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <cz/mem.h>
#include <cz/video.h>
#include <cz/hal.h>
#include "csc_priv.h"
#include <stdlib.h>
#include <string.h>

#define H264_TAG     "video"
#define H264_MAX     (8u * 1024u * 1024u)
#define PANEL_W      320
#define PANEL_H      170

typedef struct {
    cz_tty_t *tty;
    cz_video_session_t *s;
    u16 *fb;                 /* off-screen RGB565 surface for conversion    */
    u64 conv_us;             /* measured time inside cz_video_render        */
    u32 converted;
    bool to_panel;
    u32 crc, crc_y;          /* hash mode: everything, luma alone */
    bool hash;
    u32 stop_at;             /* end after this many pictures, 0 never */
} run_ctx_t;

/* CRC-32 (IEEE) with the instructions of the A53. */
static u32 crc32_add(u32 crc, const u8 *p, int n)
{
    crc = ~crc;
    for (; n >= 8; n -= 8, p += 8) {
        u64 v;
        memcpy(&v, p, 8);
        __asm__(".arch_extension crc\n\tcrc32x %w0, %w0, %x1" : "+r"(crc) : "r"(v));
    }
    for (; n > 0; n--, p++)
        __asm__(".arch_extension crc\n\tcrc32b %w0, %w0, %w1" : "+r"(crc) : "r"((u32)*p));
    return ~crc;
}

static int run_frame(const cz_i420_t *img, void *arg)
{
    run_ctx_t *c = arg;
    if (c->stop_at && c->converted >= c->stop_at)
        return 1;
    if (c->hash) {
        cz_i420_t v = cz_video_visible(c->s, img);
        for (int i = 0; i < v.height; i++) {
            c->crc = crc32_add(c->crc, v.y + i * v.y_stride, v.width);
            c->crc_y = crc32_add(c->crc_y, v.y + i * v.y_stride, v.width);
        }
        for (int i = 0; i < v.height / 2; i++)
            c->crc = crc32_add(c->crc, v.u + i * v.c_stride, v.width / 2);
        for (int i = 0; i < v.height / 2; i++)
            c->crc = crc32_add(c->crc, v.v + i * v.c_stride, v.width / 2);
        c->converted++;
        return 0;
    }
    u64 t0 = cz_time_us();
    int rows = cz_video_render(c->s, img, c->fb, PANEL_W, PANEL_H, PANEL_W);
    c->conv_us += cz_time_us() - t0;
    if (rows > 0)
        c->converted++;
    if (c->to_panel && rows > 0)
        cz_display_flush(c->fb, NULL);       /* whole panel, one DMA push   */
    return 0;                                /* keep decoding               */
}

static bool run_cancel(void *arg)
{
    return cz_shell_interrupted((cz_tty_t *)arg);
}

static int load_file(cz_tty_t *tty, const char *path, u8 **out, size_t *size)
{
    char full[192];
    if (cz_shell_path(tty, path, full, sizeof full) < 0) {
        cz_tty_printf(tty, "h264: %s: bad path\n", path);
        return -CZ_EINVAL;
    }
    cz_file_t *f = NULL;
    int r = cz_open(full, CZ_O_RDONLY, &f);
    if (r < 0) {
        cz_tty_printf(tty, "h264: %s: cannot open (%d)\n", full, r);
        return r;
    }
    i64 fsz = cz_fsize(f);
    if (fsz <= 0 || (u64)fsz > H264_MAX) {
        cz_close(f);
        cz_tty_printf(tty, "h264: %s: size %lld is unusable\n", full, (long long)fsz);
        return -CZ_EINVAL;
    }
    u8 *buf = cz_malloc((size_t)fsz + 4u);   /* a little slack for the parser */
    if (!buf) {
        cz_close(f);
        return -CZ_ENOMEM;
    }
    size_t got = 0;
    while (got < (size_t)fsz) {
        ssize_t n = cz_read(f, buf + got, (size_t)fsz - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    cz_close(f);
    if (got == 0) {
        cz_free(buf);
        cz_tty_printf(tty, "h264: %s: read failed\n", full);
        return -CZ_EIO;
    }
    *out = buf;
    *size = got;
    return 0;
}

static void print_stats(cz_tty_t *tty, const char *what, const cz_video_stats_t *st,
                        u64 conv_us, u32 converted)
{
    u64 per = st->frames ? st->total_us / st->frames : 0;
    u64 fps100 = per ? (1000000ull * 100ull) / per : 0;
    cz_tty_printf(tty, "%s: frames=%u coded=%ux%u visible=%ux%u total_ms=%llu us/frame=%llu fps=%u.%02u csc=%s\n",
                  what, st->frames, st->src_w, st->src_h, st->out_w, st->out_h,
                  (unsigned long long)(st->total_us / 1000ull),
                  (unsigned long long)per,
                  (unsigned)(fps100 / 100u), (unsigned)(fps100 % 100u),
                  cz_video_csc_name());
    u64 cper = converted ? conv_us / converted : 0;
    cz_tty_printf(tty, "  convert: %u frames, %llu ms total, %llu us/frame\n",
                  converted, (unsigned long long)(conv_us / 1000ull),
                  (unsigned long long)cper);
}

static int run_stream(cz_tty_t *tty, const u8 *data, size_t size, const char *mode, cz_video_way_t way, u32 stop_at)
{
    static u16 fb[PANEL_W * PANEL_H];
    bool to_panel = !strcmp(mode, "play"), hash = !strcmp(mode, "hash");
    cz_video_session_t *s = NULL;
    /* FILLED either way: bench and play differ only in whether the panel is
     * pushed, so the measured pipeline stays identical.                 */
    int r = cz_video_open_way(&s, CZ_VIDEO_PRESENT_FILLED, way);
    if (r < 0) {
        cz_tty_printf(tty, "h264: no decoder here (%d)\n", r);
        return 1;
    }
    run_ctx_t c = { .tty = tty, .s = s, .fb = fb, .conv_us = 0, .converted = 0,
                    .to_panel = to_panel, .hash = hash, .stop_at = stop_at };
    bool zero = cz_video_way(s) == CZ_VIDEO_WAY_ZERO;
    cz_video_stats_t st;
    memset(&st, 0, sizeof st);
    r = cz_video_run_mem(s, data, size, CZ_VIDEO_PRESENT_FILLED, run_frame, &c,
                         run_cancel, tty, &st);
    cz_video_close(s);
    if (hash)
        cz_tty_printf(tty, "hash: %u pictures crc32 %08x, luma %08x, %s\n", c.converted, c.crc, c.crc_y, zero ? "zero copy" : "copies");
    else {
        print_stats(tty, mode, &st, c.conv_us, c.converted);
        cz_tty_printf(tty, "  way: %s\n", zero ? "zero copy" : "copies");
    }
    if (r == -CZ_ECANCELED && stop_at)
        return 0;
    if (r == -CZ_ECANCELED) {
        cz_tty_printf(tty, "h264: interrupted\n");
        return 130;
    }
    if (r < 0) {
        cz_tty_printf(tty, "h264: run failed (%d)\n", r);
        return 1;
    }
    return 0;
}

static int run_verify(cz_tty_t *tty)
{
    u8 y[PANEL_W], u[PANEL_W / 2], v[PANEL_W / 2];
    u16 ref[PANEL_W], fast[PANEL_W];
    unsigned checked = 0, diffs = 0;
    for (unsigned r = 0; r < 16; r++) {
        for (int i = 0; i < PANEL_W; i++)
            y[i] = (u8)((r * 17u + (unsigned)i * 13u) & 0xFFu);
        for (int i = 0; i < PANEL_W / 2; i++) {
            u[i] = (u8)((r * 31u + (unsigned)i * 7u) & 0xFFu);
            v[i] = (u8)((255u - r * 19u - (unsigned)i * 11u) & 0xFFu);
        }
        cz_csc_row_scalar(y, u, v, 1, ref, PANEL_W);
        cz_csc_row_fast(y, u, v, 1, fast, PANEL_W);
        for (int i = 0; i < PANEL_W; i++) {
            checked++;
            if (ref[i] != fast[i])
                diffs++;
        }
    }
    cz_tty_printf(tty, "verify: csc=%s pixels=%u diffs=%u %s\n",
                  cz_video_csc_name(), checked, diffs, diffs ? "FAIL" : "OK");
    return diffs ? 1 : 0;
}

static int cmd_h264(cz_tty_t *tty, int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "verify") == 0)
        return run_verify(tty);
    if (argc < 3) {
        cz_tty_printf(tty, "usage: h264 bench|play|hash <file> [auto|copy|zero [PICTURES]] | info <file> | verify\n");
        return 1;
    }
    bool bench = strcmp(argv[1], "bench") == 0;
    bool play = strcmp(argv[1], "play") == 0;
    bool info = strcmp(argv[1], "info") == 0;
    bool hash = strcmp(argv[1], "hash") == 0;
    const char *w = argc > 3 ? argv[3] : "auto";
    cz_video_way_t way = !strcmp(w, "copy") ? CZ_VIDEO_WAY_COPY : !strcmp(w, "zero") ? CZ_VIDEO_WAY_ZERO : CZ_VIDEO_WAY_AUTO;
    if (way == CZ_VIDEO_WAY_AUTO && strcmp(w, "auto")) {
        cz_tty_printf(tty, "h264: auto, copy or zero, not %s\n", w);
        return 1;
    }
    if (!bench && !play && !info && !hash) {
        cz_tty_printf(tty, "h264: unknown mode %s\n", argv[1]);
        return 1;
    }
    u8 *data = NULL;
    size_t size = 0;
    int r = load_file(tty, argv[2], &data, &size);
    if (r < 0)
        return 1;

    if (info) {
        unsigned counts[CZ_NAL_MAX] = { 0 };
        size_t cur = 0;
        cz_nal_t nal;
        unsigned nals = 0;
        while (cz_nal_next(data, size, &cur, &nal) == 0) {
            if (nal.type < CZ_NAL_MAX)
                counts[nal.type]++;
            nals++;
            if (cz_shell_interrupted(tty))
                break;
        }
        static cz_au_t aus[512];
        int au = cz_au_split(data, size, aus, 512);
        cz_tty_printf(tty, "%zu bytes, %u nal units, %s access units\n", size, nals,
                      au >= 0 ? "split into" : "could not split");
        for (unsigned t = 0; t < CZ_NAL_MAX; t++)
            if (counts[t])
                cz_tty_printf(tty, "  type %2u: %u\n", t, counts[t]);
        cz_free(data);
        return 0;
    }
    r = run_stream(tty, data, size, argv[1], way, argc > 4 ? (u32)atoi(argv[4]) : 0);
    cz_free(data);
    return r;
}

CZ_SHELL_CMD(h264, "h264 bench|play|hash|info <file> - decode an Annex-B H.264 stream", cmd_h264);
