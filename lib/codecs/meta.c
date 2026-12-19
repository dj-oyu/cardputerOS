/* Metadata: ID3v2 (2.2/2.3/2.4), ID3v1, Vorbis comments, text conversion. */
#include <string.h>
#include <stdlib.h>
#include "codec_priv.h"

/* ---- text helpers ------------------------------------------------------------ */
static size_t put_utf8(char *dst, size_t pos, size_t cap, u32 cp)
{
    char tmp[4];
    size_t n;
    if (cp < 0x80) { tmp[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { tmp[0] = (char)(0xC0 | (cp >> 6)); tmp[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12)); tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18)); tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
    }
    if (pos + n >= cap)
        return pos;            /* never split a code point */
    memcpy(dst + pos, tmp, n);
    return pos + n;
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    size_t i = 0;
    while (s[i] == ' ')
        i++;
    if (i)
        memmove(s, s + i, n - i + 1);
}

static bool valid_utf8(const u8 *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        u8 c = s[i];
        size_t k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!k || i + k > n)
            return false;
        for (size_t j = 1; j < k; j++)
            if ((s[i + j] & 0xC0) != 0x80)
                return false;
        i += k;
    }
    return true;
}

void czc_set_latin1(char *dst, size_t dstlen, const char *src, size_t len)
{
    size_t o = 0;
    for (size_t i = 0; i < len && src[i]; i++)
        o = put_utf8(dst, o, dstlen, (u8)src[i]);
    dst[o] = 0;
    trim(dst);
}

void czc_set_text(char *dst, size_t dstlen, const char *src, size_t len)
{
    if (!dstlen)
        return;
    size_t n = strnlen(src, len);
    if (!valid_utf8((const u8 *)src, n)) {
        czc_set_latin1(dst, dstlen, src, n);
        return;
    }
    /* copy whole code points only */
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        u8 c = (u8)src[i];
        size_t k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        if (o + k >= dstlen)
            break;
        memcpy(dst + o, src + i, k);
        o += k;
        i += k;
    }
    dst[o] = 0;
    trim(dst);
}

/* ID3v2 text frame payload: encoding byte + text. */
static void id3_text(char *dst, size_t dstlen, const u8 *p, size_t len)
{
    if (len < 1)
        return;
    u8 enc = p[0];
    p++; len--;
    size_t o = 0;
    if (enc == 0) {
        czc_set_latin1(dst, dstlen, (const char *)p, strnlen((const char *)p, len));
        return;
    }
    if (enc == 3) {
        czc_set_text(dst, dstlen, (const char *)p, strnlen((const char *)p, len));
        return;
    }
    /* UTF-16 (1: with BOM, 2: big endian) */
    bool be = enc == 2;
    if (enc == 1 && len >= 2) {
        if (p[0] == 0xFE && p[1] == 0xFF) { be = true; p += 2; len -= 2; }
        else if (p[0] == 0xFF && p[1] == 0xFE) { be = false; p += 2; len -= 2; }
    }
    for (size_t i = 0; i + 1 < len; i += 2) {
        u32 u = be ? (u32)((p[i] << 8) | p[i + 1]) : (u32)(p[i] | (p[i + 1] << 8));
        if (u == 0)
            break;
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < len) {
            u32 u2 = be ? (u32)((p[i + 2] << 8) | p[i + 3]) : (u32)(p[i + 2] | (p[i + 3] << 8));
            if (u2 >= 0xDC00 && u2 < 0xE000) {
                u = 0x10000 + ((u - 0xD800) << 10) + (u2 - 0xDC00);
                i += 2;
            }
        }
        if (u == 0xFEFF)
            continue;
        o = put_utf8(dst, o, dstlen, u);
    }
    dst[o] = 0;
    trim(dst);
}

/* ---- ID3v2 ---------------------------------------------------------------------- */
static u32 syncsafe(const u8 *p) { return ((u32)(p[0] & 0x7F) << 21) | ((u32)(p[1] & 0x7F) << 14) | ((u32)(p[2] & 0x7F) << 7) | (p[3] & 0x7F); }

u32 czc_id3v2_size(const u8 h[10])
{
    if (memcmp(h, "ID3", 3) || h[3] < 2 || h[3] > 4 || h[3] == 0xFF || h[4] == 0xFF)
        return 0;
    if ((h[6] | h[7] | h[8] | h[9]) & 0x80)
        return 0;
    u32 sz = syncsafe(h + 6) + 10;
    if (h[3] == 4 && (h[5] & 0x10))
        sz += 10;   /* footer */
    return sz;
}

/* Remove unsynchronisation (FF 00 -> FF) in place; returns new length. */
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

enum { F_TITLE, F_ARTIST, F_ALBUM, F_ALBUMARTIST, F_NONE };

static int frame_kind(const char *id, int ver)
{
    if (ver == 2) {
        if (!memcmp(id, "TT2", 3)) return F_TITLE;
        if (!memcmp(id, "TP1", 3)) return F_ARTIST;
        if (!memcmp(id, "TAL", 3)) return F_ALBUM;
        if (!memcmp(id, "TP2", 3)) return F_ALBUMARTIST;
        return F_NONE;
    }
    if (!memcmp(id, "TIT2", 4)) return F_TITLE;
    if (!memcmp(id, "TPE1", 4)) return F_ARTIST;
    if (!memcmp(id, "TALB", 4)) return F_ALBUM;
    if (!memcmp(id, "TPE2", 4)) return F_ALBUMARTIST;
    return F_NONE;
}

static void store(cz_decoder_info_t *info, char *albumartist, int kind, const u8 *p, size_t len)
{
    switch (kind) {
    case F_TITLE: if (!info->title[0]) id3_text(info->title, sizeof(info->title), p, len); break;
    case F_ARTIST: if (!info->artist[0]) id3_text(info->artist, sizeof(info->artist), p, len); break;
    case F_ALBUM: if (!info->album[0]) id3_text(info->album, sizeof(info->album), p, len); break;
    case F_ALBUMARTIST: if (!albumartist[0]) id3_text(albumartist, 64, p, len); break;
    }
}

/* Walk the frames of an in-memory tag body (after header / extended header). */
static void parse_frames_mem(const u8 *p, size_t n, int ver, cz_decoder_info_t *info, char *aa)
{
    size_t hl = ver == 2 ? 6 : 10;
    size_t i = 0;
    while (i + hl <= n) {
        if (p[i] == 0)
            break;   /* padding */
        u32 fs = ver == 2 ? czc_be24(p + i + 3) : ver == 4 ? syncsafe(p + i + 4) : czc_be32(p + i + 4);
        if (fs == 0 || i + hl + fs > n)
            break;
        int kind = frame_kind((const char *)p + i, ver);
        if (kind != F_NONE) {
            const u8 *d = p + i + hl;
            size_t dl = fs;
            u16 flags = ver == 2 ? 0 : czc_be16(p + i + 8);
            bool skip = false;
            if (ver == 3) {
                if (flags & 0xC0) skip = true;            /* compressed / encrypted */
                if (flags & 0x20) { d++; dl--; }           /* grouping id */
            } else if (ver == 4) {
                if (flags & 0x0C) skip = true;            /* compressed / encrypted */
                if (flags & 0x40) { d++; dl--; }           /* grouping id */
                if (flags & 0x01) { d += 4; dl -= 4; }     /* data length indicator */
            }
            if (!skip && dl > 0 && dl < 0x10000000) {
                u8 tmp[512];
                if (dl > sizeof(tmp))
                    dl = sizeof(tmp);        /* fields are short; truncate */
                memcpy(tmp, d, dl);
                if (ver == 4 && (flags & 0x02))
                    dl = unsync(tmp, dl);
                store(info, aa, kind, tmp, dl);
            }
        }
        i += hl + fs;
    }
}

void czc_id3v2_parse(czc_io_t *io, cz_decoder_info_t *info)
{
    u8 h[10];
    czc_seek(io, 0);
    if (czc_read(io, h, 10) != 10)
        return;
    u32 total = czc_id3v2_size(h);
    if (!total)
        return;
    int ver = h[3];
    u8 flags = h[5];
    u32 body = syncsafe(h + 6);
    char aa[64] = "";

    /* Tag-level unsynchronisation (v2.2/2.3) or a small tag: parse in memory.
     * Otherwise stream frame by frame so big cover images are skipped. */
    bool unsynced = (flags & 0x80) && ver < 4;
    if (unsynced || body <= 16384) {
        u32 cap = body > 262144 ? 262144 : body;
        u8 *buf = malloc(cap ? cap : 1);
        if (!buf)
            return;
        ssize_t got = czc_read(io, buf, cap);
        if (got > 0) {
            size_t n = (size_t)got;
            if (unsynced)
                n = unsync(buf, n);
            size_t off = 0;
            if (flags & 0x40) {      /* extended header */
                if (ver == 3 && n >= 4) off = czc_be32(buf) + 4;
                else if (ver == 4 && n >= 4) off = syncsafe(buf);
            }
            if (off < n)
                parse_frames_mem(buf + off, n - off, ver, info, aa);
        }
        free(buf);
    } else {
        i64 pos = 10;
        i64 end = 10 + (i64)body;
        if (flags & 0x40) {
            u8 e[4];
            if (czc_read(io, e, 4) != 4)
                return;
            pos += ver == 3 ? (i64)czc_be32(e) + 4 : (i64)syncsafe(e);
        }
        int hl = ver == 2 ? 6 : 10;
        while (pos + hl <= end) {
            u8 fh[10];
            czc_seek(io, pos);
            if (czc_read(io, fh, (size_t)hl) != hl || fh[0] == 0)
                break;
            u32 fs = ver == 2 ? czc_be24(fh + 3) : ver == 4 ? syncsafe(fh + 4) : czc_be32(fh + 4);
            if (fs == 0 || pos + hl + fs > end)
                break;
            if (frame_kind((const char *)fh, ver) != F_NONE) {
                u8 fr[512 + 10];
                u32 rd = fs > 512 ? 512 : fs;
                memcpy(fr, fh, (size_t)hl);
                if (czc_read(io, fr + hl, rd) != (ssize_t)rd)
                    break;
                /* patch the size so the in-memory walker accepts a truncated frame */
                if (ver == 2) { fr[3] = 0; fr[4] = (u8)(rd >> 8); fr[5] = (u8)rd; }
                else if (ver == 4) { fr[4] = 0; fr[5] = 0; fr[6] = (u8)(rd >> 7); fr[7] = (u8)(rd & 0x7F); }
                else { fr[4] = 0; fr[5] = 0; fr[6] = (u8)(rd >> 8); fr[7] = (u8)rd; }
                parse_frames_mem(fr, (size_t)hl + rd, ver, info, aa);
            }
            pos += hl + fs;
            if (info->title[0] && info->artist[0] && info->album[0])
                break;
        }
    }
    if (!info->artist[0] && aa[0])
        strlcpy(info->artist, aa, sizeof(info->artist));
}

/* ---- ID3v1 ---------------------------------------------------------------------- */
bool czc_id3v1_parse(const u8 t[128], cz_decoder_info_t *info)
{
    if (memcmp(t, "TAG", 3))
        return false;
    if (!info->title[0]) czc_set_latin1(info->title, sizeof(info->title), (const char *)t + 3, strnlen((const char *)t + 3, 30));
    if (!info->artist[0]) czc_set_latin1(info->artist, sizeof(info->artist), (const char *)t + 33, strnlen((const char *)t + 33, 30));
    if (!info->album[0]) czc_set_latin1(info->album, sizeof(info->album), (const char *)t + 63, strnlen((const char *)t + 63, 30));
    return true;
}

/* ---- Vorbis comments ---------------------------------------------------------------- */
void czc_vorbis_comment(const char *c, size_t len, cz_decoder_info_t *info)
{
    const char *eq = memchr(c, '=', len);
    if (!eq)
        return;
    size_t kl = (size_t)(eq - c);
    const char *v = eq + 1;
    size_t vl = len - kl - 1;
    if (kl == 5 && !strncasecmp(c, "TITLE", 5))
        CZC_SET_IF_EMPTY(info->title, v, vl);
    else if (kl == 6 && !strncasecmp(c, "ARTIST", 6))
        czc_set_text(info->artist, sizeof(info->artist), v, vl);   /* beats ALBUMARTIST */
    else if (kl == 5 && !strncasecmp(c, "ALBUM", 5))
        CZC_SET_IF_EMPTY(info->album, v, vl);
    else if ((kl == 11 && !strncasecmp(c, "ALBUMARTIST", 11)) || (kl == 12 && !strncasecmp(c, "ALBUM ARTIST", 12)))
        CZC_SET_IF_EMPTY(info->artist, v, vl);   /* fallback when there is no ARTIST */
}
