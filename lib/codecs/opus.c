/* Ogg Opus (RFC 7845) on top of libopus (third_party/opus, the decoder only).
 *
 * Our own Ogg layer: pages are read whole and CRC-checked, packets are
 * assembled across pages, and only the first logical stream is played
 * (pages of other serial numbers are skipped; a chained file ends with its
 * first link).  Output is always 48 kHz, mono or stereo; surround files
 * (mapping family 1, up to 8 channels) are mixed down in the Vorbis channel
 * order.
 *
 * Timing: the granule position counts 48 kHz samples including the pre-skip.
 * The first `pre_skip` decoded samples are dropped, and the end is trimmed to
 * the granule position of the last page.  Seeking bisects the file for the
 * last page that ends at least 80 ms + one maximal packet (120 ms) before the
 * target, decodes from the page after it and drops the samples up to the
 * target (the 80 ms are the pre-roll RFC 7845 asks for). */
#include <string.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include "codec_priv.h"
#include <opus_multistream.h>

#define OP_RATE      48000
#define OP_MAX_FRAME 5760                /* 120 ms at 48 kHz: the longest packet */
#define OP_PREROLL   3840                /* 80 ms */
#define OP_PAGE_MAX  (27 + 255 + 255 * 255)
#define OP_PKT_MAX   (256 * 1024)        /* audio packets are < 64 KiB; OpusTags is cut here */
#define OP_SCAN_BACK (1 << 20)           /* how far from the end to look for the last granule */

typedef struct {
    i64  off;           /* file offset of the page */
    int  len;           /* header + lacing + data */
    u8   flags;         /* 1 continued, 2 first, 4 last */
    i64  granule;       /* -1: no packet ends on this page */
    u32  serial;
    int  nseg;
    const u8 *lace;
    const u8 *data;
} op_page_t;

typedef struct {
    OpusMSDecoder *dec;
    int  ch;                    /* channels in the stream */
    int  family;
    int  pre_skip;
    u32  serial;
    i64  data_start;            /* offset of the first audio page */
    i64  end_granule;           /* granule of the last page, -1 unknown */

    /* the page being read */
    u8  *page;
    op_page_t pg;
    i64  next_off;              /* where the next page starts */
    int  seg;                   /* next lacing entry of pg */
    int  data_pos;              /* next data byte of pg */
    bool have_page;
    bool drop_partial;          /* skip the packet continued from before the seek */
    bool eos_page;              /* the page being read is the last of the stream */
    bool eos;                   /* ... and it has been read */

    /* the packet being assembled */
    u8  *pkt;
    int  pkt_len, pkt_cap;
    bool pkt_cut;               /* longer than OP_PKT_MAX */

    /* decoded audio waiting to be returned */
    i16 *pcm;                   /* OP_MAX_FRAME frames, 1 or 2 channels */
    float *fpcm;                /* OP_MAX_FRAME * ch, only for > 2 channels */
    int  pcm_len, pcm_pos;
    i64  gpos;                  /* granule (incl. pre-skip) of pcm[pcm_pos] */
    i64  discard_to;            /* drop everything before this granule */
} opus_st_t;

/* ---- Ogg pages ------------------------------------------------------------------ */
static u32 crc_table[256];

static void crc_init(void)
{
    if (crc_table[1])
        return;
    for (u32 i = 0; i < 256; i++) {
        u32 r = i << 24;
        for (int k = 0; k < 8; k++)
            r = (r & 0x80000000u) ? (r << 1) ^ 0x04C11DB7u : r << 1;
        crc_table[i] = r;
    }
}

static u32 page_crc(const u8 *p, int len)
{
    u32 c = 0;
    for (int i = 0; i < len; i++) {
        u8 b = (i >= 22 && i < 26) ? 0 : p[i];      /* the CRC field counts as zero */
        c = (c << 8) ^ crc_table[((c >> 24) & 0xFF) ^ b];
    }
    return c;
}

static i64 le64(const u8 *p) { return (i64)((u64)czc_le32(p) | ((u64)czc_le32(p + 4) << 32)); }

/* Read and check the page at off into s->page.  1: ok, 0: no valid page there,
 * <0: I/O error. */
static int read_page(cz_decoder_t *d, opus_st_t *s, i64 off, op_page_t *pg)
{
    u8 *p = s->page;
    if (czc_seek(&d->io, off) < 0)
        return 0;
    ssize_t r = czc_read(&d->io, p, 27);
    if (r < 0)
        return (int)r;
    if (r < 27 || memcmp(p, "OggS", 4) || p[4] != 0)
        return 0;
    int nseg = p[26];
    if (czc_read(&d->io, p + 27, (size_t)nseg) != nseg)
        return 0;
    int dlen = 0;
    for (int i = 0; i < nseg; i++)
        dlen += p[27 + i];
    if (czc_read(&d->io, p + 27 + nseg, (size_t)dlen) != dlen)
        return 0;
    int len = 27 + nseg + dlen;
    if (page_crc(p, len) != czc_le32(p + 22))
        return 0;
    pg->off = off;
    pg->len = len;
    pg->flags = p[5];
    pg->granule = le64(p + 6);
    pg->serial = czc_le32(p + 14);
    pg->nseg = nseg;
    pg->lace = p + 27;
    pg->data = p + 27 + nseg;
    return 1;
}

/* The first valid page of our stream at or after off and before off + span.
 * 1 found, 0 not, <0 error. */
static int find_page(cz_decoder_t *d, opus_st_t *s, i64 off, i64 span, op_page_t *pg)
{
    u8 buf[512];
    i64 end = off + span, size = czc_size(&d->io);
    if (end > size)
        end = size;
    while (off + 27 <= end) {
        if (czc_seek(&d->io, off) < 0)
            return 0;
        ssize_t n = czc_read(&d->io, buf, sizeof(buf));
        if (n < 0)
            return (int)n;
        if (n < 27)
            return 0;
        bool moved = false;
        for (int i = 0; i + 4 <= n && off + i < end; i++) {
            if (buf[i] != 'O' || memcmp(buf + i, "OggS", 4))
                continue;
            int r = read_page(d, s, off + i, pg);
            if (r < 0)
                return r;
            if (r == 0)
                continue;                       /* "OggS" inside data, or damage */
            if (pg->serial == s->serial)
                return 1;
            off += i + pg->len;                 /* another stream's page: skip it */
            moved = true;
            break;
        }
        if (!moved)
            off += n - 3;                       /* keep a pattern split by the boundary */
        czc_maybe_yield();
    }
    return 0;
}

/* ---- packets ---------------------------------------------------------------------- */
static void pkt_add(opus_st_t *s, const u8 *src, int n)
{
    if (s->pkt_len + n > OP_PKT_MAX) {
        s->pkt_cut = true;
        n = OP_PKT_MAX - s->pkt_len;
        if (n <= 0)
            return;
    }
    if (s->pkt_len + n > s->pkt_cap) {
        int cap = s->pkt_cap ? s->pkt_cap : 4096;
        while (cap < s->pkt_len + n)
            cap *= 2;
        if (cap > OP_PKT_MAX)
            cap = OP_PKT_MAX;
        u8 *np = realloc(s->pkt, (size_t)cap);
        if (!np) {
            s->pkt_cut = true;
            return;
        }
        s->pkt = np;
        s->pkt_cap = cap;
    }
    memcpy(s->pkt + s->pkt_len, src, (size_t)n);
    s->pkt_len += n;
}

/* The next whole packet of our stream into s->pkt / s->pkt_len.
 * 1 got one, 0 end of stream, <0 error.  *gran: the page granule if this packet
 * is the last one completed on its page, else -1. */
static int next_packet(cz_decoder_t *d, opus_st_t *s, i64 *gran)
{
    s->pkt_len = 0;
    s->pkt_cut = false;
    bool started = false;
    for (;;) {
        if (!s->have_page && s->eos_page)
            s->eos = true;
        if (s->eos)
            return 0;
        if (!s->have_page) {
            op_page_t pg;
            int r = read_page(d, s, s->next_off, &pg);
            if (r < 0)
                return r;
            if (r == 0) {
                /* damaged or missing page: look for the next good one */
                r = find_page(d, s, s->next_off + 1, 256 * 1024, &pg);
                if (r <= 0)
                    return r;
                s->pkt_len = 0;
                started = false;
                s->drop_partial = true;
            }
            s->next_off = pg.off + pg.len;
            if (pg.serial != s->serial)
                continue;                       /* another stream multiplexed in */
            s->pg = pg;
            s->eos_page = pg.flags & 4;         /* a chained file ends with its first link */
            s->seg = 0;
            s->data_pos = 0;
            s->have_page = true;
            if (!(pg.flags & 1)) {
                s->drop_partial = false;       /* the page begins a fresh packet */
                if (started) {                 /* a packet that never ended: drop it */
                    s->pkt_len = 0;
                    started = false;
                }
            }
        }
        op_page_t *pg = &s->pg;
        while (s->seg < pg->nseg) {
            int n = pg->lace[s->seg++];
            if (!s->drop_partial)
                pkt_add(s, pg->data + s->data_pos, n);
            s->data_pos += n;
            started = true;
            if (n < 255) {                     /* the packet ends here */
                bool last = true;
                for (int k = s->seg; k < pg->nseg; k++)
                    if (pg->lace[k] < 255) {
                        last = false;
                        break;
                    }
                *gran = last ? pg->granule : -1;
                if (s->seg >= pg->nseg)
                    s->have_page = false;
                if (s->drop_partial) {
                    s->drop_partial = false;
                    s->pkt_len = 0;
                    started = false;
                    continue;
                }
                return 1;
            }
        }
        s->have_page = false;                  /* the packet goes on in the next page */
    }
}

/* ---- headers --------------------------------------------------------------------- */
static void parse_tags(cz_decoder_t *d, const u8 *p, int len)
{
    if (len < 16 || memcmp(p, "OpusTags", 8))
        return;
    u32 vl = czc_le32(p + 8);
    if (vl > (u32)len - 16)
        return;
    int at = 12 + (int)vl;
    u32 n = czc_le32(p + at);
    at += 4;
    for (u32 i = 0; i < n && at + 4 <= len; i++) {
        u32 cl = czc_le32(p + at);
        at += 4;
        if (cl > (u32)(len - at))
            break;
        czc_vorbis_comment((const char *)p + at, cl, &d->info);
        at += (int)cl;
    }
}

/* the granule of the last page of our stream, or -1 */
static i64 last_granule(cz_decoder_t *d, opus_st_t *s)
{
    i64 size = czc_size(&d->io), best = -1;
    for (i64 span = 65536; span <= OP_SCAN_BACK; span *= 4) {
        i64 off = size - span;
        if (off < s->data_start)
            off = s->data_start;
        op_page_t pg;
        while (find_page(d, s, off, size - off, &pg) > 0) {
            if (pg.granule != -1)
                best = pg.granule;
            off = pg.off + pg.len;
        }
        if (best >= 0 || off <= s->data_start)
            break;
    }
    return best;
}

static void op_close(cz_decoder_t *d)
{
    opus_st_t *s = d->st;
    if (!s)
        return;
    if (s->dec)
        opus_multistream_decoder_destroy(s->dec);
    free(s->page);
    free(s->pkt);
    free(s->pcm);
    free(s->fpcm);
    free(s);
    d->st = NULL;
}

static int op_open(cz_decoder_t *d)
{
    crc_init();
    opus_st_t *s = calloc(1, sizeof(*s));
    if (!s)
        return -CZ_ENOMEM;
    d->st = s;
    s->page = malloc(OP_PAGE_MAX);
    s->pcm = malloc(OP_MAX_FRAME * 2 * sizeof(i16));
    if (!s->page || !s->pcm) {
        op_close(d);
        return -CZ_ENOMEM;
    }
    /* first page: the identification header, alone on a BOS page */
    op_page_t pg;
    int r = read_page(d, s, 0, &pg);
    if (r <= 0 || !(pg.flags & 2) || pg.nseg < 1 || pg.lace[0] < 19 || memcmp(pg.data, "OpusHead", 8)) {
        op_close(d);
        return r < 0 ? r : -CZ_EINVAL;
    }
    const u8 *h = pg.data;
    int hl = pg.lace[0];
    s->serial = pg.serial;
    s->ch = h[9];
    s->pre_skip = czc_le16(h + 10);
    int gain = (i16)czc_le16(h + 16);
    s->family = h[18];
    if ((h[8] & 0xF0) || s->ch < 1) {          /* major version 0 only */
        op_close(d);
        return -CZ_EINVAL;
    }
    int streams = 1, coupled = s->ch == 2;
    unsigned char map[255] = { 0, 1 };
    if (s->family == 0) {
        if (s->ch > 2) {
            op_close(d);
            return -CZ_EINVAL;
        }
    } else if (s->family == 1 && s->ch <= 8 && hl >= 21 + s->ch) {
        streams = h[19];
        coupled = h[20];
        memcpy(map, h + 21, (size_t)s->ch);
    } else {
        op_close(d);                           /* ambisonics, unknown mappings */
        return -CZ_EINVAL;
    }
    int err = 0;
    s->dec = opus_multistream_decoder_create(OP_RATE, s->ch, streams, coupled, map, &err);
    if (!s->dec || err != OPUS_OK) {
        op_close(d);
        return -CZ_EINVAL;
    }
    if (gain)
        opus_multistream_decoder_ctl(s->dec, OPUS_SET_GAIN(gain));
    if (s->ch > 2) {
        s->fpcm = malloc(OP_MAX_FRAME * (size_t)s->ch * sizeof(float));
        if (!s->fpcm) {
            op_close(d);
            return -CZ_ENOMEM;
        }
    }

    /* second packet: OpusTags (may span pages); audio starts on the page after it */
    s->next_off = pg.off + pg.len;
    s->data_start = 0;
    i64 g;
    r = next_packet(d, s, &g);
    if (r < 0) {
        op_close(d);
        return r;
    }
    if (r > 0)
        parse_tags(d, s->pkt, s->pkt_len);
    if (s->pkt_cap > 65536) {      /* tags with a picture: don't keep that much */
        free(s->pkt);
        s->pkt = NULL;
        s->pkt_cap = 0;
    }
    s->have_page = false;          /* audio begins on a fresh page (RFC 7845 5.2) */
    s->data_start = s->next_off;

    d->info.sample_rate = OP_RATE;
    d->info.channels = s->ch > 2 ? 2 : s->ch;
    s->end_granule = last_granule(d, s);
    if (s->end_granule > s->pre_skip) {
        d->info.total_frames = (u64)(s->end_granule - s->pre_skip);
        i64 bytes = czc_size(&d->io) - s->data_start;
        u64 ms = d->info.total_frames / 48;
        if (ms)
            d->bitrate_kbps = (u32)((u64)bytes * 8 / ms);
    }
    s->next_off = s->data_start;
    s->have_page = false;
    s->drop_partial = false;
    s->eos_page = s->eos = false;
    s->gpos = 0;
    s->discard_to = s->pre_skip;
    s->pcm_len = s->pcm_pos = 0;
    return 0;
}

/* ---- decoding --------------------------------------------------------------------- */
/* Vorbis channel order (RFC 7845 5.1.1.2): the weights of each channel in the left
 * and right output (x 1/256; centre and surrounds at -3 dB, LFE dropped). */
static const u16 mix_l[8][8] = {
    { 0 }, { 0 },
    { 256, 181, 0 },                               /* L C R */
    { 256, 0, 181, 0 },                            /* FL FR RL RR */
    { 256, 181, 0, 181, 0 },                       /* FL C FR RL RR */
    { 256, 181, 0, 181, 0, 0 },                    /* + LFE */
    { 256, 181, 0, 181, 0, 128, 0 },               /* FL C FR SL SR RC LFE */
    { 256, 181, 0, 181, 0, 181, 0, 0 },            /* FL C FR SL SR RL RR LFE */
};
static const u16 mix_r[8][8] = {
    { 0 }, { 0 },
    { 0, 181, 256 },
    { 0, 256, 0, 181 },
    { 0, 181, 256, 0, 181 },
    { 0, 181, 256, 0, 181, 0 },
    { 0, 181, 256, 0, 181, 128, 0 },
    { 0, 181, 256, 0, 181, 0, 181, 0 },
};

static void downmix(opus_st_t *s, int n)
{
    int c = s->ch;
    const u16 *wl = mix_l[c - 1], *wr = mix_r[c - 1];
    float sl = 0, sr = 0;
    for (int k = 0; k < c; k++) {
        sl += wl[k];
        sr += wr[k];
    }
    float gl = 32768.0f / sl, gr = 32768.0f / sr;
    for (int i = 0; i < n; i++) {
        const float *f = s->fpcm + i * c;
        float l = 0, r = 0;
        for (int k = 0; k < c; k++) {
            l += f[k] * wl[k];
            r += f[k] * wr[k];
        }
        i32 L = (i32)(l * gl), R = (i32)(r * gr);
        s->pcm[2 * i] = czc_sat16(L);
        s->pcm[2 * i + 1] = czc_sat16(R);
    }
}

/* decode the next packet into s->pcm; 1 ok, 0 end, <0 error */
static int decode_next(cz_decoder_t *d, opus_st_t *s)
{
    for (;;) {
        i64 gran;
        int r = next_packet(d, s, &gran);
        if (r <= 0)
            return r;
        if (s->pkt_cut || s->pkt_len == 0)
            continue;
        /* the packet's own length as the frame size: libopus puts 2 x frame
         * size samples on the stack, 46 KiB for the 120 ms maximum */
        int fs = opus_packet_get_nb_samples(s->pkt, s->pkt_len, OP_RATE);
        if (fs <= 0 || fs > OP_MAX_FRAME)
            fs = OP_MAX_FRAME;
        int n;
        if (s->ch > 2) {
            n = opus_multistream_decode_float(s->dec, s->pkt, s->pkt_len, s->fpcm, fs, 0);
            if (n > 0)
                downmix(s, n);
        } else {
            n = opus_multistream_decode(s->dec, s->pkt, s->pkt_len, s->pcm, fs, 0);
        }
        czc_maybe_yield();
        if (n <= 0)
            continue;                          /* a damaged packet: skip it */
        s->pcm_len = n;
        s->pcm_pos = 0;
        return 1;
    }
}

static int op_read(cz_decoder_t *d, i16 *out, int max_frames)
{
    opus_st_t *s = d->st;
    int och = d->info.channels, got = 0;
    while (got < max_frames) {
        if (s->pcm_pos >= s->pcm_len) {
            int r = decode_next(d, s);
            if (r < 0)
                return got ? got : r;
            if (r == 0)
                break;
        }
        int avail = s->pcm_len - s->pcm_pos;
        if (s->gpos < s->discard_to) {         /* pre-skip, or the pre-roll after a seek */
            i64 drop = s->discard_to - s->gpos;
            if (drop > avail)
                drop = avail;
            s->pcm_pos += (int)drop;
            s->gpos += drop;
            continue;
        }
        if (s->end_granule >= 0 && s->gpos + avail > s->end_granule) {
            avail = s->end_granule > s->gpos ? (int)(s->end_granule - s->gpos) : 0;
            if (avail == 0)
                break;                         /* the end trim */
        }
        int n = max_frames - got;
        if (n > avail)
            n = avail;
        memcpy(out + got * och, s->pcm + s->pcm_pos * och, (size_t)n * (size_t)och * sizeof(i16));
        s->pcm_pos += n;
        s->gpos += n;
        got += n;
    }
    return got;
}

/* ---- seeking ---------------------------------------------------------------------- */
/* Sum of the durations of the packets completed on pg, without the one continued
 * from the page before. */
static i64 page_samples(const op_page_t *pg, bool *ok)
{
    i64 sum = 0;
    int pos = 0, start = 0;
    bool skip = pg->flags & 1;
    *ok = true;
    for (int i = 0; i < pg->nseg; i++) {
        int n = pg->lace[i];
        pos += n;
        if (n < 255) {
            if (!skip) {
                int ns = opus_packet_get_nb_samples(pg->data + start, pos - start, OP_RATE);
                if (ns < 0)
                    *ok = false;
                else
                    sum += ns;
            }
            skip = false;
            start = pos;
        }
    }
    return sum;
}

static int op_seek(cz_decoder_t *d, u64 frame)
{
    opus_st_t *s = d->st;
    i64 target = (i64)frame + s->pre_skip;
    i64 want = target - OP_PREROLL - OP_MAX_FRAME;   /* a page ending at or before this */
    i64 resume = s->data_start, start_g = 0;         /* default: from the beginning */
    if (want > 0) {
        /* bisect for the last page with granule <= want */
        i64 lo = s->data_start, hi = czc_size(&d->io), best = -1;
        op_page_t pg;
        while (hi - lo > 16384) {
            i64 mid = lo + (hi - lo) / 2;
            int r = find_page(d, s, mid, hi - mid, &pg);
            if (r < 0)
                return r;
            while (r > 0 && pg.granule == -1 && pg.off < hi)    /* a page with no packet end */
                r = find_page(d, s, pg.off + pg.len, hi - pg.off - pg.len, &pg);
            if (r <= 0 || pg.off >= hi) {
                hi = mid;
                continue;
            }
            if (pg.granule <= want) {
                best = pg.off;
                lo = pg.off + pg.len;
            } else {
                hi = mid;
            }
        }
        /* linear walk over what is left */
        i64 off = best >= 0 ? best : s->data_start;
        while (find_page(d, s, off, czc_size(&d->io) - off, &pg) > 0) {
            if (pg.granule != -1 && pg.granule > want)
                break;
            if (pg.granule != -1)
                best = pg.off;
            off = pg.off + pg.len;
        }
        if (best >= 0 && read_page(d, s, best, &pg) > 0) {
            /* resume on the page after it: the first whole packet there starts at
             * that page's granule minus the samples of its whole packets */
            op_page_t q;
            i64 qoff = pg.off + pg.len;
            int r;
            while ((r = find_page(d, s, qoff, 256 * 1024, &q)) > 0 && q.granule == -1)
                qoff = q.off + q.len;
            bool ok = false;
            i64 sum = r > 0 ? page_samples(&q, &ok) : 0;
            if (r > 0 && ok && q.granule - sum <= target) {
                resume = q.off;
                start_g = q.granule - sum;
            }
        }
    }
    opus_multistream_decoder_ctl(s->dec, OPUS_RESET_STATE);
    s->next_off = resume;
    s->have_page = false;
    s->drop_partial = resume != s->data_start;      /* a page may begin with a tail */
    s->eos_page = s->eos = false;
    s->pcm_len = s->pcm_pos = 0;
    s->gpos = start_g;
    s->discard_to = target;
    return 0;
}

const czc_codec_t czc_codec_opus = {
    .name = "opus",
    .open = op_open,
    .read = op_read,
    .seek = op_seek,
    .close = op_close,
};
