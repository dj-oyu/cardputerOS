/* RIFF WAVE decoder: PCM 8/16/24/32-bit, IEEE float 32/64, A-law, mu-law,
 * WAVE_FORMAT_EXTENSIBLE, any rate, 1..8 channels (downmixed to stereo),
 * RF64/BW64 headers, LIST/INFO and "id3 " metadata chunks. */
#include <string.h>
#include <stdlib.h>
#include "codec_priv.h"

enum { FMT_PCM = 1, FMT_FLOAT = 3, FMT_ALAW = 6, FMT_MULAW = 7, FMT_EXT = 0xFFFE };

#define RAW_BYTES 8192

typedef struct {
    int  fmt;
    int  bits;          /* container bits per sample */
    int  ch;            /* source channels */
    int  block;         /* bytes per frame */
    i64  data_off;      /* logical offset of the data chunk */
    u64  frames;        /* frames in the data chunk */
    u64  cur;           /* current frame */
    u8   raw[RAW_BYTES];
} wav_t;

static i16 alaw(u8 a)
{
    a ^= 0x55;
    int t = (a & 0x0F) << 4;
    int seg = (a & 0x70) >> 4;
    switch (seg) {
    case 0: t += 8; break;
    case 1: t += 0x108; break;
    default: t += 0x108; t <<= seg - 1;
    }
    return (i16)((a & 0x80) ? t : -t);
}

static i16 mulaw(u8 u)
{
    u = (u8)~u;
    int t = ((u & 0x0F) << 3) + 0x84;
    t <<= (u & 0x70) >> 4;
    return (i16)((u & 0x80) ? (0x84 - t) : (t - 0x84));
}

static i16 f2s(float f)
{
    f *= 32768.0f;
    if (f >= 32767.0f) return 32767;
    if (f <= -32768.0f) return -32768;
    return (i16)(f < 0 ? f - 0.5f : f + 0.5f);
}

static void parse_info_list(cz_decoder_t *d, u32 size)
{
    /* LIST chunk body: "INFO" then sub-chunks (id, size, zero-terminated text) */
    if (size < 4 || size > 65536)
        return;
    u8 *buf = malloc(size);
    if (!buf)
        return;
    if (czc_read(&d->io, buf, size) == (ssize_t)size && !memcmp(buf, "INFO", 4)) {
        u32 i = 4;
        while (i + 8 <= size) {
            u32 sl = czc_le32(buf + i + 4);
            if (sl > size - i - 8)
                break;
            const char *v = (const char *)buf + i + 8;
            if (!memcmp(buf + i, "INAM", 4)) CZC_SET_IF_EMPTY(d->info.title, v, sl);
            else if (!memcmp(buf + i, "IART", 4)) CZC_SET_IF_EMPTY(d->info.artist, v, sl);
            else if (!memcmp(buf + i, "IPRD", 4)) CZC_SET_IF_EMPTY(d->info.album, v, sl);
            i += 8 + sl + (sl & 1);
        }
    }
    free(buf);
}

static int wav_open(cz_decoder_t *d)
{
    u8 h[12];
    if (czc_read(&d->io, h, 12) != 12)
        return -CZ_EINVAL;
    bool rf64 = memcmp(h, "RIFF", 4) != 0;
    wav_t *w = calloc(1, sizeof(*w));
    if (!w)
        return -CZ_ENOMEM;
    d->st = w;
    u64 ds64_data = 0;
    bool have_fmt = false, have_data = false;
    i64 pos = 12;
    i64 fsize = czc_size(&d->io);
    while (pos + 8 <= fsize) {
        u8 ck[8];
        czc_seek(&d->io, pos);
        if (czc_read(&d->io, ck, 8) != 8)
            break;
        u64 sz = czc_le32(ck + 4);
        if (!memcmp(ck, "ds64", 4) && sz >= 24) {
            u8 b[24];
            if (czc_read(&d->io, b, 24) != 24)
                break;
            ds64_data = (u64)czc_le32(b + 8) | ((u64)czc_le32(b + 12) << 32);
        } else if (!memcmp(ck, "fmt ", 4) && sz >= 16) {
            u8 f[40] = {0};
            size_t n = sz > sizeof(f) ? sizeof(f) : (size_t)sz;
            if (czc_read(&d->io, f, n) != (ssize_t)n)
                break;
            w->fmt = czc_le16(f);
            w->ch = czc_le16(f + 2);
            d->info.sample_rate = czc_le32(f + 4);
            w->block = czc_le16(f + 12);
            w->bits = czc_le16(f + 14);
            if (w->fmt == FMT_EXT && n >= 26)
                w->fmt = czc_le16(f + 24);     /* SubFormat GUID starts with the format tag */
            have_fmt = true;
        } else if (!memcmp(ck, "data", 4)) {
            if (rf64 && sz == 0xFFFFFFFFu)
                sz = ds64_data;
            w->data_off = pos + 8;
            if (sz == 0 || w->data_off + (i64)sz > fsize)   /* streamed / truncated */
                sz = (u64)(fsize - w->data_off);
            have_data = true;
            w->frames = sz;                /* bytes for now */
        } else if (!memcmp(ck, "LIST", 4)) {
            parse_info_list(d, (u32)sz);
        } else if ((!memcmp(ck, "id3 ", 4) || !memcmp(ck, "ID3 ", 4)) && sz >= 10) {
            i64 save_base = d->io.base;
            d->io.base += pos + 8;
            czc_id3v2_parse(&d->io, &d->info);
            d->io.base = save_base;
        }
        pos += 8 + (i64)sz + (i64)(sz & 1);
    }
    if (!have_fmt || !have_data || w->ch < 1 || w->ch > 8 || d->info.sample_rate == 0 ||
        d->info.sample_rate > 384000)
        goto bad;
    switch (w->fmt) {
    case FMT_PCM:
        if (w->bits != 8 && w->bits != 16 && w->bits != 24 && w->bits != 32) goto bad;
        break;
    case FMT_FLOAT:
        if (w->bits != 32 && w->bits != 64) goto bad;
        break;
    case FMT_ALAW: case FMT_MULAW:
        if (w->bits != 8) goto bad;
        break;
    default:
        goto bad;
    }
    int bps = w->bits / 8;
    if (w->block != bps * w->ch)
        w->block = bps * w->ch;
    w->frames /= (u64)w->block;
    d->info.channels = w->ch >= 2 ? 2 : 1;
    d->info.total_frames = w->frames;
    d->bitrate_kbps = (u32)((u64)d->info.sample_rate * (u64)w->block * 8 / 1000);
    czc_seek(&d->io, w->data_off);
    return 0;
bad:
    free(w);
    d->st = NULL;
    return -CZ_EINVAL;
}

static void convert(wav_t *w, const u8 *src, i16 *dst, int frames)
{
    int ns = frames * w->ch;
    switch (w->fmt) {
    case FMT_PCM:
        switch (w->bits) {
        case 8:  for (int i = 0; i < ns; i++) dst[i] = (i16)((src[i] - 128) * 256); break;
        case 16: for (int i = 0; i < ns; i++) dst[i] = (i16)czc_le16(src + 2 * i); break;
        case 24: for (int i = 0; i < ns; i++) dst[i] = (i16)(src[3 * i + 1] | (src[3 * i + 2] << 8)); break;
        case 32: for (int i = 0; i < ns; i++) dst[i] = (i16)(czc_le32(src + 4 * i) >> 16); break;
        }
        break;
    case FMT_FLOAT:
        if (w->bits == 32) {
            for (int i = 0; i < ns; i++) {
                float f;
                memcpy(&f, src + 4 * i, 4);
                dst[i] = f2s(f);
            }
        } else {
            for (int i = 0; i < ns; i++) {
                double f;
                memcpy(&f, src + 8 * i, 8);
                dst[i] = f2s((float)f);
            }
        }
        break;
    case FMT_ALAW:  for (int i = 0; i < ns; i++) dst[i] = alaw(src[i]); break;
    case FMT_MULAW: for (int i = 0; i < ns; i++) dst[i] = mulaw(src[i]); break;
    }
}

static int wav_read(cz_decoder_t *d, i16 *out, int max_frames)
{
    wav_t *w = d->st;
    int done = 0;
    /* scratch for >2 channels: convert into a temporary, then downmix */
    while (done < max_frames && w->cur < w->frames) {
        int n = max_frames - done;
        int per = RAW_BYTES / w->block;
        if (n > per) n = per;
        if ((u64)n > w->frames - w->cur) n = (int)(w->frames - w->cur);
        if (w->ch > 2 && n > 512) n = 512;   /* 512 frames * 8 ch fit in the i16 tmp */
        ssize_t got = czc_read(&d->io, w->raw, (size_t)n * (size_t)w->block);
        if (got < 0)
            return done ? done : (int)got;
        n = (int)(got / w->block);
        if (n <= 0) {
            w->cur = w->frames;      /* truncated file */
            break;
        }
        if (w->ch <= 2) {
            convert(w, w->raw, out + done * w->ch, n);
        } else {
            i16 tmp[512 * 8];
            convert(w, w->raw, tmp, n);
            czc_downmix_stereo(tmp, n, w->ch);
            memcpy(out + done * 2, tmp, (size_t)n * 2 * sizeof(i16));
        }
        w->cur += (u64)n;
        done += n;
        czc_maybe_yield();
    }
    return done;
}

static int wav_seek(cz_decoder_t *d, u64 frame)
{
    wav_t *w = d->st;
    if (frame > w->frames)
        frame = w->frames;
    w->cur = frame;
    return czc_seek(&d->io, w->data_off + (i64)(frame * (u64)w->block));
}

static void wav_close(cz_decoder_t *d)
{
    free(d->st);
    d->st = NULL;
}

const czc_codec_t czc_codec_wav = { "wav", wav_open, wav_read, wav_seek, wav_close };
