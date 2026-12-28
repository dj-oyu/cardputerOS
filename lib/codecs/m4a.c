/* The containers of lib/codecs/aac.c and alac.c: MP4 (.m4a, .m4b, .mp4) for both,
 * ADTS (.aac) and, for ALAC, Apple's Core Audio Format (.caf).
 *
 * MP4 (ISO/IEC 14496-12/14): the boxes are read with seeks, never the whole
 * moov.  The first audio track with an 'mp4a' entry and an AAC
 * AudioSpecificConfig, or with an 'alac' entry, is played.  Its sample tables (stsz, stsc, stco/co64,
 * stts) stay in memory for seeking.  Gapless playback: the edit list (elst
 * media_time and duration, as ffmpeg writes it) or iTunes' iTunSMPB gives the
 * encoder delay and the length; without either the whole stream plays.
 * Tags: ilst ©nam / ©ART / aART / ©alb.  Fragmented files (moof) are refused.
 *
 * ADTS: a header in front of every frame.  The length is estimated from the
 * first frames (like an MP3 without a Xing header) and a seek lands near the
 * byte position, on a header the next header confirms.
 *
 * ALAC: every packet stands alone, so a seek needs no pre-roll, and the
 * length is the container's sum of packet durations.  A CAF file's packet
 * table is turned into the same tables as MP4's (one chunk with all packets). */
#include <string.h>
#include <stdlib.h>
#include "aac_priv.h"
#include "alac_priv.h"

#define MAX_SAMPLES  (8u << 20)          /* ~54 h at 44.1 kHz */
#define MAX_FRAME    (8192 * 2)          /* an AAC frame is at most 6144 bits per channel */

typedef struct { u32 first, count; } stsc_t;

typedef struct {
    czc_aac_t *aac;             /* one of the two */
    czc_alac_t *alac;
    u32  flen;                  /* samples in a packet (the last may be shorter) */
    u32  max_frame;             /* bytes in the largest packet */
    u64  dur;                   /* samples in the track by the container (ALAC) */
    bool adts;
    int  och;
    u8  *frame;                 /* max_frame + 8 */
    i16 *pcm;                   /* one decoded frame */
    int  pcm_len, pcm_pos;
    i64  gpos;                  /* sample position (incl. the delay) of pcm[pcm_pos] */
    i64  discard_to;            /* drop everything before this */
    i64  end;                   /* stop at this sample position, -1 none */
    u32  delay;                 /* encoder delay */

    /* MP4 */
    u32  nsamples, const_size, *sizes;
    u64 *chunk_off;
    u32  nchunks;
    stsc_t *stsc;
    u32  nstsc;
    u32  sample, chunk, in_chunk, stsc_i;
    u64  off;

    /* ADTS */
    i64  first_off;             /* the first header */
    i64  aoff;                  /* the next header */
    u32  avg_frame;             /* bytes, from the first frames */
} m4a_t;

/* ---- MP4 boxes ------------------------------------------------------------------ */
typedef struct {
    u32 type;
    i64 off, end;               /* payload [off, end) */
} box_t;

#define FOURCC(a, b, c, d) ((u32)(a) << 24 | (u32)(b) << 16 | (u32)(c) << 8 | (u32)(d))

static int next_box(czc_io_t *io, i64 at, i64 limit, box_t *bx)
{
    u8 h[16];
    if (at + 8 > limit || czc_seek(io, at) < 0 || czc_read(io, h, 8) != 8)
        return 0;
    u64 size = czc_be32(h);
    bx->type = czc_be32(h + 4);
    i64 hl = 8;
    if (size == 1) {
        if (czc_read(io, h + 8, 8) != 8)
            return 0;
        size = ((u64)czc_be32(h + 8) << 32) | czc_be32(h + 12);
        hl = 16;
    } else if (size == 0) {
        size = (u64)(limit - at);
    }
    if (size < (u64)hl || at + (i64)size > limit)
        return 0;
    bx->off = at + hl;
    bx->end = at + (i64)size;
    return 1;
}

/* the first child of type t inside [off, end) */
static int find_box(czc_io_t *io, i64 off, i64 end, u32 t, box_t *out)
{
    box_t b;
    for (i64 at = off; next_box(io, at, end, &b); at = b.end)
        if (b.type == t) {
            *out = b;
            return 1;
        }
    return 0;
}

static void *read_payload(czc_io_t *io, const box_t *b, i64 max)
{
    i64 n = b->end - b->off;
    if (n <= 0 || n > max)
        return NULL;
    u8 *p = malloc((size_t)n);
    if (p && (czc_seek(io, b->off) < 0 || czc_read(io, p, (size_t)n) != n)) {
        free(p);
        p = NULL;
    }
    return p;
}

/* MPEG-4 descriptor length (up to four 7-bit groups) */
static int desc_len(const u8 *p, int n, int *at)
{
    int len = 0;
    for (int i = 0; i < 4 && *at < n; i++) {
        u8 c = p[(*at)++];
        len = (len << 7) | (c & 0x7F);
        if (!(c & 0x80))
            break;
    }
    return len;
}

/* esds payload: the AudioSpecificConfig of an AAC stream */
static int esds_asc(const u8 *p, int n, const u8 **asc, int *asc_len, int *oti)
{
    int at = 4;                                /* version + flags */
    if (at >= n || p[at++] != 3)               /* ES_Descriptor */
        return 0;
    desc_len(p, n, &at);
    if (at + 3 > n)
        return 0;
    u8 flags = p[at + 2];
    at += 3;
    if (flags & 0x80)
        at += 2;                               /* dependsOn_ES_ID */
    if (flags & 0x40) {
        if (at >= n)
            return 0;
        at += 1 + p[at];                       /* URL */
    }
    if (flags & 0x20)
        at += 2;                               /* OCR_ES_Id */
    if (at >= n || p[at++] != 4)               /* DecoderConfigDescriptor */
        return 0;
    desc_len(p, n, &at);
    if (at + 13 > n)
        return 0;
    *oti = p[at];
    at += 13;
    *asc = NULL;
    *asc_len = 0;
    if (at < n && p[at] == 5) {                /* DecoderSpecificInfo */
        at++;
        int l = desc_len(p, n, &at);
        if (at + l <= n) {
            *asc = p + at;
            *asc_len = l;
        }
    }
    return 1;
}

static void ilst_text(cz_decoder_info_t *info, u32 type, const char *v, size_t len)
{
    switch (type) {
    case FOURCC(0xA9, 'n', 'a', 'm'):
        czc_set_text(info->title, sizeof(info->title), v, len);
        break;
    case FOURCC(0xA9, 'A', 'R', 'T'):
        czc_set_text(info->artist, sizeof(info->artist), v, len);
        break;
    case FOURCC('a', 'A', 'R', 'T'):
        if (!info->artist[0])
            czc_set_text(info->artist, sizeof(info->artist), v, len);
        break;
    case FOURCC(0xA9, 'a', 'l', 'b'):
        czc_set_text(info->album, sizeof(info->album), v, len);
        break;
    }
}

/* udta/meta/ilst: tags, and iTunSMPB (delay, length) */
static void read_ilst(czc_io_t *io, const box_t *meta, cz_decoder_info_t *info, u32 *smpb_delay, u64 *smpb_len)
{
    box_t ilst, item, d;
    if (!find_box(io, meta->off + 4, meta->end, FOURCC('i', 'l', 's', 't'), &ilst))
        return;
    for (i64 at = ilst.off; next_box(io, at, ilst.end, &item); at = item.end) {
        if (item.type == FOURCC('-', '-', '-', '-')) {
            box_t nm;
            char name[16] = { 0 };
            if (!find_box(io, item.off, item.end, FOURCC('n', 'a', 'm', 'e'), &nm) ||
                nm.end - nm.off - 4 != 8 || czc_seek(io, nm.off + 4) < 0 || czc_read(io, name, 8) != 8 ||
                memcmp(name, "iTunSMPB", 8) || !find_box(io, item.off, item.end, FOURCC('d', 'a', 't', 'a'), &d))
                continue;
            char v[128] = { 0 };
            i64 n = d.end - d.off - 8;
            if (n <= 0 || n >= (i64)sizeof(v) || czc_seek(io, d.off + 8) < 0 || czc_read(io, v, (size_t)n) != n)
                continue;
            /* " 00000000 00000840 000001CA 00000000003F31F6 ..." */
            u64 f[4] = { 0 };
            const char *s = v;
            for (int i = 0; i < 4; i++) {
                while (*s == ' ')
                    s++;
                for (; (*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'f'); s++)
                    f[i] = f[i] * 16 + (u64)(*s <= '9' ? *s - '0' : (*s | 32) - 'a' + 10);
            }
            if (f[3]) {
                *smpb_delay = (u32)f[1];
                *smpb_len = f[3];
            }
            continue;
        }
        if (!find_box(io, item.off, item.end, FOURCC('d', 'a', 't', 'a'), &d))
            continue;
        char v[160];
        i64 n = d.end - d.off - 8;
        if (n <= 0)
            continue;
        if (n > (i64)sizeof(v))
            n = sizeof(v);
        if (czc_seek(io, d.off + 8) < 0 || czc_read(io, v, (size_t)n) != n)
            continue;
        ilst_text(info, item.type, v, (size_t)n);
    }
}

static void free_tables(m4a_t *m)
{
    free(m->sizes);
    free(m->chunk_off);
    free(m->stsc);
    m->sizes = NULL;
    m->chunk_off = NULL;
    m->stsc = NULL;
}

/* the codec's configuration from a sample entry */
typedef struct {
    bool alac;
    czc_aac_cfg_t aac;
    czc_alac_cfg_t al;
} cfg_t;

/* the esds box of an 'mp4a' sample entry */
static int read_aac_entry(czc_io_t *io, i64 off, i64 end, u32 timescale, int entry_ch, czc_aac_cfg_t *cfg)
{
    box_t esds;
    if (!find_box(io, off, end, FOURCC('e', 's', 'd', 's'), &esds))
        return 0;
    u8 *e = read_payload(io, &esds, 4096);
    if (!e)
        return 0;
    const u8 *asc;
    int asc_len, oti;
    int ok = esds_asc(e, (int)(esds.end - esds.off), &asc, &asc_len, &oti);
    if (ok && asc && asc_len >= 2 && (oti == 0x40 || oti == 0x66 || oti == 0x67 || oti == 0x68)) {
        ok = czc_aac_parse_asc(asc, asc_len, cfg) == 0;
    } else if (ok && oti == 0x67) {            /* MPEG-2 AAC LC without a config */
        memset(cfg, 0, sizeof(*cfg));
        cfg->aot = 2;
        cfg->rate = (int)timescale;
        cfg->sf_index = -1;
        for (int i = 0; i < 13; i++)
            if (czc_aac_rate(i) == cfg->rate)
                cfg->sf_index = i;
        cfg->channels = entry_ch;
        cfg->channel_config = entry_ch;
        ok = cfg->sf_index >= 0 && entry_ch >= 1 && entry_ch <= 2;
    } else {
        ok = 0;
    }
    free(e);
    return ok;
}

/* the 'alac' box (magic cookie) of an 'alac' sample entry; QuickTime files wrap it in 'wave' */
static int read_alac_entry(czc_io_t *io, i64 off, i64 end, czc_alac_cfg_t *al)
{
    box_t b;
    if (!find_box(io, off, end, FOURCC('a', 'l', 'a', 'c'), &b)) {
        if (!find_box(io, off, end, FOURCC('w', 'a', 'v', 'e'), &b) ||
            !find_box(io, b.off, b.end, FOURCC('a', 'l', 'a', 'c'), &b))
            return 0;
    }
    u8 *c = read_payload(io, &b, 4096);
    int ok = c && b.end - b.off >= 28 && czc_alac_parse_cookie(c + 4, (int)(b.end - b.off) - 4, al) == 0;
    free(c);
    return ok;
}

/* the track's length: the sum of the sample durations (stts) */
static u64 read_stts(czc_io_t *io, const box_t *stbl)
{
    box_t b;
    u8 h[8];
    u64 sum = 0;
    if (!find_box(io, stbl->off, stbl->end, FOURCC('s', 't', 't', 's'), &b) || czc_seek(io, b.off) < 0 ||
        czc_read(io, h, 8) != 8)
        return 0;
    u32 n = czc_be32(h + 4);
    for (u32 i = 0; i < n && czc_tell(io) + 8 <= b.end && czc_read(io, h, 8) == 8; i++) {
        sum += (u64)czc_be32(h) * czc_be32(h + 4);
        if ((i & 1023) == 1023)
            czc_maybe_yield();
    }
    return sum;
}

/* the sample tables of a trak; 1 = an AAC or ALAC audio track (cf filled) */
static int read_trak(czc_io_t *io, const box_t *trak, m4a_t *m, cfg_t *cf, u32 *timescale,
                     u64 *media_len, i64 *elst_skip, u64 *elst_len)
{
    box_t mdia, hdlr, mdhd, minf, stbl, stsd, b;
    u8 h[32];
    if (!find_box(io, trak->off, trak->end, FOURCC('m', 'd', 'i', 'a'), &mdia) ||
        !find_box(io, mdia.off, mdia.end, FOURCC('h', 'd', 'l', 'r'), &hdlr) ||
        czc_seek(io, hdlr.off + 8) < 0 || czc_read(io, h, 4) != 4 || czc_be32(h) != FOURCC('s', 'o', 'u', 'n'))
        return 0;
    if (!find_box(io, mdia.off, mdia.end, FOURCC('m', 'd', 'h', 'd'), &mdhd) || czc_seek(io, mdhd.off) < 0 ||
        czc_read(io, h, 32) < 24)
        return 0;
    if (h[0] == 1) {
        *timescale = czc_be32(h + 20);
        *media_len = ((u64)czc_be32(h + 24) << 32) | czc_be32(h + 28);
    } else {
        *timescale = czc_be32(h + 12);
        *media_len = czc_be32(h + 16);
    }
    if (!find_box(io, mdia.off, mdia.end, FOURCC('m', 'i', 'n', 'f'), &minf) ||
        !find_box(io, minf.off, minf.end, FOURCC('s', 't', 'b', 'l'), &stbl) ||
        !find_box(io, stbl.off, stbl.end, FOURCC('s', 't', 's', 'd'), &stsd))
        return 0;
    /* stsd: version/flags, count, then the first sample entry */
    box_t ent;
    if (!next_box(io, stsd.off + 8, stsd.end, &ent) ||
        (ent.type != FOURCC('m', 'p', '4', 'a') && ent.type != FOURCC('a', 'l', 'a', 'c')))
        return 0;
    if (czc_seek(io, ent.off) < 0 || czc_read(io, h, 28) != 28)
        return 0;
    int ver = czc_be16(h + 8), entry_ch = czc_be16(h + 16);
    i64 kids = ent.off + 28 + (ver == 1 ? 16 : ver == 2 ? 36 : 0);
    cf->alac = ent.type == FOURCC('a', 'l', 'a', 'c');
    if (cf->alac ? !read_alac_entry(io, kids, ent.end, &cf->al)
                 : !read_aac_entry(io, kids, ent.end, *timescale, entry_ch, &cf->aac))
        return 0;
    if (cf->alac)
        m->dur = read_stts(io, &stbl);

    /* sample tables */
    if (!find_box(io, stbl.off, stbl.end, FOURCC('s', 't', 's', 'z'), &b) || czc_seek(io, b.off) < 0 ||
        czc_read(io, h, 12) != 12)
        return 0;
    m->const_size = czc_be32(h + 4);
    m->nsamples = czc_be32(h + 8);
    if (!m->nsamples || m->nsamples > MAX_SAMPLES)
        return 0;
    if (!m->const_size) {
        if (b.end - b.off < 12 + 4 * (i64)m->nsamples)
            return 0;
        m->sizes = malloc(4 * (size_t)m->nsamples);
        if (!m->sizes || czc_read(io, m->sizes, 4 * (size_t)m->nsamples) != 4 * (i64)m->nsamples)
            return -CZ_ENOMEM;
        for (u32 i = 0; i < m->nsamples; i++)
            m->sizes[i] = czc_be32((const u8 *)&m->sizes[i]);
    }
    bool co64 = false;
    if (!find_box(io, stbl.off, stbl.end, FOURCC('s', 't', 'c', 'o'), &b)) {
        if (!find_box(io, stbl.off, stbl.end, FOURCC('c', 'o', '6', '4'), &b))
            return 0;
        co64 = true;
    }
    if (czc_seek(io, b.off) < 0 || czc_read(io, h, 8) != 8)
        return 0;
    m->nchunks = czc_be32(h + 4);
    int w = co64 ? 8 : 4;
    if (!m->nchunks || m->nchunks > MAX_SAMPLES || b.end - b.off < 8 + w * (i64)m->nchunks)
        return 0;
    m->chunk_off = malloc(8 * (size_t)m->nchunks);
    u8 *raw = malloc((size_t)w * m->nchunks);
    if (!m->chunk_off || !raw || czc_read(io, raw, (size_t)w * m->nchunks) != w * (i64)m->nchunks) {
        free(raw);
        return -CZ_ENOMEM;
    }
    for (u32 i = 0; i < m->nchunks; i++)
        m->chunk_off[i] = co64 ? ((u64)czc_be32(raw + 8 * i) << 32) | czc_be32(raw + 8 * i + 4) : czc_be32(raw + 4 * i);
    free(raw);
    if (!find_box(io, stbl.off, stbl.end, FOURCC('s', 't', 's', 'c'), &b) || czc_seek(io, b.off) < 0 ||
        czc_read(io, h, 8) != 8)
        return 0;
    m->nstsc = czc_be32(h + 4);
    if (!m->nstsc || m->nstsc > m->nchunks || b.end - b.off < 8 + 12 * (i64)m->nstsc)
        return 0;
    m->stsc = malloc(sizeof(stsc_t) * m->nstsc);
    if (!m->stsc)
        return -CZ_ENOMEM;
    for (u32 i = 0; i < m->nstsc; i++) {
        if (czc_read(io, h, 12) != 12)
            return 0;
        m->stsc[i].first = czc_be32(h) - 1;
        m->stsc[i].count = czc_be32(h + 4);
        if (!m->stsc[i].count || m->stsc[i].first >= m->nchunks || (i && m->stsc[i].first <= m->stsc[i - 1].first))
            return 0;
    }
    if (m->stsc[0].first != 0)
        return 0;

    /* edit list: the encoder delay and the length */
    box_t edts, elst;
    if (find_box(io, trak->off, trak->end, FOURCC('e', 'd', 't', 's'), &edts) &&
        find_box(io, edts.off, edts.end, FOURCC('e', 'l', 's', 't'), &elst) && czc_seek(io, elst.off) == 0 &&
        czc_read(io, h, 28) >= 20) {
        u32 n = czc_be32(h + 4);
        if (n == 1 && h[0] == 0) {
            *elst_len = czc_be32(h + 8);
            *elst_skip = (i32)czc_be32(h + 12);
        } else if (n == 1 && h[0] == 1) {
            *elst_len = ((u64)czc_be32(h + 8) << 32) | czc_be32(h + 12);
            *elst_skip = (i64)(((u64)czc_be32(h + 16) << 32) | czc_be32(h + 20));
        }
    }
    return 1;
}

/* position the sample iterator on sample s */
static void mp4_goto(m4a_t *m, u32 s)
{
    u32 base = 0;                              /* the first sample of the current stsc run */
    for (u32 i = 0; i < m->nstsc; i++) {
        u32 c0 = m->stsc[i].first, c1 = i + 1 < m->nstsc ? m->stsc[i + 1].first : m->nchunks;
        u64 run = (u64)(c1 - c0) * m->stsc[i].count;
        if (s < base + run || i + 1 == m->nstsc) {
            u32 k = s - base;
            m->stsc_i = i;
            m->chunk = c0 + k / m->stsc[i].count;
            m->in_chunk = k % m->stsc[i].count;
            m->sample = s;
            if (m->chunk >= m->nchunks) {
                m->sample = m->nsamples;
                return;
            }
            m->off = m->chunk_off[m->chunk];
            for (u32 j = s - m->in_chunk; j < s; j++)
                m->off += m->sizes ? m->sizes[j] : m->const_size;
            return;
        }
        base += (u32)run;
    }
}

/* read the next MP4 sample into m->frame; its length, 0 at the end, <0 error */
static int mp4_next(cz_decoder_t *d, m4a_t *m)
{
    if (m->sample >= m->nsamples || m->chunk >= m->nchunks)
        return 0;
    u32 size = m->sizes ? m->sizes[m->sample] : m->const_size;
    int got = 0;
    if (size > 0 && size <= m->max_frame) {
        if (czc_seek(&d->io, (i64)m->off) < 0)
            return 0;
        ssize_t r = czc_read(&d->io, m->frame, size);
        if (r < 0)
            return (int)r;
        got = (int)r;
        if (got < (int)size)
            return 0;                          /* cut short */
    }
    m->off += size;
    m->sample++;
    if (++m->in_chunk >= m->stsc[m->stsc_i].count) {
        m->in_chunk = 0;
        m->chunk++;
        if (m->stsc_i + 1 < m->nstsc && m->chunk >= m->stsc[m->stsc_i + 1].first)
            m->stsc_i++;
        if (m->chunk < m->nchunks)
            m->off = m->chunk_off[m->chunk];
    }
    return got ? got : -CZ_EIO;                /* an empty or huge sample: a lost frame */
}

/* ---- ADTS -------------------------------------------------------------------------- */
typedef struct {
    int len, hlen, sf_index, chcfg, profile, blocks;
} adts_t;

static bool adts_header(const u8 *h, adts_t *a)
{
    if (h[0] != 0xFF || (h[1] & 0xF6) != 0xF0)
        return false;
    a->hlen = (h[1] & 1) ? 7 : 9;
    a->profile = h[2] >> 6;
    a->sf_index = (h[2] >> 2) & 15;
    a->chcfg = ((h[2] & 1) << 2) | (h[3] >> 6);
    a->len = ((h[3] & 3) << 11) | (h[4] << 3) | (h[5] >> 5);
    a->blocks = (h[6] & 3) + 1;
    return a->sf_index <= 12 && a->len > a->hlen && a->len <= MAX_FRAME;
}

/* a header at off that the next header confirms (or the file end) */
static bool adts_at(czc_io_t *io, i64 off, adts_t *a)
{
    u8 h[9];
    adts_t b;
    if (czc_seek(io, off) < 0 || czc_read(io, h, 7) != 7 || !adts_header(h, a))
        return false;
    if (off + a->len >= czc_size(io))
        return off + a->len == czc_size(io);
    return czc_seek(io, off + a->len) == 0 && czc_read(io, h, 7) == 7 && adts_header(h, &b) &&
           b.sf_index == a->sf_index && b.chcfg == a->chcfg;
}

static i64 adts_sync(czc_io_t *io, i64 off, i64 span, adts_t *a)
{
    u8 buf[512];
    i64 end = off + span;
    while (off < end) {
        if (czc_seek(io, off) < 0)
            return -1;
        ssize_t n = czc_read(io, buf, sizeof(buf));
        if (n < 2)
            return -1;
        for (int i = 0; i + 1 < n; i++)
            if (buf[i] == 0xFF && (buf[i + 1] & 0xF6) == 0xF0 && adts_at(io, off + i, a))
                return off + i;
        off += n - 1;
        czc_maybe_yield();
    }
    return -1;
}

static int adts_next(cz_decoder_t *d, m4a_t *m)
{
    adts_t a;
    u8 h[9];
    for (int tries = 0; tries < 2; tries++) {
        if (czc_seek(&d->io, m->aoff) < 0 || czc_read(&d->io, h, 9) < 7)
            return 0;
        if (adts_header(h, &a))
            break;
        i64 s = adts_sync(&d->io, m->aoff + 1, 64 * 1024, &a);   /* lost sync */
        if (s < 0)
            return 0;
        m->aoff = s;
    }
    if (!adts_header(h, &a))
        return 0;
    int body = a.len - a.hlen;
    if (czc_seek(&d->io, m->aoff + a.hlen) < 0)
        return 0;
    ssize_t r = czc_read(&d->io, m->frame, (size_t)body);
    m->aoff += a.len;
    if (r < body)
        return r < 0 ? (int)r : 0;
    return a.blocks == 1 ? body : -CZ_EIO;     /* several blocks per frame: not decoded */
}

/* ---- the codec ---------------------------------------------------------------------- */
static void m4a_close(cz_decoder_t *d)
{
    m4a_t *m = d->st;
    if (!m)
        return;
    if (m->aac)
        czc_aac_free(m->aac);
    czc_alac_free(m->alac);
    free_tables(m);
    free(m->frame);
    free(m->pcm);
    free(m);
    d->st = NULL;
}

static int start(cz_decoder_t *d, m4a_t *m, const cfg_t *cf)
{
    if (cf->alac) {
        m->alac = czc_alac_new(&cf->al);
        m->flen = cf->al.frame_len;
        m->max_frame = czc_alac_max_packet(&cf->al);
        m->och = m->alac ? czc_alac_out_channels(m->alac) : 0;
        d->info.sample_rate = cf->al.rate;
        strlcpy(d->name, "alac", sizeof(d->name));
    } else {
        m->aac = czc_aac_new(&cf->aac);
        m->flen = CZC_AAC_FRAME;
        m->max_frame = MAX_FRAME;
        m->och = m->aac ? czc_aac_out_channels(m->aac) : 0;
        d->info.sample_rate = (u32)cf->aac.rate;
    }
    m->frame = calloc(1, m->max_frame + 8);
    m->pcm = malloc((size_t)m->flen * 2 * sizeof(i16));
    if ((!m->aac && !m->alac) || !m->frame || !m->pcm)
        return -CZ_ENOMEM;
    d->info.channels = m->och;
    return 0;
}

static void set_bitrate(cz_decoder_t *d, const m4a_t *m)
{
    if (!d->info.total_frames)
        return;
    u64 bytes = (u64)m->const_size * m->nsamples;
    if (m->sizes)
        for (u32 i = 0; i < m->nsamples; i++)
            bytes += m->sizes[i];
    d->bitrate_kbps = (u32)(bytes * 8 * d->info.sample_rate / d->info.total_frames / 1000);
}

static int mp4_open(cz_decoder_t *d)
{
    m4a_t *m = calloc(1, sizeof(*m));
    if (!m)
        return -CZ_ENOMEM;
    d->st = m;
    czc_io_t *io = &d->io;
    i64 size = czc_size(io);
    box_t top, moov = { 0 }, b;
    bool have_moov = false;
    for (i64 at = 0; next_box(io, at, size, &top); at = top.end) {
        if (top.type == FOURCC('m', 'o', 'o', 'v')) {
            moov = top;
            have_moov = true;
        } else if (top.type == FOURCC('m', 'o', 'o', 'f')) {
            m4a_close(d);
            return -CZ_ENOSYS;                 /* fragmented */
        }
    }
    if (!have_moov) {
        m4a_close(d);
        return -CZ_EINVAL;
    }
    u32 movie_scale = 0;
    if (find_box(io, moov.off, moov.end, FOURCC('m', 'v', 'h', 'd'), &b)) {
        u8 h[24];
        if (czc_seek(io, b.off) == 0 && czc_read(io, h, 24) == 24)
            movie_scale = czc_be32(h + (h[0] == 1 ? 20 : 12));
    }
    cfg_t cf;
    u32 timescale = 0;
    u64 media_len = 0, elst_len = 0;
    i64 elst_skip = -1;
    int found = 0;
    for (i64 at = moov.off; !found && next_box(io, at, moov.end, &b); at = b.end) {
        if (b.type != FOURCC('t', 'r', 'a', 'k'))
            continue;
        found = read_trak(io, &b, m, &cf, &timescale, &media_len, &elst_skip, &elst_len);
        if (found <= 0) {
            free_tables(m);
            if (found < 0) {
                m4a_close(d);
                return found;
            }
        }
    }
    if (!found) {
        m4a_close(d);
        return -CZ_EINVAL;
    }
    /* tags */
    u32 smpb_delay = 0;
    u64 smpb_len = 0;
    box_t udta, meta;
    if (find_box(io, moov.off, moov.end, FOURCC('u', 'd', 't', 'a'), &udta) &&
        find_box(io, udta.off, udta.end, FOURCC('m', 'e', 't', 'a'), &meta))
        read_ilst(io, &meta, &d->info, &smpb_delay, &smpb_len);
    int r = start(d, m, &cf);
    if (r < 0) {
        m4a_close(d);
        return r;
    }
    /* timing, in samples of the core rate (the media timescale is the sample rate
     * of the track, which for HE-AAC may be twice the core's) */
    const u32 rate = d->info.sample_rate;
    u64 total = (u64)m->nsamples * m->flen;
    double tsc = timescale ? (double)rate / timescale : 1;
    if (cf.alac && m->dur) {                   /* the last packet is short */
        u64 dur = timescale == rate ? m->dur : (u64)((double)m->dur * tsc + 0.5);
        total = CZ_MIN(total, dur);
    }
    m->end = -1;
    if (elst_skip >= 0 && movie_scale) {
        m->delay = (u32)((double)elst_skip * tsc + 0.5);
        u64 len = (u64)((double)elst_len * rate / movie_scale + 0.5);
        /* ALAC has no padding: the edit list only matters where it cuts more
         * than the rounding to the movie's time scale (often milliseconds) */
        if (cf.alac && len + m->delay + rate / movie_scale + 1 >= total)
            len = 0;
        if (len && m->delay + len <= total + m->flen)
            m->end = (i64)(m->delay + len);
    } else if (smpb_len && !cf.alac) {
        m->delay = smpb_delay;
        m->end = (i64)(smpb_delay + smpb_len);
    }
    if (m->end > (i64)total || (cf.alac && m->end < 0))
        m->end = (i64)total;
    i64 len = (m->end >= 0 ? m->end : (i64)total) - m->delay;
    d->info.total_frames = len > 0 ? (u64)len : 0;
    set_bitrate(d, m);
    (void)media_len;
    mp4_goto(m, 0);
    m->gpos = 0;
    m->discard_to = m->delay;
    return 0;
}

static int adts_open(cz_decoder_t *d)
{
    m4a_t *m = calloc(1, sizeof(*m));
    if (!m)
        return -CZ_ENOMEM;
    d->st = m;
    m->adts = true;
    adts_t a;
    i64 first = adts_sync(&d->io, 0, 64 * 1024, &a);
    if (first < 0 || a.profile != 1) {         /* profile 1: AAC LC */
        m4a_close(d);
        return first < 0 ? -CZ_EINVAL : -CZ_ENOSYS;
    }
    cfg_t cf = { .aac = { .aot = 2, .sf_index = a.sf_index, .rate = czc_aac_rate(a.sf_index),
                          .channel_config = a.chcfg, .channels = a.chcfg ? (a.chcfg == 7 ? 8 : a.chcfg) : 2 } };
    int r = start(d, m, &cf);
    if (r < 0) {
        m4a_close(d);
        return r;
    }
    /* the average frame size of the first 64 frames: the length estimate */
    i64 off = first, n = 0;
    adts_t f;
    while (n < 64 && adts_at(&d->io, off, &f)) {
        off += f.len;
        n++;
    }
    m->first_off = first;
    m->avg_frame = n ? (u32)((off - first) / n) : 0;
    if (m->avg_frame) {
        u64 frames = (u64)(czc_size(&d->io) - first) / m->avg_frame;
        d->info.total_frames = frames * CZC_AAC_FRAME;
        d->bitrate_kbps = (u32)((u64)m->avg_frame * 8 * (u64)cf.aac.rate / CZC_AAC_FRAME / 1000);
    }
    m->aoff = first;
    m->end = -1;
    return 0;
}

/* ---- CAF -------------------------------------------------------------------------- */
static u64 be64(const u8 *p) { return (u64)czc_be32(p) << 32 | czc_be32(p + 4); }

/* the packet table: 24 bytes, then one 7-bit coded size per packet */
static int caf_packets(const u8 *t, i64 len, m4a_t *m)
{
    u64 n = be64(t);
    m->dur = be64(t + 8);                      /* valid frames, without priming and remainder */
    m->delay = czc_be32(t + 16);
    if (!n || n > MAX_SAMPLES || m->delay > 1u << 20 || m->dur > 1ull << 40)
        return -CZ_EINVAL;
    m->sizes = malloc(4 * (size_t)n);
    if (!m->sizes)
        return -CZ_ENOMEM;
    i64 at = 24;
    for (u64 i = 0; i < n; i++) {
        u32 v = 0;
        u8 c;
        do {
            if (at >= len)
                return -CZ_EINVAL;
            c = t[at++];
            v = v << 7 | (c & 0x7F);
        } while (c & 0x80);
        m->sizes[i] = v;
    }
    m->nsamples = (u32)n;
    return 0;
}

static void caf_info(cz_decoder_info_t *info, const char *p, i64 len)
{
    const char *end = p + len;
    p += 4;                                    /* count; then "key\0value\0" pairs */
    while (p < end) {
        size_t kl = strnlen(p, (size_t)(end - p));
        const char *v = p + kl + 1;
        if (v >= end)
            break;
        size_t vl = strnlen(v, (size_t)(end - v));
        if (!strncmp(p, "title", kl + 1))
            czc_set_text(info->title, sizeof(info->title), v, vl);
        else if (!strncmp(p, "artist", kl + 1))
            czc_set_text(info->artist, sizeof(info->artist), v, vl);
        else if (!strncmp(p, "album", kl + 1))
            czc_set_text(info->album, sizeof(info->album), v, vl);
        p = v + vl + 1;
    }
}

static int caf_parse(cz_decoder_t *d, m4a_t *m)
{
    czc_io_t *io = &d->io;
    const i64 size = czc_size(io);
    i64 data = -1;
    bool alac = false;
    cfg_t cf = { .alac = true };
    int cookie = -CZ_EINVAL;
    u8 h[32];
    for (i64 at = 8; at + 12 <= size;) {
        if (czc_seek(io, at) < 0 || czc_read(io, h, 12) != 12)
            break;
        i64 len = (i64)be64(h + 4), off = at + 12;
        u32 type = czc_be32(h);
        if (type == FOURCC('d', 'a', 't', 'a')) {
            data = off + 4;                    /* after the edit count */
            if (len == -1)
                break;                         /* up to the end of the file */
        }
        if (len < 0 || len > size - off)
            len = size - off;                  /* cut short: play what is there */
        box_t b = { type, off, off + len };
        if (type == FOURCC('d', 'e', 's', 'c') && len >= 32 && czc_read(io, h, 32) == 32) {
            alac = czc_be32(h + 8) == FOURCC('a', 'l', 'a', 'c');
            if (!alac)
                return -CZ_ENOSYS;
        } else if (type == FOURCC('k', 'u', 'k', 'i') || type == FOURCC('p', 'a', 'k', 't') ||
                   type == FOURCC('i', 'n', 'f', 'o')) {
            u8 *p = read_payload(io, &b, type == FOURCC('p', 'a', 'k', 't') ? 32 << 20 : 65536);
            int r = 0;
            if (p && type == FOURCC('k', 'u', 'k', 'i'))
                cookie = czc_alac_parse_cookie(p, (int)len, &cf.al);
            else if (p && type == FOURCC('p', 'a', 'k', 't') && len >= 24 && !m->sizes)
                r = caf_packets(p, len, m);
            else if (p && type == FOURCC('i', 'n', 'f', 'o') && len > 4)
                caf_info(&d->info, (const char *)p, len);
            free(p);
            if (r < 0)
                return r;
        }
        at = off + len;
    }
    if (!alac || cookie < 0 || !m->nsamples || data < 0)
        return cookie == -CZ_ENOSYS ? cookie : -CZ_EINVAL;
    m->chunk_off = malloc(8);
    m->stsc = malloc(sizeof(stsc_t));
    if (!m->chunk_off || !m->stsc)
        return -CZ_ENOMEM;
    m->nchunks = m->nstsc = 1;
    m->chunk_off[0] = (u64)data;
    m->stsc[0] = (stsc_t){ 0, m->nsamples };
    int r = start(d, m, &cf);
    if (r < 0)
        return r;
    i64 total = (i64)m->nsamples * m->flen;
    m->end = m->dur ? CZ_MIN(total, (i64)(m->delay + m->dur)) : total;
    d->info.total_frames = m->end > m->delay ? (u64)(m->end - m->delay) : 0;
    set_bitrate(d, m);
    mp4_goto(m, 0);
    m->discard_to = m->delay;
    return 0;
}

static int caf_open(cz_decoder_t *d)
{
    m4a_t *m = calloc(1, sizeof(*m));
    if (!m)
        return -CZ_ENOMEM;
    d->st = m;
    int r = caf_parse(d, m);
    if (r < 0)
        m4a_close(d);
    return r;
}

static int m4a_read(cz_decoder_t *d, i16 *out, int max_frames)
{
    m4a_t *m = d->st;
    int och = m->och, got = 0;
    while (got < max_frames) {
        if (m->pcm_pos >= m->pcm_len) {
            int n = m->adts ? adts_next(d, m) : mp4_next(d, m);
            if (n == 0)
                break;
            if (n < 0 && n != -CZ_EIO)
                return got ? got : n;
            m->pcm_len = (int)m->flen;
            if (m->alac && n > 0) {
                n = czc_alac_decode(m->alac, m->frame, n, m->pcm);
                if (n > 0 && m->sample >= m->nsamples)
                    m->pcm_len = n;                            /* the last packet */
                else if (n > 0 && n < m->pcm_len)              /* a short one before the end: keep the time */
                    memset(m->pcm + n * och, 0, (size_t)(m->pcm_len - n) * (size_t)och * sizeof(i16));
            } else if (n > 0) {
                czc_aac_decode(m->aac, m->frame, n, m->pcm);   /* a damaged frame: silence */
            }
            if (n <= 0)
                memset(m->pcm, 0, (size_t)m->pcm_len * (size_t)och * sizeof(i16));
            m->pcm_pos = 0;
            czc_maybe_yield();
        }
        int avail = m->pcm_len - m->pcm_pos;
        if (m->gpos < m->discard_to) {
            i64 drop = m->discard_to - m->gpos;
            if (drop > avail)
                drop = avail;
            m->pcm_pos += (int)drop;
            m->gpos += drop;
            continue;
        }
        if (m->end >= 0 && m->gpos + avail > m->end) {
            avail = m->end > m->gpos ? (int)(m->end - m->gpos) : 0;
            if (!avail)
                break;
        }
        int n = max_frames - got;
        if (n > avail)
            n = avail;
        memcpy(out + got * och, m->pcm + m->pcm_pos * och, (size_t)n * (size_t)och * sizeof(i16));
        m->pcm_pos += n;
        m->gpos += n;
        got += n;
    }
    return got;
}

static int m4a_seek(cz_decoder_t *d, u64 frame)
{
    m4a_t *m = d->st;
    i64 target = (i64)frame + m->delay;
    i64 f = target / m->flen;
    i64 from = f > 0 && m->aac ? f - 1 : f;    /* AAC: one frame of pre-roll for the overlap */
    if (m->aac)
        czc_aac_reset(m->aac);
    m->pcm_len = m->pcm_pos = 0;
    if (m->adts) {
        if (!m->avg_frame)
            return -CZ_EINVAL;
        adts_t a;
        i64 off = m->first_off + from * (i64)m->avg_frame;
        i64 s = from ? adts_sync(&d->io, off, 64 * 1024, &a) : m->first_off;
        if (s < 0)
            return -CZ_EINVAL;
        m->aoff = s;
    } else {
        if ((u64)from >= m->nsamples)
            from = m->nsamples;
        mp4_goto(m, (u32)from);
    }
    m->gpos = from * m->flen;
    m->discard_to = target;
    return 0;
}

const czc_codec_t czc_codec_m4a = {
    .name = "aac",
    .open = mp4_open,
    .read = m4a_read,
    .seek = m4a_seek,
    .close = m4a_close,
};

const czc_codec_t czc_codec_adts = {
    .name = "aac",
    .open = adts_open,
    .read = m4a_read,
    .seek = m4a_seek,
    .close = m4a_close,
};

const czc_codec_t czc_codec_caf = {
    .name = "alac",
    .open = caf_open,
    .read = m4a_read,
    .seek = m4a_seek,
    .close = m4a_close,
};
