/* Ogg Vorbis decoder on top of nothings/stb_vorbis (public domain).
 *
 * stb_vorbis' pull API reads through stdio (FILE*, fgetc, fread, fseek,
 * ftell).  We redirect those names to a small buffered reader on czc_io so
 * all I/O goes through the VFS.  stb_vorbis needs libm (sin, cos, exp, log,
 * pow, floor, ldexp); without <math.h> the codec compiles to a stub. */
#include <string.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include "codec_priv.h"

#if defined(__has_include)
#if __has_include(<math.h>)
#define CZC_HAVE_MATH 1
#endif
#endif

#ifdef CZC_HAVE_MATH

#include <stdio.h>
#include <math.h>

typedef struct czv_file {
    czc_io_t *io;
    i64  buf_off;            /* logical offset of buf[0] */
    int  len, pos;
    u8   buf[4096];
} czv_file_t;

static int czv_fill(czv_file_t *f)
{
    f->buf_off += f->len;
    f->pos = 0;
    f->len = 0;
    czc_seek(f->io, f->buf_off);
    ssize_t r = czc_read(f->io, f->buf, sizeof(f->buf));
    if (r <= 0)
        return 0;
    f->len = (int)r;
    czc_maybe_yield();
    return f->len;
}

static int czv_fgetc(czv_file_t *f)
{
    if (f->pos >= f->len && !czv_fill(f))
        return EOF;
    return f->buf[f->pos++];
}

static size_t czv_fread(void *ptr, size_t size, size_t n, czv_file_t *f)
{
    size_t total = size * n, got = 0;
    u8 *dst = ptr;
    while (got < total) {
        if (f->pos >= f->len) {
            size_t left = total - got;
            if (left >= sizeof(f->buf)) {
                /* large read: bypass the buffer */
                i64 at = f->buf_off + f->len;
                czc_seek(f->io, at);
                ssize_t r = czc_read(f->io, dst + got, left);
                if (r <= 0)
                    break;
                got += (size_t)r;
                f->buf_off = at + r;
                f->len = f->pos = 0;
                continue;
            }
            if (!czv_fill(f))
                break;
        }
        size_t k = (size_t)(f->len - f->pos);
        if (k > total - got)
            k = total - got;
        memcpy(dst + got, f->buf + f->pos, k);
        f->pos += (int)k;
        got += k;
    }
    return size ? got / size : 0;
}

static long czv_ftell(czv_file_t *f) { return (long)(f->buf_off + f->pos); }

static int czv_fseek(czv_file_t *f, long off, int whence)
{
    i64 p = whence == SEEK_SET ? off : whence == SEEK_CUR ? czv_ftell(f) + off : czc_size(f->io) + off;
    if (p < 0)
        return -1;
    if (p > czc_size(f->io))
        p = czc_size(f->io);
    if (p >= f->buf_off && p <= f->buf_off + f->len) {
        f->pos = (int)(p - f->buf_off);
        return 0;
    }
    f->buf_off = p;
    f->len = f->pos = 0;
    return 0;
}

static int czv_fclose(czv_file_t *f) { (void)f; return 0; }
static czv_file_t *czv_fopen(const char *p, const char *m) { (void)p; (void)m; return NULL; }

#define FILE   czv_file_t
#define fgetc  czv_fgetc
#define fread  czv_fread
#define ftell  czv_ftell
#define fseek  czv_fseek
#define fclose czv_fclose
#define fopen  czv_fopen
#ifndef alloca
#define alloca __builtin_alloca
#endif
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_MAX_CHANNELS 8
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wunknown-warning-option"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wshadow"
#include "stb_vorbis.c"
#pragma GCC diagnostic pop
#undef FILE
#undef fgetc
#undef fread
#undef ftell
#undef fseek
#undef fclose
#undef fopen

typedef struct {
    czv_file_t file;
    stb_vorbis *v;
    int out_ch;
} ogg_t;

static int ogg_open(cz_decoder_t *d)
{
    ogg_t *o = calloc(1, sizeof(*o));
    if (!o)
        return -CZ_ENOMEM;
    o->file.io = &d->io;
    o->file.buf_off = czc_tell(&d->io);
    int err = 0;
    o->v = stb_vorbis_open_file(&o->file, 0, &err, NULL);
    if (!o->v) {
        free(o);
        return -CZ_EINVAL;
    }
    stb_vorbis_info vi = stb_vorbis_get_info(o->v);
    d->info.sample_rate = vi.sample_rate;
    d->info.channels = o->out_ch = vi.channels >= 2 ? 2 : 1;
    stb_vorbis_comment vc = stb_vorbis_get_comment(o->v);
    for (int i = 0; i < vc.comment_list_length; i++)
        czc_vorbis_comment(vc.comment_list[i], strlen(vc.comment_list[i]), &d->info);
    i64 total = stb_vorbis_stream_length_in_samples64(o->v);
    d->info.total_frames = total > 0 ? (u64)total : 0;
    if (d->info.total_frames && vi.sample_rate) {
        u64 ms = d->info.total_frames * 1000 / vi.sample_rate;
        if (ms)
            d->bitrate_kbps = (u32)((u64)czc_size(&d->io) * 8 / ms);
    }
    d->st = o;
    return 0;
}

static int ogg_read(cz_decoder_t *d, i16 *out, int max_frames)
{
    ogg_t *o = d->st;
    int done = 0;
    while (done < max_frames) {
        int n = stb_vorbis_get_samples_short_interleaved(o->v, o->out_ch, out + done * o->out_ch,
                                                         (max_frames - done) * o->out_ch);
        if (n <= 0)
            break;
        done += n;
        czc_maybe_yield();
    }
    return done;
}

static int ogg_seek(cz_decoder_t *d, u64 frame)
{
    ogg_t *o = d->st;
    return stb_vorbis_seek64(o->v, (stb_vorbis_int64)frame) ? 0 : -CZ_EIO;
}

static void ogg_close(cz_decoder_t *d)
{
    ogg_t *o = d->st;
    if (!o)
        return;
    stb_vorbis_close(o->v);
    free(o);
    d->st = NULL;
}

const bool czc_have_vorbis = true;

#else /* !CZC_HAVE_MATH */

static int ogg_open(cz_decoder_t *d) { (void)d; return -CZ_ENOSYS; }
static int ogg_read(cz_decoder_t *d, i16 *o, int n) { (void)d; (void)o; (void)n; return -CZ_ENOSYS; }
static int ogg_seek(cz_decoder_t *d, u64 f) { (void)d; (void)f; return -CZ_ENOSYS; }
static void ogg_close(cz_decoder_t *d) { (void)d; }
const bool czc_have_vorbis = false;

#endif

const czc_codec_t czc_codec_ogg = { "vorbis", ogg_open, ogg_read, ogg_seek, ogg_close };
