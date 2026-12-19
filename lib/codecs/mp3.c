/* MPEG-1/2/2.5 Layer I/II/III decoder on top of lieff/minimp3 (CC0).
 *
 * Streaming over czc_io with a 16 KiB input buffer.  Handles ID3v2 (skipped
 * by the front end), ID3v1 / APEv2 trailers, Xing/Info (+ LAME encoder delay
 * and padding for gapless, exact length) and VBRI headers.  Seeking uses the
 * Xing TOC when present, otherwise the average bitrate (frame accurate to
 * within ~1-2 MPEG frames, which is what music players do).
 */
#include <string.h>
#include <stdlib.h>
#include "codec_priv.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"
#pragma GCC diagnostic pop

#define BUF_SIZE  16384
#define REFILL_AT (BUF_SIZE / 2)

typedef struct {
    mp3dec_t dec;
    u8   buf[BUF_SIZE];
    int  len, off;           /* valid bytes in buf, consumed offset */
    bool eof;
    i16  pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int  pcm_n, pcm_i, pcm_ch;
    i64  audio_start, audio_end;   /* logical byte range of the audio frames */
    u32  spf;                /* samples per frame */
    u32  delay;              /* encoder + decoder delay to drop at the start */
    u64  skip;               /* frames still to drop */
    u64  total;              /* output frames (exact if 'exact') */
    bool exact;
    bool toc_ok;             /* VBR (Xing) seek table */
    u8   toc[100];
    u64  stream_frames;      /* MPEG frames in the stream (0 unknown) */
    double fbytes;           /* average bytes per MPEG frame */
    i64  buf_pos;            /* logical offset of buf[0] */
    i64  frame_pos;          /* logical offset of the last decoded frame */
    bool seek_pending;       /* resolve the exact position at the next frame */
    u64  seek_target;
    u64  pos;
} mp3_t;

static void resolve_seek(mp3_t *m);

static int refill(cz_decoder_t *d, mp3_t *m)
{
    if (m->eof)
        return 0;
    if (m->off > 0) {
        memmove(m->buf, m->buf + m->off, (size_t)(m->len - m->off));
        m->buf_pos += m->off;
        m->len -= m->off;
        m->off = 0;
    }
    size_t want = (size_t)(BUF_SIZE - m->len);
    if (!want)
        return 0;
    ssize_t r = czc_read(&d->io, m->buf + m->len, want);
    if (r < 0)
        return (int)r;
    m->len += (int)r;
    if ((size_t)r < want)
        m->eof = true;
    return (int)r;
}

/* Decode the next frame into m->pcm. Returns samples per channel, 0 at EOF. */
static int decode_next(cz_decoder_t *d, mp3_t *m)
{
    for (;;) {
        if (!m->eof && m->len - m->off < REFILL_AT) {
            int r = refill(d, m);
            if (r < 0)
                return r;
        }
        int avail = m->len - m->off;
        if (avail <= 0)
            return 0;
        mp3dec_frame_info_t fi;
        int s = mp3dec_decode_frame(&m->dec, m->buf + m->off, avail, m->pcm, &fi);
        if (s > 0) {
            m->frame_pos = m->buf_pos + m->off + fi.frame_offset;
            m->off += fi.frame_bytes;
            m->pcm_n = s;
            m->pcm_i = 0;
            m->pcm_ch = fi.channels;
            return s;
        }
        if (fi.frame_bytes > 0) {   /* skipped junk, or a frame without bit reservoir */
            m->off += fi.frame_bytes;
            continue;
        }
        /* incomplete frame */
        if (m->eof)
            return 0;
        if (m->off == 0 && m->len == BUF_SIZE)
            m->off = 1;              /* cannot happen with sane frames; force progress */
        else if (refill(d, m) < 0)
            return -CZ_EIO;
    }
}

/* Xing/Info (LAME) or VBRI header in the first frame. */
static bool check_vbr(mp3_t *m, const u8 *fr, int fsz, u32 *frames, u32 *bytes, int *delay, int *padding)
{
    *frames = *bytes = 0;
    *delay = *padding = -1;
    if (HDR_GET_LAYER(fr) != 1)     /* Layer III only */
        return false;
    bs_t bs[1];
    L3_gr_info_t gr[4];
    bs_init(bs, fr + HDR_SIZE, fsz - HDR_SIZE);
    if (HDR_IS_CRC(fr))
        get_bits(bs, 16);
    if (L3_read_side_info(bs, gr, fr) < 0)
        return false;
    const u8 *tag = fr + HDR_SIZE + bs->pos / 8;
    const u8 *end = fr + fsz;
    if (tag + 8 <= end && (!memcmp(tag, "Xing", 4) || !memcmp(tag, "Info", 4))) {
        int flags = tag[7];
        tag += 8;
        if (flags & 1) { if (tag + 4 > end) return false; *frames = czc_be32(tag); tag += 4; }
        if (flags & 2) { if (tag + 4 > end) return false; *bytes = czc_be32(tag); tag += 4; }
        if (flags & 4) {
            if (tag + 100 > end) return false;
            memcpy(m->toc, tag, 100);
            m->toc_ok = !memcmp(tag - 8 - ((flags & 1) ? 4 : 0) - ((flags & 2) ? 4 : 0), "Xing", 4);
            tag += 100;
        }
        if (flags & 8)
            tag += 4;
        if (tag + 24 <= end && *tag) {      /* LAME / Lavc extension */
            tag += 21;
            *delay = (tag[0] << 4) | (tag[1] >> 4);
            *padding = ((tag[1] & 0xF) << 8) | tag[2];
        }
        return true;
    }
    const u8 *v = fr + HDR_SIZE + 32;
    if (v + 26 <= end && !memcmp(v, "VBRI", 4)) {
        *bytes = czc_be32(v + 10);
        *frames = czc_be32(v + 14);
        return true;
    }
    return false;
}

static void reset_stream(cz_decoder_t *d, mp3_t *m, i64 off)
{
    czc_seek(&d->io, off);
    m->buf_pos = off;
    m->len = m->off = 0;
    m->eof = false;
    m->pcm_n = m->pcm_i = 0;
    mp3dec_init(&m->dec);
}

static int mp3_open(cz_decoder_t *d)
{
    mp3_t *m = calloc(1, sizeof(*m));
    if (!m)
        return -CZ_ENOMEM;
    d->st = m;
    czc_io_t *io = &d->io;
    i64 size = czc_size(io);

    /* trailers: ID3v1 and APEv2 */
    i64 end = size;
    if (end >= 128) {
        u8 t[128];
        czc_seek(io, end - 128);
        if (czc_read(io, t, 128) == 128 && czc_id3v1_parse(t, &d->info))
            end -= 128;
    }
    if (end >= 32) {
        u8 a[32];
        czc_seek(io, end - 32);
        if (czc_read(io, a, 32) == 32 && !memcmp(a, "APETAGEX", 8)) {
            u32 tsz = czc_le32(a + 12);
            u32 flags = czc_le32(a + 20);
            i64 cut = (i64)tsz + ((flags & 0x80000000u) ? 32 : 0);
            if (cut <= end)
                end -= cut;
        }
    }
    io->limit = io->base + end;
    m->audio_end = end;

    /* locate the first frame (allow up to 256 KiB of junk) */
    reset_stream(d, m, 0);
    int fsz = 0, i = 0;
    for (int tries = 0; tries < 16; tries++) {
        int r = refill(d, m);
        if (r < 0)
            goto bad;
        int ff = 0;
        i = mp3d_find_frame(m->buf + m->off, m->len - m->off, &ff, &fsz);
        if (fsz)
            break;
        if (m->eof)
            goto bad;
        m->off = m->len - 8;   /* keep a few bytes: a header may straddle the boundary */
    }
    if (!fsz)
        goto bad;
    i += m->off;
    const u8 *h = m->buf + i;
    d->info.sample_rate = hdr_sample_rate_hz(h);
    d->info.channels = HDR_IS_MONO(h) ? 1 : 2;
    m->spf = hdr_frame_samples(h);
    u32 kbps = hdr_bitrate_kbps(h);

    u32 vframes, vbytes;
    int delay, padding;
    bool vbr = check_vbr(m, h, fsz, &vframes, &vbytes, &delay, &padding);
    if (vbr && vframes) {
        m->off = i + fsz;                       /* the tag frame carries no audio */
        m->audio_start = m->buf_pos + m->off;
        m->stream_frames = vframes;
        u64 samples = (u64)vframes * m->spf;
        if (delay >= 0) {
            m->delay = (u32)delay + 529;
            u64 pad = padding > 529 ? (u64)(padding - 529) : 0;
            samples = samples > m->delay + pad ? samples - m->delay - pad : 0;
            m->exact = true;
        }
        m->total = samples;
        i64 span = m->audio_end - m->audio_start;
        m->fbytes = (double)span / vframes;
        d->bitrate_kbps = (u32)((u64)span * 8 * d->info.sample_rate / ((u64)vframes * m->spf * 1000));
    } else {
        m->toc_ok = false;
        m->off = i;
        m->audio_start = m->buf_pos + i;
        if (!kbps)    /* free format: estimate from the frame size */
            kbps = (u32)((u64)fsz * 8 * d->info.sample_rate / ((u64)m->spf * 1000));
        d->bitrate_kbps = kbps;
        /* CBR: frame k starts at k * fbytes (padding slots keep it within a byte) */
        m->fbytes = kbps ? (double)m->spf * kbps * 125.0 / d->info.sample_rate : fsz;
        m->stream_frames = (u64)((double)(m->audio_end - m->audio_start) / m->fbytes + 0.5);
        m->total = m->stream_frames * m->spf;
    }
    d->info.total_frames = m->total;
    m->skip = m->delay;
    m->pos = 0;
    mp3dec_init(&m->dec);
    return 0;
bad:
    free(m);
    d->st = NULL;
    return -CZ_EINVAL;
}

static int mp3_read(cz_decoder_t *d, i16 *out, int max_frames)
{
    mp3_t *m = d->st;
    int ch = d->info.channels;
    int done = 0;
    while (done < max_frames) {
        if (m->exact && m->pos >= m->total)
            break;
        if (m->pcm_i >= m->pcm_n) {
            int s = decode_next(d, m);
            if (s < 0)
                return done ? done : s;
            if (s == 0)
                break;
            if (m->seek_pending)
                resolve_seek(m);
            if (m->skip) {
                u64 k = m->skip < (u64)s ? m->skip : (u64)s;
                m->pcm_i = (int)k;
                m->skip -= k;
            }
            czc_maybe_yield();
            continue;
        }
        int n = m->pcm_n - m->pcm_i;
        if (n > max_frames - done)
            n = max_frames - done;
        if (m->exact && (u64)n > m->total - m->pos)
            n = (int)(m->total - m->pos);
        const i16 *src = m->pcm + m->pcm_i * m->pcm_ch;
        i16 *dst = out + done * ch;
        if (m->pcm_ch == ch) {
            memcpy(dst, src, (size_t)n * (size_t)ch * sizeof(i16));
        } else if (ch == 2) {      /* mono frame in a stereo stream */
            for (int k = 0; k < n; k++)
                dst[2 * k] = dst[2 * k + 1] = src[k];
        } else {                  /* stereo frame in a mono stream */
            for (int k = 0; k < n; k++)
                dst[k] = (i16)(((i32)src[2 * k] + src[2 * k + 1]) >> 1);
        }
        m->pcm_i += n;
        m->pos += (u64)n;
        done += n;
    }
    return done;
}

/* Stream sample -> byte offset (relative to audio_start) and back. */
static i64 sample_to_byte(const mp3_t *m, u64 sample)
{
    i64 span = m->audio_end - m->audio_start;
    u64 tot = m->stream_frames * m->spf;
    if (m->toc_ok && tot) {
        float p = (float)sample * 100.0f / (float)tot;
        int a = (int)p;
        if (a > 99) a = 99;
        float fa = m->toc[a];
        float fb = a < 99 ? m->toc[a + 1] : 256.0f;
        return (i64)((fa + (fb - fa) * (p - (float)a)) * (float)span / 256.0f);
    }
    return (i64)((double)(sample / m->spf) * m->fbytes);
}

static u64 byte_to_frame_index(const mp3_t *m, i64 off)
{
    i64 span = m->audio_end - m->audio_start;
    if (m->toc_ok && span > 0) {
        float x = (float)off * 256.0f / (float)span;
        int a = 0;
        while (a < 99 && m->toc[a + 1] <= x)
            a++;
        float fa = m->toc[a], fb = a < 99 ? m->toc[a + 1] : 256.0f;
        float p = (float)a + (fb > fa ? (x - fa) / (fb - fa) : 0.0f);
        return (u64)(p / 100.0f * (float)m->stream_frames + 0.5f);
    }
    return (u64)((double)off / m->fbytes + 0.5);
}

/* First frame after a seek decoded: work out where it really is and drop
 * samples up to the requested position (exact for CBR, ~TOC precision VBR). */
static void resolve_seek(mp3_t *m)
{
    m->seek_pending = false;
    u64 k = byte_to_frame_index(m, m->frame_pos - m->audio_start);
    i64 first = (i64)(k * m->spf) - (i64)m->delay + m->pcm_i;  /* output frame of pcm[pcm_i] */
    i64 t = (i64)m->seek_target;
    m->skip = first < t ? (u64)(t - first) : 0;
}

static int mp3_seek(cz_decoder_t *d, u64 frame)
{
    mp3_t *m = d->st;
    if (m->total && frame > m->total)
        frame = m->total;
    i64 off = 0;
    m->seek_pending = false;
    if (frame > 0 && m->fbytes > 0) {
        /* start 2 frames early: the bit reservoir of the first frame(s) is lost */
        u64 s = frame + m->delay;
        s = s > 2u * m->spf ? s - 2u * m->spf : 0;
        off = sample_to_byte(m, s);
        if (off > m->audio_end - m->audio_start)
            off = m->audio_end - m->audio_start;
        m->seek_pending = true;
        m->seek_target = frame;
    }
    reset_stream(d, m, m->audio_start + off);
    m->skip = frame == 0 ? m->delay : 0;
    m->pos = frame;
    return 0;
}

static void mp3_close(cz_decoder_t *d)
{
    free(d->st);
    d->st = NULL;
}

const czc_codec_t czc_codec_mp3 = { "mp3", mp3_open, mp3_read, mp3_seek, mp3_close };
