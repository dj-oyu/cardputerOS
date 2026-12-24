/* Embedded cover pictures (portable: also built by tests/host/music).
 *
 *   MP3 / any file with a leading ID3v2 tag   APIC (2.3/2.4), PIC (2.2)
 *   WAV                                       an "id3 " / "ID3 " chunk
 *   FLAC                                      METADATA_BLOCK_PICTURE
 *   Ogg Vorbis / Ogg Opus                     METADATA_BLOCK_PICTURE= (base64
 *                                             FLAC picture) or COVERART= in the
 *                                             comment header
 *   MP4 / M4A                                 moov/udta/meta/ilst/covr/data
 *
 * The front cover (picture type 3) wins over other pictures.  The picture is
 * returned as the image file it is (JPEG, PNG, ...), in a malloc'd buffer;
 * "-->" links (ID3 / FLAC) are ignored.  Sizes are checked against the file
 * and capped at COVER_MAX.                                                  */
#include <string.h>
#include <stdlib.h>
#include "codec_priv.h"

#define COVER_MAX (16u << 20)
#define OGG_PACKET_MAX (24u << 20)          /* base64 of COVER_MAX + the rest */

typedef struct {
    u8    *data;
    size_t len;
    int    type;                             /* picture type of what we hold, -1 none */
} pick_t;

/* Keep pic if it is better than what we have (front cover > anything else). */
static void offer(pick_t *pk, int type, const u8 *p, size_t n)
{
    if (!n || n > COVER_MAX || (pk->data && (pk->type == 3 || type != 3)))
        return;
    u8 *c = malloc(n);
    if (!c)
        return;
    memcpy(c, p, n);
    free(pk->data);
    pk->data = c;
    pk->len = n;
    pk->type = type;
}

static u32 syncsafe(const u8 *p)
{
    return ((u32)(p[0] & 0x7F) << 21) | ((u32)(p[1] & 0x7F) << 14) | ((u32)(p[2] & 0x7F) << 7) | (p[3] & 0x7F);
}

static size_t unsync(u8 *p, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        p[o++] = p[i];
        if (p[i] == 0xFF && i + 1 < n && p[i + 1] == 0x00)
            i++;
    }
    return o;
}

/* Skip an ID3 text in encoding enc; returns the offset after its terminator. */
static size_t skip_text(const u8 *p, size_t i, size_t n, int enc)
{
    if (enc == 1 || enc == 2) {              /* UTF-16: 00 00 on an even boundary */
        while (i + 1 < n && (p[i] || p[i + 1]))
            i += 2;
        return i + 2;
    }
    while (i < n && p[i])
        i++;
    return i + 1;
}

/* APIC body: enc, mime\0, type, desc\0, data.  PIC (2.2): enc, fmt[3], type, desc\0, data. */
static void id3_picture(pick_t *pk, const u8 *p, size_t n, bool v22)
{
    if (n < 4)
        return;
    int enc = p[0];
    size_t i = 1;
    if (v22) {
        if (!memcmp(p + 1, "-->", 3))
            return;
        i = 4;
    } else {
        size_t m = i;
        while (m < n && p[m])
            m++;
        if (m - i == 3 && !memcmp(p + i, "-->", 3))
            return;
        i = m + 1;
    }
    if (i >= n)
        return;
    int type = p[i++];
    i = skip_text(p, i, n, enc);
    if (i < n)
        offer(pk, type, p + i, n - i);
}

/* An ID3v2 tag at the logical offset off (header included). */
static void id3_cover(czc_io_t *io, i64 off, pick_t *pk)
{
    u8 h[10];
    if (czc_seek(io, off) < 0 || czc_read(io, h, 10) != 10)
        return;
    u32 total = czc_id3v2_size(h);
    if (!total)
        return;
    int ver = h[3];
    u8 flags = h[5];
    i64 end = off + 10 + syncsafe(h + 6);
    if (end > czc_size(io))
        end = czc_size(io);
    bool tag_unsync = (flags & 0x80) && ver < 4;
    i64 pos = off + 10;
    if (tag_unsync) {
        /* the whole tag is unsynchronised: read it into memory (rare) */
        size_t bl = (size_t)(end - pos);
        if (bl > COVER_MAX + 65536)
            return;
        u8 *b = malloc(bl ? bl : 1);
        if (!b)
            return;
        if (czc_read(io, b, bl) == (ssize_t)bl) {
            size_t n = unsync(b, bl), i = 0;
            if ((flags & 0x40) && ver == 3 && n >= 4)
                i = czc_be32(b) + 4;
            size_t hl = ver == 2 ? 6 : 10;
            while (i + hl <= n && b[i]) {
                u32 fs = ver == 2 ? czc_be24(b + i + 3) : czc_be32(b + i + 4);
                if (!fs || fs > n - i - hl)
                    break;
                if (ver == 2 ? !memcmp(b + i, "PIC", 3) : !memcmp(b + i, "APIC", 4)) {
                    u16 ff = ver == 2 ? 0 : czc_be16(b + i + 8);
                    if (!(ff & 0xC0))                  /* not compressed / encrypted */
                        id3_picture(pk, b + i + hl + ((ff & 0x20) ? 1 : 0), fs - ((ff & 0x20) ? 1 : 0), ver == 2);
                }
                i += hl + fs;
            }
        }
        free(b);
        return;
    }
    if (flags & 0x40) {                                 /* extended header */
        u8 e[4];
        if (czc_read(io, e, 4) != 4)
            return;
        pos += ver == 3 ? (i64)czc_be32(e) + 4 : (i64)syncsafe(e);
    }
    int hl = ver == 2 ? 6 : 10;
    while (pos + hl <= end) {
        u8 fh[10];
        if (czc_seek(io, pos) < 0 || czc_read(io, fh, (size_t)hl) != hl || fh[0] == 0)
            break;
        u32 fs = ver == 2 ? czc_be24(fh + 3) : ver == 4 ? syncsafe(fh + 4) : czc_be32(fh + 4);
        if (fs == 0 || pos + hl + fs > end)
            break;
        bool pic = ver == 2 ? !memcmp(fh, "PIC", 3) : !memcmp(fh, "APIC", 4);
        if (pic && fs <= COVER_MAX + 4096) {
            u16 ff = ver == 2 ? 0 : czc_be16(fh + 8);
            bool skip = ver == 3 ? (ff & 0xC0) != 0 : ver == 4 ? (ff & 0x0C) != 0 : false;
            u8 *b = skip ? NULL : malloc(fs);
            if (b && czc_read(io, b, fs) == (ssize_t)fs) {
                size_t i = 0, n = fs;
                if (ver == 3 && (ff & 0x20))
                    i++;                                /* grouping id */
                if (ver == 4) {
                    if (ff & 0x40) i++;                 /* grouping id */
                    if (ff & 0x01) i += 4;              /* data length indicator */
                }
                if (i < n) {
                    if (ver == 4 && (ff & 0x02))
                        n = i + unsync(b + i, n - i);
                    id3_picture(pk, b + i, n - i, ver == 2);
                }
            }
            free(b);
            if (pk->type == 3)
                return;
        }
        pos += hl + fs;
    }
}

/* FLAC METADATA_BLOCK_PICTURE body (also the base64 payload in Vorbis comments). */
static void flac_picture(pick_t *pk, const u8 *p, size_t n)
{
    if (n < 32)
        return;
    u32 type = czc_be32(p);
    size_t i = 4;
    u32 ml = czc_be32(p + i);
    if (ml > n - i - 4)
        return;
    i += 4;
    bool link = ml == 3 && !memcmp(p + i, "-->", 3);
    i += ml;
    if (n - i < 4)
        return;
    u32 dl = czc_be32(p + i);
    i += 4;
    if (dl > n - i)
        return;
    i += dl;
    if (n - i < 20)
        return;
    i += 16;                                            /* width, height, depth, colours */
    u32 len = czc_be32(p + i);
    i += 4;
    if (!link && len <= n - i)
        offer(pk, (int)type, p + i, len);
}

static void flac_cover(czc_io_t *io, i64 off, pick_t *pk)
{
    i64 pos = off + 4;                                  /* after "fLaC" */
    for (int blocks = 0; blocks < 64; blocks++) {
        u8 bh[4];
        if (czc_seek(io, pos) < 0 || czc_read(io, bh, 4) != 4)
            return;
        u32 bl = czc_be24(bh + 1);
        if ((bh[0] & 0x7F) == 6 && bl <= COVER_MAX + 65536) {
            u8 *b = malloc(bl ? bl : 1);
            if (b && czc_read(io, b, bl) == (ssize_t)bl)
                flac_picture(pk, b, bl);
            free(b);
            if (pk->type == 3)
                return;
        }
        if (bh[0] & 0x80)                               /* last metadata block */
            return;
        pos += 4 + bl;
    }
}

/* ---- Ogg -------------------------------------------------------------------------- */
static int b64v(u8 c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
         : c == '+' ? 62 : c == '/' ? 63 : -1;
}

/* Decode base64 in place; returns the length (stops at '=' or junk). */
static size_t b64_decode(u8 *p, size_t n)
{
    size_t o = 0;
    u32 acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64v(p[i]);
        if (v < 0) {
            if (p[i] == '=' )
                break;
            continue;
        }
        acc = acc << 6 | (u32)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            p[o++] = (u8)(acc >> bits);
        }
    }
    return o;
}

/* Vorbis comment block (after the "\x03vorbis" / "OpusTags" magic). */
static void comments_cover(pick_t *pk, u8 *p, size_t n)
{
    if (n < 8)
        return;
    u32 vl = czc_le32(p);
    if (vl > n - 8)
        return;
    size_t i = 4 + vl;
    u32 cnt = czc_le32(p + i);
    i += 4;
    for (u32 k = 0; k < cnt && n - i >= 4; k++) {
        u32 cl = czc_le32(p + i);
        i += 4;
        if (cl > n - i)
            return;
        u8 *c = p + i;
        i += cl;
        if (cl > 23 && !strncasecmp((const char *)c, "METADATA_BLOCK_PICTURE=", 23)) {
            size_t dl = b64_decode(c + 23, cl - 23);
            flac_picture(pk, c + 23, dl);
        } else if (cl > 9 && !strncasecmp((const char *)c, "COVERART=", 9)) {
            size_t dl = b64_decode(c + 9, cl - 9);
            offer(pk, 0, c + 9, dl);
        }
        if (pk->type == 3)
            return;
    }
}

/* Reassemble the second packet of the first logical stream (the comment
 * header of Vorbis and Opus) and look in it. */
static void ogg_cover(czc_io_t *io, i64 off, pick_t *pk)
{
    i64 pos = off;
    u32 serial = 0;
    int packet = 0;
    u8 *buf = NULL;
    size_t len = 0, cap = 0;
    for (int pages = 0; pages < 4096; pages++) {
        u8 h[27], seg[255];
        if (czc_seek(io, pos) < 0 || czc_read(io, h, 27) != 27 || memcmp(h, "OggS", 4))
            break;
        u32 sn = czc_le32(h + 14);
        int ns = h[26];
        if (czc_read(io, seg, (size_t)ns) != ns)
            break;
        size_t body = 0;
        for (int s = 0; s < ns; s++)
            body += seg[s];
        if (pages == 0)
            serial = sn;
        if (sn != serial) {                             /* another stream: skip the page */
            pos += 27 + ns + (i64)body;
            continue;
        }
        size_t at = 0;
        for (int s = 0; s < ns; s++) {
            size_t l = seg[s];
            if (packet == 1 && l) {
                if (len + l > OGG_PACKET_MAX)
                    goto out;
                if (len + l > cap) {
                    size_t nc = cap ? cap * 2 : 65536;
                    while (nc < len + l)
                        nc *= 2;
                    u8 *nb = realloc(buf, nc);
                    if (!nb)
                        goto out;
                    buf = nb;
                    cap = nc;
                }
                if (czc_seek(io, pos + 27 + ns + (i64)at) < 0 || czc_read(io, buf + len, l) != (ssize_t)l)
                    goto out;
                len += l;
            }
            at += l;
            if (l < 255) {                              /* packet ends here */
                if (packet == 1) {
                    if (len > 7 && !memcmp(buf, "\x03vorbis", 7))
                        comments_cover(pk, buf + 7, len - 7);
                    else if (len > 8 && !memcmp(buf, "OpusTags", 8))
                        comments_cover(pk, buf + 8, len - 8);
                    goto out;
                }
                packet++;
            }
        }
        pos += 27 + ns + (i64)body;
        if ((pages & 15) == 15)
            czc_maybe_yield();
    }
out:
    free(buf);
}

/* ---- MP4 ---------------------------------------------------------------------------- */
/* Find the box path moov > udta > meta > ilst > covr > data (meta may also sit
 * directly in moov).  Returns true when a picture was taken. */
static bool mp4_walk(czc_io_t *io, i64 pos, i64 end, int depth, pick_t *pk)
{
    static const char *const want[] = { "moov", "udta", "meta", "ilst", "covr", "data" };
    while (pos + 8 <= end && depth < 8) {
        u8 h[16];
        if (czc_seek(io, pos) < 0 || czc_read(io, h, 8) != 8)
            return false;
        u64 sz = czc_be32(h);
        int hl = 8;
        if (sz == 1) {
            if (czc_read(io, h + 8, 8) != 8)
                return false;
            sz = (u64)czc_be32(h + 8) << 32 | czc_be32(h + 12);
            hl = 16;
        } else if (sz == 0) {
            sz = (u64)(end - pos);
        }
        if (sz < (u64)hl || (i64)sz > end - pos)
            return false;
        const char *t = (const char *)h + 4;
        i64 body = pos + hl, bend = pos + (i64)sz;
        if (!memcmp(t, "data", 4)) {
            if (bend - body > 8 && (u64)(bend - body - 8) <= COVER_MAX) {
                size_t n = (size_t)(bend - body - 8);
                u8 *b = malloc(n);
                if (b && czc_seek(io, body + 8) == 0 && czc_read(io, b, n) == (ssize_t)n) {
                    pk->data = b;                       /* the first covr image is the cover */
                    pk->len = n;
                    pk->type = 3;
                    return true;
                }
                free(b);
            }
        } else {
            for (size_t k = 0; k < sizeof(want) / sizeof(want[0]) - 1; k++) {
                if (memcmp(t, want[k], 4))
                    continue;
                if (!memcmp(t, "meta", 4)) {
                    /* a full box (version + flags) in ISO files, a plain box in some old
                     * QuickTime files: the next 4 bytes are 0 for the full box */
                    u8 v[4];
                    if (czc_seek(io, body) < 0 || czc_read(io, v, 4) != 4)
                        return false;
                    if (!v[0] && !v[1] && !v[2] && !v[3])
                        body += 4;
                }
                if (mp4_walk(io, body, bend, depth + 1, pk))
                    return true;
            }
        }
        pos = bend;
    }
    return false;
}

/* ---- WAV ------------------------------------------------------------------------------ */
static void wav_cover(czc_io_t *io, pick_t *pk)
{
    i64 pos = 12, end = czc_size(io);
    for (int k = 0; k < 64 && pos + 8 <= end; k++) {
        u8 ch[8];
        if (czc_seek(io, pos) < 0 || czc_read(io, ch, 8) != 8)
            return;
        u32 cl = czc_le32(ch + 4);
        if (!memcmp(ch, "id3 ", 4) || !memcmp(ch, "ID3 ", 4)) {
            id3_cover(io, pos + 8, pk);
            return;
        }
        pos += 8 + (i64)cl + (cl & 1);
    }
}

/* ---- entry points ------------------------------------------------------------------- */
static int cover_io(czc_io_t *io, void **data, size_t *len)
{
    pick_t pk = { NULL, 0, -1 };
    u8 h[12];
    i64 off = 0;
    if (czc_seek(io, 0) < 0 || czc_read(io, h, 10) != 10)
        return -CZ_ENOENT;
    if (!memcmp(h, "ID3", 3)) {
        id3_cover(io, 0, &pk);
        off = czc_id3v2_size(h);
        if (czc_seek(io, off) < 0 || czc_read(io, h, 10) != 10)
            memset(h, 0, sizeof(h));
    }
    if (!pk.data) {
        if (!memcmp(h, "fLaC", 4))
            flac_cover(io, off, &pk);
        else if (!memcmp(h, "OggS", 4))
            ogg_cover(io, off, &pk);
        else if (!memcmp(h, "RIFF", 4) && czc_seek(io, 8) == 0 && czc_read(io, h, 4) == 4 && !memcmp(h, "WAVE", 4))
            wav_cover(io, &pk);
        else if (czc_seek(io, 4) == 0 && czc_read(io, h, 4) == 4 && !memcmp(h, "ftyp", 4))
            mp4_walk(io, 0, czc_size(io), 0, &pk);
    }
    if (!pk.data)
        return -CZ_ENOENT;
    *data = pk.data;
    *len = pk.len;
    return 0;
}

int cz_decoder_cover(const char *path, void **data, size_t *len)
{
    if (!path || !data || !len)
        return -CZ_EINVAL;
    czc_io_t io;
    memset(&io, 0, sizeof(io));
    int r = cz_open(path, CZ_O_RDONLY, &io.f);
    if (r < 0 || !io.f)
        return r < 0 ? r : -CZ_ENOENT;
    i64 sz = cz_fsize(io.f);
    io.size = sz < 0 ? 0 : sz;
    io.limit = io.size;
    r = cover_io(&io, data, len);
    cz_close(io.f);
    return r;
}

int cz_decoder_cover_mem(const void *file, size_t n, void **data, size_t *len)
{
    if (!file || !data || !len)
        return -CZ_EINVAL;
    czc_io_t io;
    memset(&io, 0, sizeof(io));
    io.mem = file;
    io.size = (i64)n;
    io.limit = (i64)n;
    return cover_io(&io, data, len);
}
