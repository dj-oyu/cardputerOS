/* FLAC decoder on top of mackron/dr_flac (public domain / MIT-0).
 * Native FLAC and Ogg-FLAC, 4..32 bit, any rate, 1..8 channels (downmixed to
 * stereo), Vorbis comments, sample accurate seeking (seek table or binary
 * search). */
#include <string.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include "codec_priv.h"

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_WCHAR
#define DR_FLAC_BUFFER_SIZE 8192
#define DRFLAC_ASSERT(x) ((void)0)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "dr_flac.h"
#pragma GCC diagnostic pop

typedef struct {
    drflac *fl;
    int     ch;         /* source channels */
    i16    *tmp;        /* scratch for downmixing */
    int     tmp_frames;
} flac_t;

static size_t on_read(void *user, void *buf, size_t n)
{
    cz_decoder_t *d = user;
    ssize_t r = czc_read(&d->io, buf, n);
    czc_maybe_yield();
    return r < 0 ? 0 : (size_t)r;
}

static drflac_bool32 on_seek(void *user, int offset, drflac_seek_origin origin)
{
    cz_decoder_t *d = user;
    i64 p;
    switch (origin) {
    case DRFLAC_SEEK_SET: p = offset; break;
    case DRFLAC_SEEK_CUR: p = czc_tell(&d->io) + offset; break;
    case DRFLAC_SEEK_END: p = czc_size(&d->io) + offset; break;
    default: return DRFLAC_FALSE;
    }
    if (p < 0 || p > czc_size(&d->io))
        return DRFLAC_FALSE;
    return czc_seek(&d->io, p) == 0;
}

static drflac_bool32 on_tell(void *user, drflac_int64 *cursor)
{
    cz_decoder_t *d = user;
    *cursor = czc_tell(&d->io);
    return DRFLAC_TRUE;
}

static void on_meta(void *user, drflac_metadata *md)
{
    cz_decoder_t *d = user;
    if (md->type != DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT)
        return;
    drflac_vorbis_comment_iterator it;
    drflac_init_vorbis_comment_iterator(&it, md->data.vorbis_comment.commentCount, md->data.vorbis_comment.pComments);
    const char *c;
    drflac_uint32 len;
    while ((c = drflac_next_vorbis_comment(&it, &len)) != NULL)
        czc_vorbis_comment(c, len, &d->info);
}

static void *fl_malloc(size_t sz, void *u) { (void)u; return malloc(sz); }
static void *fl_realloc(void *p, size_t sz, void *u) { (void)u; return realloc(p, sz); }
static void fl_free(void *p, void *u) { (void)u; free(p); }

static int flac_open(cz_decoder_t *d)
{
    flac_t *f = calloc(1, sizeof(*f));
    if (!f)
        return -CZ_ENOMEM;
    drflac_allocation_callbacks ac = { NULL, fl_malloc, fl_realloc, fl_free };
    f->fl = drflac_open_with_metadata(on_read, on_seek, on_tell, on_meta, d, &ac);
    if (!f->fl) {
        free(f);
        return -CZ_EINVAL;
    }
    f->ch = f->fl->channels;
    d->st = f;
    d->info.sample_rate = f->fl->sampleRate;
    d->info.channels = f->ch >= 2 ? 2 : 1;
    d->info.total_frames = f->fl->totalPCMFrameCount;
    if (d->info.total_frames && d->info.sample_rate) {
        u64 secs_x1000 = d->info.total_frames * 1000 / d->info.sample_rate;
        i64 bytes = czc_size(&d->io);
        if (secs_x1000)
            d->bitrate_kbps = (u32)((u64)bytes * 8 / secs_x1000);
    }
    return 0;
}

static int flac_read(cz_decoder_t *d, i16 *out, int max_frames)
{
    flac_t *f = d->st;
    if (f->ch <= 2) {
        drflac_uint64 n = drflac_read_pcm_frames_s16(f->fl, (drflac_uint64)max_frames, out);
        return (int)n;
    }
    int done = 0;
    while (done < max_frames) {
        int n = max_frames - done;
        if (n > 1024) n = 1024;
        if (!f->tmp) {
            f->tmp = malloc((size_t)1024 * (size_t)f->ch * sizeof(i16));
            if (!f->tmp)
                return -CZ_ENOMEM;
        }
        int got = (int)drflac_read_pcm_frames_s16(f->fl, (drflac_uint64)n, f->tmp);
        if (got <= 0)
            break;
        czc_downmix_stereo(f->tmp, got, f->ch);
        memcpy(out + done * 2, f->tmp, (size_t)got * 2 * sizeof(i16));
        done += got;
        czc_maybe_yield();
    }
    return done;
}

static int flac_seek(cz_decoder_t *d, u64 frame)
{
    flac_t *f = d->st;
    return drflac_seek_to_pcm_frame(f->fl, frame) ? 0 : -CZ_EIO;
}

static void flac_close(cz_decoder_t *d)
{
    flac_t *f = d->st;
    if (!f)
        return;
    drflac_close(f->fl);
    free(f->tmp);
    free(f);
    d->st = NULL;
}

const czc_codec_t czc_codec_flac = { "flac", flac_open, flac_read, flac_seek, flac_close };
