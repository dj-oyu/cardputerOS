/* Audio decoder front end: input abstraction, format sniffing, dispatch.
 * Portable: also compiled on the host for tests/host/music. */
#include <string.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include "codec_priv.h"

#define TAG "codec"

/* ---- input ------------------------------------------------------------------ */
ssize_t czc_read(czc_io_t *io, void *buf, size_t n)
{
    i64 end = io->limit;
    if (io->pos >= end)
        return 0;
    if ((i64)n > end - io->pos)
        n = (size_t)(end - io->pos);
    if (io->mem) {
        memcpy(buf, io->mem + io->pos, n);
        io->pos += (i64)n;
        return (ssize_t)n;
    }
    size_t got = 0;
    while (got < n) {
        u8 *dst = (u8 *)buf + got;
        size_t want = n - got;
        i64 p = io->pos;
        if (io->ra_len && p >= io->ra_off && p < io->ra_off + io->ra_len) {
            size_t k = (size_t)(io->ra_off + io->ra_len - p);
            if (k > want)
                k = want;
            memcpy(dst, io->ra + (p - io->ra_off), k);
            got += k;
            io->pos += (i64)k;
            continue;
        }
        if (io->fpos != p) {                      /* seeks are lazy: only when reading */
            i64 r = cz_seek(io->f, p, CZ_SEEK_SET);
            if (r < 0)
                return got ? (ssize_t)got : (ssize_t)r;
            io->fpos = p;
        }
        bool direct = !io->ra || want >= io->ra_cap;
        u8 *into = direct ? dst : io->ra;
        size_t len = direct ? want : (size_t)CZ_MIN((i64)io->ra_cap, io->size - p);
        size_t have = 0;
        while (have < len) {
            ssize_t r = cz_read(io->f, into + have, len - have);
            if (r < 0) {
                io->fpos = -1;                    /* unknown: seek before the next read */
                if (!direct)
                    io->ra_len = 0;
                return got ? (ssize_t)got : r;
            }
            if (r == 0)
                break;
            have += (size_t)r;
        }
        io->fpos = p + (i64)have;
        if (direct) {
            got += have;
            io->pos += (i64)have;
            if (have < len)
                break;                            /* end of file */
        } else {
            io->ra_off = p;
            io->ra_len = (u32)have;
            if (!have)
                break;
        }
    }
    return (ssize_t)got;
}

int czc_seek(czc_io_t *io, i64 off)
{
    i64 p = io->base + (off < 0 ? 0 : off);
    if (p > io->limit)
        p = io->limit;
    io->pos = p;                                  /* the file follows at the next read */
    return 0;
}

i64 czc_tell(const czc_io_t *io) { return io->pos - io->base; }
i64 czc_size(const czc_io_t *io) { return io->limit - io->base; }

/* ---- helpers ------------------------------------------------------------------ */
static u64 last_yield_us;

void czc_maybe_yield(void)
{
    u64 now = cz_time_us();
    if (now - last_yield_us >= 4000) {
        cz_yield();
        last_yield_us = cz_time_us();
    }
}

void czc_downmix_stereo(i16 *buf, int frames, int in_ch)
{
    /* WAVE/FLAC channel order: FL FR FC LFE BL BR SL SR.  Mix the centre and
     * surround channels at -6 dB into L/R and scale to avoid clipping. */
    const i16 *src = buf;
    i16 *dst = buf;
    for (int i = 0; i < frames; i++, src += in_ch, dst += 2) {
        i32 l = src[0], r = src[1];
        i32 c = in_ch > 2 ? src[2] : 0;
        i32 bl = in_ch > 4 ? src[4] : 0, br = in_ch > 5 ? src[5] : 0;
        i32 L = (2 * l + c + bl) / 3;
        i32 R = (2 * r + c + br) / 3;
        dst[0] = czc_sat16(L);
        dst[1] = czc_sat16(R);
    }
}

/* ---- sniffing ------------------------------------------------------------------- */
static const char *ext_of(const char *path)
{
    if (!path)
        return "";
    const char *slash = strrchr(path, '/');
    const char *dot = strrchr(path, '.');
    if (!dot || (slash && dot < slash))
        return "";
    return dot + 1;
}

static const czc_codec_t *codec_by_ext(const char *ext)
{
    if (!strcasecmp(ext, "wav") || !strcasecmp(ext, "wave"))
        return &czc_codec_wav;
    if (!strcasecmp(ext, "mp3") || !strcasecmp(ext, "mp2") || !strcasecmp(ext, "mpga") ||
        !strcasecmp(ext, "mp1"))
        return &czc_codec_mp3;
    if (!strcasecmp(ext, "flac") || !strcasecmp(ext, "fla"))
        return &czc_codec_flac;
    if (czc_have_vorbis && (!strcasecmp(ext, "ogg") || !strcasecmp(ext, "oga")))
        return &czc_codec_ogg;
    if (!strcasecmp(ext, "opus"))
        return &czc_codec_opus;
    if (!strcasecmp(ext, "m4a") || !strcasecmp(ext, "m4b") || !strcasecmp(ext, "mp4"))
        return &czc_codec_m4a;
    if (!strcasecmp(ext, "caf"))
        return &czc_codec_caf;
    if (!strcasecmp(ext, "aac") || !strcasecmp(ext, "adts"))
        return &czc_codec_adts;
    return NULL;
}

bool cz_decoder_supported(const char *path)
{
    return codec_by_ext(ext_of(path)) != NULL;
}

const char *cz_decoder_extensions(void)
{
    return czc_have_vorbis ? "wav,mp3,mp2,flac,ogg,oga,opus,m4a,m4b,mp4,aac,caf"
                           : "wav,mp3,mp2,flac,opus,m4a,m4b,mp4,aac,caf";
}

static const czc_codec_t *sniff(const u8 *h, size_t n, const char *ext)
{
    if (n >= 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4))
        return &czc_codec_wav;
    if (n >= 12 && (!memcmp(h, "RF64", 4) || !memcmp(h, "BW64", 4)) && !memcmp(h + 8, "WAVE", 4))
        return &czc_codec_wav;
    if (n >= 4 && !memcmp(h, "fLaC", 4))
        return &czc_codec_flac;
    if (n >= 8 && !memcmp(h + 4, "ftyp", 4))
        return &czc_codec_m4a;
    if (n >= 4 && !memcmp(h, "caff", 4))
        return &czc_codec_caf;
    if (n >= 4 && !memcmp(h, "OggS", 4)) {
        /* first page holds the identification header: Vorbis or FLAC-in-Ogg */
        for (size_t i = 0; i + 7 <= n; i++) {
            if (!memcmp(h + i, "\x01vorbis", 7))
                return czc_have_vorbis ? &czc_codec_ogg : NULL;
            if (!memcmp(h + i, "\x7f" "FLAC", 5))
                return &czc_codec_flac;
            if (i + 8 <= n && !memcmp(h + i, "OpusHead", 8))
                return &czc_codec_opus;
        }
        return NULL;   /* Speex, ... */
    }
    const czc_codec_t *c = codec_by_ext(ext);
    if (c)
        return c;
    /* ADTS (layer bits 00), then MPEG audio frame sync */
    if (n >= 2 && h[0] == 0xFF && (h[1] & 0xF6) == 0xF0)
        return &czc_codec_adts;
    if (n >= 2 && h[0] == 0xFF && (h[1] & 0xE0) == 0xE0)
        return &czc_codec_mp3;
    return NULL;
}

static void default_title(cz_decoder_info_t *info, const char *path)
{
    if (info->title[0] || !path)
        return;
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    const char *dot = strrchr(b, '.');
    size_t len = dot && dot > b ? (size_t)(dot - b) : strlen(b);
    czc_set_text(info->title, sizeof(info->title), b, len);
}

static int open_common(cz_decoder_t *d, const char *path, cz_decoder_t **out, cz_decoder_info_t *info)
{
    u8 hdr[64];
    memset(&d->info, 0, sizeof(d->info));
    czc_seek(&d->io, 0);
    ssize_t n = czc_read(&d->io, hdr, sizeof(hdr));
    if (n < 0)
        return (int)n;
    /* An ID3v2 tag may precede any format (MP3 mostly, sometimes FLAC/WAV). */
    u32 id3 = n >= 10 ? czc_id3v2_size(hdr) : 0;
    if (id3) {
        czc_id3v2_parse(&d->io, &d->info);
        if ((i64)id3 >= czc_size(&d->io))
            return -CZ_EINVAL;
        czc_seek(&d->io, id3);
        n = czc_read(&d->io, hdr, sizeof(hdr));
        if (n < 0)
            return (int)n;
    }
    const czc_codec_t *c = sniff(hdr, (size_t)n, ext_of(path));
    if (!c)
        return -CZ_EINVAL;
    if (id3)
        d->io.base += id3;          /* hide the tag from the format parsers */
    czc_seek(&d->io, 0);
    d->codec = c;
    strlcpy(d->name, c->name, sizeof(d->name));
    int r = c->open(d);
    if (r < 0)
        return r;
    if (d->info.channels < 1 || d->info.channels > 2 || d->info.sample_rate == 0) {
        c->close(d);
        return -CZ_EINVAL;
    }
    default_title(&d->info, path);
    d->pos = 0;
    if (info)
        *info = d->info;
    *out = d;
    return 0;
}

int cz_decoder_open(const char *path, cz_decoder_t **out, cz_decoder_info_t *info)
{
    if (!path || !out)
        return -CZ_EINVAL;
    *out = NULL;
    cz_decoder_t *d = calloc(1, sizeof(*d));
    if (!d)
        return -CZ_ENOMEM;
    int r = cz_open(path, CZ_O_RDONLY, &d->io.f);
    if (r < 0 || !d->io.f) {
        free(d);
        return r < 0 ? r : -CZ_ENOENT;
    }
    i64 sz = cz_fsize(d->io.f);
    d->io.size = sz < 0 ? 0 : sz;
    d->io.limit = d->io.size;
    d->io.ra = malloc(CZC_READAHEAD_BYTES);       /* optional: unbuffered without it */
    d->io.ra_cap = d->io.ra ? CZC_READAHEAD_BYTES : 0;
    r = open_common(d, path, out, info);
    if (r < 0) {
        cz_close(d->io.f);
        free(d->io.ra);
        free(d);
        CZ_LOGD(TAG, "%s: open failed %d", path, r);
    }
    return r;
}

int cz_decoder_open_mem(const void *data, size_t len, const char *name_hint,
                        cz_decoder_t **out, cz_decoder_info_t *info)
{
    if (!data || !out)
        return -CZ_EINVAL;
    *out = NULL;
    cz_decoder_t *d = calloc(1, sizeof(*d));
    if (!d)
        return -CZ_ENOMEM;
    d->io.mem = data;
    d->io.size = (i64)len;
    d->io.limit = (i64)len;
    int r = open_common(d, name_hint, out, info);
    if (r < 0)
        free(d);
    return r;
}

int cz_decoder_read(cz_decoder_t *d, i16 *out, int max_frames)
{
    if (!d || !out || max_frames <= 0)
        return -CZ_EINVAL;
    int n = d->codec->read(d, out, max_frames);
    if (n > 0)
        d->pos += (u64)n;
    return n;
}

int cz_decoder_seek(cz_decoder_t *d, u64 frame)
{
    if (!d)
        return -CZ_EINVAL;
    if (d->info.total_frames && frame > d->info.total_frames)
        frame = d->info.total_frames;
    int r = d->codec->seek(d, frame);
    if (r >= 0)
        d->pos = frame;
    return r;
}

void cz_decoder_close(cz_decoder_t *d)
{
    if (!d)
        return;
    if (d->codec)
        d->codec->close(d);
    if (d->io.f)
        cz_close(d->io.f);
    free(d->io.ra);
    free(d);
}

const char *cz_decoder_codec(const cz_decoder_t *d) { return d ? d->name : ""; }
u32 cz_decoder_bitrate(const cz_decoder_t *d) { return d ? d->bitrate_kbps : 0; }
u64 cz_decoder_tell(const cz_decoder_t *d) { return d ? d->pos : 0; }
