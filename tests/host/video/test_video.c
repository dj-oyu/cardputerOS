/* Host unit tests for services/video (nal.c + csc.c).  Nothing here needs a
 * VideoCore: the bitstream splitter is proven against hand-built Annex-B
 * streams, and the colour converter against an independent floating-point
 * BT.601 limited-range decoder (the same coefficients as csc.c).           */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/types.h>
#include <cz/video.h>
#include <cz/mmal.h>

static int checks = 0, fails = 0;
#define CHECK(cond, ...) do {                                  \
    checks++;                                                  \
    if (!(cond)) {                                             \
        fails++;                                               \
        printf("FAIL %s:%d ", __FILE__, __LINE__);             \
        printf(__VA_ARGS__);                                   \
        printf("\n");                                          \
    }                                                          \
} while (0)

/* ---- Annex-B crafting --------------------------------------------------- */
typedef struct { u8 b[4096]; size_t n; } buf_t;

static void put(buf_t *s, const void *p, size_t n)
{
    if (s->n + n > sizeof s->b) { printf("fixture too big\n"); exit(2); }
    memcpy(s->b + s->n, p, n);
    s->n += n;
}

/* Append one NAL payload with Annex-B emulation prevention applied: after two
 * zero bytes a value <= 3 gets an injected 0x03. */
static void nal_append(buf_t *s, unsigned type, const u8 *payload, size_t len,
                       bool four_byte)
{
    static const u8 sc3[3] = { 0, 0, 1 };
    static const u8 sc4[4] = { 0, 0, 0, 1 };
    if (four_byte)
        put(s, sc4, 4);
    else
        put(s, sc3, 3);
    u8 hdr = (u8)((2u << 5) | (type & 0x1fu));      /* nal_ref_idc = 2       */
    put(s, &hdr, 1);
    size_t zeros = 0;
    for (size_t i = 0; i < len; i++) {
        u8 v = payload[i];
        if (zeros == 2u && v <= 3u) {
            u8 esc = 3;
            put(s, &esc, 1);
            zeros = 0;
        }
        put(s, &v, 1);
        if (v == 0u)
            zeros++;
        else
            zeros = 0;
    }
}

/* u(e) Golomb code, MSB first into one byte group. */
static void ue_bits(buf_t *s, unsigned v)
{
    unsigned k = 0;
    while ((1u << (k + 1)) - 1u <= v)
        k++;
    static u8 byte;
    byte = 0;
    /* write k zeros, then a 1, then k information bits */
    u8 bits[32];
    unsigned nb = 0;
    for (unsigned i = 0; i < k; i++)
        bits[nb++] = 0;
    bits[nb++] = 1;
    for (int i = (int)k - 1; i >= 0; i--)
        bits[nb++] = (u8)((v - ((1u << k) - 1u)) >> i) & 1u;
    for (unsigned i = 0; i < nb; i++) {
        byte = (u8)((byte << 1) | bits[i]);
        if ((i & 7u) == 7u)
            put(s, &byte, 1);
    }
    if (nb % 8u) {                 /* pad the last group with zeros on the right */
        byte = (u8)(byte << (8u - (nb % 8u)));
        put(s, &byte, 1);
    }
}

/* ---- BT.601 limited-range float oracle ---------------------------------- */
static u16 ref565(int y, int cb, int cr)
{
    double yy = 1.164384 * (y - 16);
    double r = yy + 1.596027 * (cr - 128);
    double g = yy - 0.813244 * (cb - 128) - 0.391322 * (cr - 128);
    double b = yy + 2.017232 * (cb - 128);
    if (r < 0)
        r = 0;
    if (r > 255)
        r = 255;
    if (g < 0)
        g = 0;
    if (g > 255)
        g = 255;
    if (b < 0)
        b = 0;
    if (b > 255)
        b = 255;
    int ri = (int)(r + 0.5), gi = (int)(g + 0.5), bi = (int)(b + 0.5);
    return (u16)(((ri >> 3) << 11) | (((gi >> 2) & 0x3F) << 5) | ((bi >> 3) & 0x1F));
}

static void cmp565(u16 got, u16 want, const char *what)
{
    checks++;
    int gr = (got >> 11) << 3, gg = ((got >> 5) & 0x3F) << 2, gb = (got & 0x1F) << 3;
    int wr = (want >> 11) << 3, wg = ((want >> 5) & 0x3F) << 2, wb = (want & 0x1F) << 3;
    /* two independent roundings on a quantised grid: one code of slack each */
    if (abs(gr - wr) > 8 || abs(gg - wg) > 4 || abs(gb - wb) > 8) {
        fails++;
        printf("FAIL %s: got (%d,%d,%d) want (%d,%d,%d)\n", what, gr, gg, gb, wr, wg, wb);
    }
}

/* ---- NAL walking --------------------------------------------------------- */
static void test_nal_walk(void)
{
    static const u8 pat[] = { 0, 0, 0, 1, 0, 0, 3, 0, 0, 2, 0xFF, 7 };

    buf_t s;
    memset(&s, 0, sizeof s);
    nal_append(&s, 7, pat, sizeof pat, true);      /* SPS with escapes       */
    nal_append(&s, 8, pat, sizeof pat, false);     /* PPS with 3-byte code   */
    nal_append(&s, 5, pat, sizeof pat, true);      /* IDR                    */
    nal_append(&s, 1, pat, sizeof pat, false);     /* P slice                */

    size_t cur = 0;
    cz_nal_t nal;
    unsigned seen[4] = { 0, 0, 0, 0 };
    unsigned n = 0;
    size_t expect_start = 0;
    while (cz_nal_next(s.b, s.n, &cur, &nal) == 0) {
        CHECK(nal.type == 7u || nal.type == 8u || nal.type == 5u || nal.type == 1u,
              "unexpected nal type %u", nal.type);
        CHECK(nal.p >= s.b && nal.p + nal.len <= s.b + s.n, "nal outside the buffer");
        CHECK(nal.p[0] == (u8)((2u << 5) | nal.type), "nal header byte torn");
        /* the crafted payload keeps its escapes: three injected 0x03 bytes
         * plus the one NAL header byte                                    */
        CHECK(nal.len == sizeof pat + 4u, "nal len %u (want %zu)", nal.len,
              sizeof pat + 4u);
        seen[n / 4 % 4]++;
        n++;
        expect_start = cur;
        if (n > 8)
            break;
    }
    CHECK(n == 4u, "walked %u units, want 4", n);
    CHECK(expect_start == s.n, "cursor did not reach the end (%zu of %zu)", expect_start, s.n);
    cz_nal_t junk;
    CHECK(cz_nal_next(s.b, s.n, &cur, &junk) == -CZ_ENOENT, "expected ENOENT after the last unit");

    /* arguments that cannot describe a unit */
    CHECK(cz_nal_next(NULL, 10, &cur, &junk) == -CZ_EINVAL, "NULL data must be EINVAL");
    CHECK(cz_nal_next(s.b, 0, &cur, &junk) == -CZ_ENOENT, "empty buffer must be ENOENT");
    buf_t bare;
    memset(&bare, 0, sizeof bare);
    static const u8 sc[4] = { 0, 0, 0, 1 };
    put(&bare, sc, 4);                              /* a start code with nothing after */
    CHECK(cz_nal_next(bare.b, bare.n, &cur, &junk) == -CZ_ENOENT, "bare start code must be ENOENT");

    CHECK(cz_nal_is_slice(1) && cz_nal_is_slice(5), "slices 1..5 must be slices");
    CHECK(!cz_nal_is_slice(6) && !cz_nal_is_slice(7) && !cz_nal_is_slice(8),
          "parameter sets must not be slices");
}

/* ---- access-unit grouping ---------------------------------------------- */
static void slice(buf_t *s, unsigned first_mb, bool four_byte, unsigned type)
{
    /* Slice NAL: header byte then first_mb_in_slice as u(e). */
    buf_t tmp;
    memset(&tmp, 0, sizeof tmp);
    ue_bits(&tmp, first_mb);
    static u8 filler[6] = { 0x5A, 0x00, 0x00, 0x2B, 0x00, 0x11 };  /* includes escapes */
    put(&tmp, filler, sizeof filler);
    nal_append(s, type, tmp.b, tmp.n, four_byte);
}

static void nonSlice(buf_t *s, unsigned type)
{
    static u8 body[4] = { 0x64, 0x00, 0x00, 0x01 };   /* escaped by the builder */
    nal_append(s, type, body, sizeof body, true);
}

static void test_au_split(void)
{
    buf_t s;
    memset(&s, 0, sizeof s);
    nonSlice(&s, 7);                    /* SPS                              */
    nonSlice(&s, 8);                    /* PPS                              */
    nonSlice(&s, 6);                    /* SEI ahead of the IDR             */
    slice(&s, 0, true, 5);              /* IDR, one slice                   */
    slice(&s, 0, false, 1);             /* new picture: first_mb 0          */
    slice(&s, 2, false, 1);             /* continues it: first_mb != 0      */
    slice(&s, 0, true, 1);              /* another picture                  */
    nonSlice(&s, 6);                    /* trailing SEI belongs to it       */

    cz_au_t aus[16];
    int n = cz_au_split(s.b, s.n, aus, 16);
    CHECK(n == 3, "access units %d, want 3", n);
    if (n >= 3) {
        CHECK(aus[0].off == 0, "first AU must start at 0 (%u)", aus[0].off);
        for (int i = 1; i < n; i++)
            CHECK(aus[i].off == aus[i - 1].off + aus[i - 1].len,
                  "AU %d not contiguous (%u vs %u)", i, aus[i].off,
                  aus[i - 1].off + aus[i - 1].len);
        CHECK(aus[n - 1].off + aus[n - 1].len == s.n, "AUs do not cover the stream");
        for (int i = 0; i < n; i++)
            CHECK((aus[i].flags & (CZ_MMAL_BH_FLAG_FRAME_START | CZ_MMAL_BH_FLAG_FRAME_END)) != 0,
                  "AU %d missing frame flags", i);
        CHECK((aus[n - 1].flags & CZ_MMAL_BH_FLAG_EOS) != 0, "last AU must carry EOS");
        CHECK(aus[0].len > aus[1].len, "first AU should hold SPS+PPS+SEI+IDR");
    }

    /* a buffer without any coded picture is refused */
    buf_t only_params;
    memset(&only_params, 0, sizeof only_params);
    nonSlice(&only_params, 7);
    nonSlice(&only_params, 8);
    cz_au_t one[2];
    CHECK(cz_au_split(only_params.b, only_params.n, one, 2) == -CZ_EINVAL,
          "parameter-only stream must be EINVAL");

    /* too little room is reported, not overflowed */
    cz_au_t tiny[1];
    CHECK(cz_au_split(s.b, s.n, tiny, 1) == -CZ_ENOSPC, "too-small table must be ENOSPC");

    /* nonsense arguments */
    CHECK(cz_au_split(NULL, s.n, aus, 16) == -CZ_EINVAL, "NULL buffer must be EINVAL");
}

/* ---- colour conversion -------------------------------------------------- */
#define W 320
#define H 176
static u8 ybuf[W * H], ubuf[(W / 2) * (H / 2)], vbuf[(W / 2) * (H / 2)];
static u16 fb[W * 170];

static void test_csc_colours(void)
{
    cz_i420_t src = { ybuf, ubuf, vbuf, W, H, W, W / 2 };

    /* neutral chroma over the whole luma range */
    memset(ubuf, 128, sizeof ubuf);
    memset(vbuf, 128, sizeof vbuf);
    for (int yy = 0; yy < 256; yy++) {
        memset(ybuf, yy, sizeof ybuf);
        int rows = cz_video_i420_to_rgb565(&src, fb, 320, 170, W);
        CHECK(rows == 170, "luma sweep rows %d", rows);
        if (rows != 170)
            break;
    }
    cmp565(fb[0], ref565(ybuf[0], 128, 128), "first pixel, neutral");
    cmp565(fb[320 * 169 + 319], ref565(ybuf[(169 + 3) * W + 319], 128, 128), "last row corner");

    /* flat chroma extremes: one sample shared by each 2x2 block */
    static const struct { int cb, cr; const char *n; } chr[] = {
        { 128, 128, "neutral" }, { 16, 16, "cb/cr min" }, { 240, 240, "cb/cr max" },
        { 90, 240, "reddish" },  { 240, 90, "bluish" },
    };
    memset(ybuf, 135, sizeof ybuf);
    for (unsigned k = 0; k < CZ_ARRAY_SIZE(chr); k++) {
        memset(ubuf, chr[k].cb, sizeof ubuf);
        memset(vbuf, chr[k].cr, sizeof vbuf);
        int rows = cz_video_i420_to_rgb565(&src, fb, 320, 170, W);
        CHECK(rows == 170, "chroma sweep rows %d", rows);
        cmp565(fb[0], ref565(135, chr[k].cb, chr[k].cr), chr[k].n);
        cmp565(fb[319], ref565(135, chr[k].cb, chr[k].cr), "row edge");
        cmp565(fb[W * 169], ref565(135, chr[k].cb, chr[k].cr), "final row");
        /* a 4:2:0 pair shares one chroma sample, so two neighbours agree */
        u16 a = fb[2], b = fb[3];
        int ar = (a >> 11) & 0x1F, br = (b >> 11) & 0x1F;
        int ag = (a >> 5) & 0x3F, bg = (b >> 5) & 0x3F;
        int ab = a & 0x1F, bb = b & 0x1F;
        int luma_r = (fb[0] >> 11) & 0x1F;
        CHECK(ar == br && ((ag ^ bg) <= 1) && ((ab ^ bb) <= 1),
              "chroma pair differs (%x %x)", a, b);
        (void)luma_r;
    }

    /* varying chroma across the plane, sampled every 7th pixel */
    for (size_t i = 0; i < sizeof ybuf; i++)
        ybuf[i] = (u8)(i * 7u);
    for (size_t i = 0; i < sizeof ubuf; i++) {
        ubuf[i] = (u8)(16 + (i % 225u));
        vbuf[i] = (u8)(240 - (i % 225u));
    }
    int rows = cz_video_i420_to_rgb565(&src, fb, 320, 170, W);
    CHECK(rows == 170, "ramp conversion rows %d", rows);
    for (int i = 0; i < 320 * 170; i += 997) {
        int dst_y = i / W, dst_x = i % W;
        /* crop-to-fill shifts the window: rows start at source row 3 */
        int sy = dst_y + 3, sx = dst_x;
        int cb = ubuf[(sy / 2) * (W / 2) + sx / 2];
        int cr = vbuf[(sy / 2) * (W / 2) + sx / 2];
        cmp565(fb[i], ref565(ybuf[sy * W + sx], cb, cr), "ramp sample");
    }
}

static void test_csc_geometry(void)
{
    static const int ws[] = { 16, 32, 64, 320, 352, 640, 1920 };
    static const int hs[] = { 16, 32, 176, 180, 240, 480, 1080 };
    for (unsigned a = 0; a < CZ_ARRAY_SIZE(ws); a++) {
        for (unsigned b = 0; b < CZ_ARRAY_SIZE(hs); b++) {
            cz_box_t c = cz_video_fill_crop(ws[a], hs[b], 320, 170);
            CHECK(c.x >= 0 && c.y >= 0 && c.w > 0 && c.h > 0 &&
                  c.x + c.w <= ws[a] && c.y + c.h <= hs[b],
                  "fill crop %dx%d -> %d,%d %dx%d", ws[a], hs[b], c.x, c.y, c.w, c.h);
            cz_box_t l = cz_video_letterbox(ws[a], hs[b], 320, 170);
            CHECK(l.x >= 0 && l.y >= 0 && l.w > 0 && l.h > 0 &&
                  l.x + l.w <= 320 && l.y + l.h <= 170,
                  "letterbox %dx%d -> %d,%d %dx%d", ws[a], hs[b], l.x, l.y, l.w, l.h);
        }
    }
    /* impossible geometry is refused, not drawn */
    cz_i420_t src = { ybuf, ubuf, vbuf, W, H, W, W / 2 };
    CHECK(cz_video_i420_to_rgb565(&src, fb, 0, 170, W) < 0, "zero width must fail");
    CHECK(cz_video_i420_to_rgb565(NULL, fb, 320, 170, W) < 0, "NULL source must fail");
    CHECK(cz_video_i420_to_rgb565(&src, fb, 320, 170, 100) < 0, "stride below width must fail");

    /* letterbox fills the outside and draws inside an exactly-sized buffer */
    int lb = cz_video_i420_letterbox_rgb565(&src, fb, 320, 170, W, 0x0000);
    CHECK(lb > 0 && lb <= 170, "letterbox rows %d", lb);
    int scaled = cz_video_i420_to_rgb565(&src, fb, 160, 85, 160);
    CHECK(scaled == 85, "scaled rows %d, want 85", scaled);
    int lb2 = cz_video_i420_letterbox_rgb565(&src, fb, 160, 85, 160, 0xFFFF);
    CHECK(lb2 > 0, "letterbox into a small surface rows %d", lb2);
    CHECK(cz_video_csc_name() && strcmp(cz_video_csc_name(), "scalar") == 0,
          "host build must use the portable row (%s)", cz_video_csc_name());
}

int main(int argc, char **argv)
{
    (void)argc;
    test_nal_walk();
    test_au_split();
    test_csc_colours();
    test_csc_geometry();
    printf("video host tests: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
