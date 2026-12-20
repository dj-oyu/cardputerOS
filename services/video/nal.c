/* services/video: Annex-B bitstream splitting (M3 of the VideoCore work).
 *
 * An Annex-B stream is NAL units introduced by a start code: 00 00 01 or
 * 00 00 00 01 (a zero in front makes it four bytes).  We cut on those
 * boundaries and hand one access unit at a time to 'video_decode': the decoder
 * wants a complete picture per buffer, so consecutive slices of a picture stay
 * joined and the parameter sets that trail a picture belong to it.
 *
 * Portable C11 - tests/host/video compiles this file under ASan/UBSan. */
#include <cz/video.h>
#include <cz/mmal.h>      /* buffer-header flags an access unit carries     */
#include <string.h>

bool cz_nal_is_slice(u8 type) { return type >= 1u && type <= 5u; }

/* Locate the next start code at or after `from`. */
static size_t sc_at(const u8 *d, size_t size, size_t from, size_t *code_len)
{
    for (size_t i = from; i + 2 < size; i++) {
        if (d[i] == 0u && d[i + 1] == 0u && d[i + 2] == 1u) {
            size_t start = (i > 0u && d[i - 1] == 0u) ? i - 1u : i;
            *code_len = (i - start) + 3u;
            return start;
        }
    }
    return SIZE_MAX;
}

/* One unit: where its start code is, where its bytes are, and what follows. */
static int nal_walk(const u8 *data, size_t size, size_t *cursor,
                    size_t *start_out, cz_nal_t *nal_out)
{
    if (!data || !cursor || !nal_out || !start_out)
        return -CZ_EINVAL;
    size_t cl = 0;
    size_t pos = sc_at(data, size, *cursor, &cl);
    if (pos == SIZE_MAX) {
        *cursor = size;
        *start_out = size;
        return -CZ_ENOENT;                  /* no unit left                  */
    }
    size_t payload = pos + cl;
    size_t cl2 = 0;
    size_t nx = sc_at(data, size, payload, &cl2);
    size_t end = (nx == SIZE_MAX) ? size : nx;
    if (payload >= size || payload >= end) {
        *cursor = size;                     /* a bare start code at the end   */
        *start_out = size;
        return -CZ_ENOENT;
    }
    *start_out = pos;
    nal_out->p = data + payload;
    nal_out->len = (u32)(end - payload);
    nal_out->type = data[payload] & 0x1fu;
    *cursor = end;
    return 0;
}

int cz_nal_next(const u8 *data, size_t size, size_t *cursor, cz_nal_t *out)
{
    size_t dummy;
    return nal_walk(data, size, cursor, &dummy, out);
}

/* Take the leading bytes of a slice body and remove the emulation-prevention
 * byte from every "00 00 03" escape, exactly as Annex-B prescribes (the two
 * zero bytes stay, the 03 carries no information).  Returns how many real
 * bytes the window holds.                                               */
static unsigned unescape_head(const u8 *p, u32 len, u8 *out, u32 out_cap)
{
    u32 n = 0;
    for (u32 i = 0; i < len && n < out_cap; i++) {
        if (i + 2u <= len && p[i] == 0u && p[i + 1] == 0u && p[i + 2] == 3u) {
            out[n++] = 0u;
            out[n++] = 0u;
            i += 2u;                        /* the caller skips the 03 too   */
            continue;
        }
        out[n++] = p[i];
    }
    return n;
}

/* Exp-Golomb unsigned value from a stripped bit string.  ~0u means "could not
 * read it", so a caller treats an odd header as unknown rather than guessing. */
static unsigned bits_ue(const u8 *b, u32 nbits)
{
    u32 i = 0, z = 0;
    while (i < nbits) {
        if ((b[i >> 3] >> (7 - (i & 7))) & 1u)
            break;                          /* the terminating one           */
        z++;
        i++;
        if (z > 8u)
            return ~0u;                     /* absurd: not something we want */
    }
    if (i >= nbits)
        return ~0u;
    i++;                                    /* consume the delimiter         */
    unsigned v = (1u << z) - 1u;
    for (u32 k = 0; k < z; k++) {
        if (i >= nbits)
            return ~0u;
        v = (v << 1) | ((b[i >> 3] >> (7 - (i & 7))) & 1u);
        i++;
    }
    return v;
}

/* Does this slice NAL begin a new picture?  An IDR always does.  A non-IDR
 * slice does when first_mb_in_slice is zero - the very first value after the
 * one-byte NAL header.  Unknown headers are treated as continuation, which
 * keeps multi-slice pictures in one buffer instead of splitting them wrongly. */
static bool nal_new_picture(const cz_nal_t *n)
{
    if (n->type == 5u)
        return true;                              /* IDR                     */
    if (n->type != 1u)
        return false;                             /* only slices can join     */
    /* first_mb_in_slice is right after the one-byte NAL header.  A window of
     * twelve real bytes is far more than that needs.                      */
    u8 win[16];
    unsigned nb = unescape_head(n->p + 1, n->len - 1u, win, sizeof win);
    if (!nb)
        return false;
    return bits_ue(win, nb * 8u) == 0u;
}

int cz_au_split(const u8 *data, size_t size, cz_au_t *out, unsigned max)
{
    if (!data || !out || !max)
        return -CZ_EINVAL;
    size_t cursor = 0;
    size_t au_start = SIZE_MAX;      /* start code of the group we are in     */
    size_t au_end = 0;
    bool au_slices = false;          /* does the open group hold a picture?   */
    unsigned n = 0;
    for (;;) {
        cz_nal_t nl;
        size_t start;
        int r = nal_walk(data, size, &cursor, &start, &nl);
        if (r < 0)
            break;                          /* -CZ_ENOENT: stream finished   */
        /* A parameter set or SEI in front of the first picture belongs to it,
         * so only close a group once it really holds coded slices.        */
        if (nal_new_picture(&nl) && au_slices) {
            if (n >= max)
                return -CZ_ENOSPC;
            out[n].off = (u32)au_start;
            out[n].len = (u32)(au_end - au_start);
            out[n].flags = CZ_MMAL_BH_FLAG_FRAME_START | CZ_MMAL_BH_FLAG_FRAME_END;
            n++;
            au_start = start;
            au_slices = false;
        } else if (au_start == SIZE_MAX)
            au_start = start;
        if (cz_nal_is_slice(nl.type))
            au_slices = true;
        au_end = cursor;                   /* the walk stopped at the next code */
    }
    if (au_start == SIZE_MAX || !au_slices)
        return -CZ_EINVAL;                  /* no coded picture in the buffer  */
    if (n >= max)
        return -CZ_ENOSPC;
    out[n].off = (u32)au_start;
    out[n].len = (u32)(au_end - au_start);
    out[n].flags = CZ_MMAL_BH_FLAG_FRAME_START | CZ_MMAL_BH_FLAG_FRAME_END;
    n++;
    out[n - 1].flags |= CZ_MMAL_BH_FLAG_EOS;   /* tell the decoder we are done */
    return (int)n;
}
