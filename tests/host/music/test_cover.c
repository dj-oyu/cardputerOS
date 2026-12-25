/* Host tests: lib/codecs/cover.c (embedded cover pictures).
 *
 *   test_cover                 synthetic files of every container
 *   test_cover FILE IMAGE      FILE's cover must equal the bytes of IMAGE
 *                              (files made by ffmpeg / metaflac in run.sh)  */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/music_codec.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { unsigned char *p; size_t n, cap; } buf_t;
static void put(buf_t *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 64;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void put8(buf_t *b, unsigned v) { unsigned char c = (unsigned char)v; put(b, &c, 1); }
static void be32(buf_t *b, unsigned v) { put8(b, v >> 24); put8(b, v >> 16); put8(b, v >> 8); put8(b, v); }
static void be24(buf_t *b, unsigned v) { put8(b, v >> 16); put8(b, v >> 8); put8(b, v); }
static void le32(buf_t *b, unsigned v) { put8(b, v); put8(b, v >> 8); put8(b, v >> 16); put8(b, v >> 24); }
static void ss32(buf_t *b, unsigned v) { put8(b, (v >> 21) & 127); put8(b, (v >> 14) & 127); put8(b, (v >> 7) & 127); put8(b, v & 127); }
static void puts_(buf_t *b, const char *s) { put(b, s, strlen(s)); }

/* fake pictures: a recognisable byte pattern, with FF 00 / FF E0 runs in it
 * (unsynchronisation must be undone) */
static void picture(buf_t *b, unsigned char tag, size_t n)
{
    for (size_t i = 0; i < n; i++)
        put8(b, i % 97 == 5 ? 0xFF : i % 97 == 6 ? (i & 1 ? 0x00 : 0xE0) : (unsigned char)(tag + i * 7));
}

static void expect(const buf_t *file, unsigned char tag, size_t n, const char *what)
{
    void *d = NULL;
    size_t l = 0;
    int r = cz_decoder_cover_mem(file->p, file->n, &d, &l);
    buf_t want = { 0 };
    picture(&want, tag, n);
    CHECK(r == 0, "%s: r=%d", what, r);
    CHECK(r != 0 || (l == n && !memcmp(d, want.p, n)), "%s: len %zu (want %zu)%s", what, l, n,
          l == n ? ", bytes differ" : "");
    free(d);
    free(want.p);
}

static void id3_frame(buf_t *b, int ver, const char *id, const buf_t *body, unsigned flags)
{
    put(b, id, ver == 2 ? 3 : 4);
    if (ver == 2)
        be24(b, (unsigned)body->n);
    else if (ver == 4)
        ss32(b, (unsigned)body->n);
    else
        be32(b, (unsigned)body->n);
    if (ver != 2) {
        put8(b, flags >> 8);
        put8(b, flags);
    }
    put(b, body->p, body->n);
}

static void id3_tag(buf_t *out, int ver, unsigned flags, const buf_t *frames)
{
    puts_(out, "ID3");
    put8(out, ver);
    put8(out, 0);
    put8(out, flags);
    ss32(out, (unsigned)frames->n);
    put(out, frames->p, frames->n);
}

static void apic(buf_t *f, int enc, const char *mime, int type, const char *desc, unsigned char tag, size_t n)
{
    put8(f, enc);
    puts_(f, mime);
    put8(f, 0);
    put8(f, type);
    if (enc == 1) {                               /* UTF-16 with BOM, 00 00 */
        put8(f, 0xFF); put8(f, 0xFE);
        for (const char *s = desc; *s; s++) { put8(f, *s); put8(f, 0); }
        put8(f, 0); put8(f, 0);
    } else {
        puts_(f, desc);
        put8(f, 0);
    }
    picture(f, tag, n);
}

static size_t unsync_into(buf_t *out, const buf_t *in)
{
    size_t before = out->n;
    for (size_t i = 0; i < in->n; i++) {
        put8(out, in->p[i]);
        if (in->p[i] == 0xFF && (i + 1 == in->n || in->p[i + 1] == 0 || in->p[i + 1] >= 0xE0))
            put8(out, 0);
    }
    return out->n - before;
}

static void flac_pic(buf_t *b, unsigned type, const char *mime, unsigned char tag, size_t n)
{
    be32(b, type);
    be32(b, (unsigned)strlen(mime));
    puts_(b, mime);
    be32(b, 4);
    puts_(b, "desc");
    be32(b, 500); be32(b, 500); be32(b, 24); be32(b, 0);
    be32(b, (unsigned)n);
    picture(b, tag, n);
}

static void b64(buf_t *out, const buf_t *in)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0;
    for (; i + 3 <= in->n; i += 3) {
        unsigned v = in->p[i] << 16 | in->p[i + 1] << 8 | in->p[i + 2];
        put8(out, t[v >> 18]); put8(out, t[(v >> 12) & 63]); put8(out, t[(v >> 6) & 63]); put8(out, t[v & 63]);
    }
    if (in->n - i == 1) {
        unsigned v = in->p[i] << 16;
        put8(out, t[v >> 18]); put8(out, t[(v >> 12) & 63]); puts_(out, "==");
    } else if (in->n - i == 2) {
        unsigned v = in->p[i] << 16 | in->p[i + 1] << 8;
        put8(out, t[v >> 18]); put8(out, t[(v >> 12) & 63]); put8(out, t[(v >> 6) & 63]); puts_(out, "=");
    }
}

/* Ogg pages carrying packets (no CRC: the reader does not check it). */
static void ogg_packets(buf_t *out, const buf_t *pk, int np, unsigned serial)
{
    /* lay the packets into one lacing stream, then cut pages of <= 255 segments */
    buf_t lace = { 0 }, data = { 0 };
    for (int k = 0; k < np; k++) {
        size_t n = pk[k].n;
        while (n >= 255) { put8(&lace, 255); n -= 255; }
        put8(&lace, (unsigned)n);
        put(&data, pk[k].p, pk[k].n);
    }
    size_t li = 0, di = 0;
    for (int page = 0; li < lace.n; page++) {
        size_t ns = lace.n - li > 255 ? 255 : lace.n - li, body = 0;
        for (size_t s = 0; s < ns; s++) body += lace.p[li + s];
        puts_(out, "OggS");
        put8(out, 0);
        put8(out, page == 0 ? 2 : 0);
        for (int i = 0; i < 8; i++) put8(out, 0);
        le32(out, serial);
        le32(out, (unsigned)page);
        le32(out, 0);
        put8(out, (unsigned)ns);
        put(out, lace.p + li, ns);
        put(out, data.p + di, body);
        li += ns;
        di += body;
    }
    free(lace.p);
    free(data.p);
}

static void box(buf_t *out, const char *type, const buf_t *body)
{
    be32(out, (unsigned)(8 + body->n));
    put(out, type, 4);
    put(out, body->p, body->n);
}

int main(int argc, char **argv)
{
    if (argc == 3) {                          /* a real file against its picture */
        void *d = NULL;
        size_t l = 0;
        int r = cz_decoder_cover(argv[1], &d, &l);
        FILE *f = fopen(argv[2], "rb");
        static unsigned char want[1 << 22];
        size_t wn = f ? fread(want, 1, sizeof(want), f) : 0;
        if (f) fclose(f);
        CHECK(r == 0 && l == wn && !memcmp(d, want, wn), "%s: r=%d len %zu, picture %zu bytes", argv[1], r, l, wn);
        free(d);
        printf("cover %s: %s\n", argv[1], fails ? "FAILED" : "ok");
        return fails != 0;
    }

    /* ID3v2.3: a back cover first, then the front cover (UTF-16 description) */
    {
        buf_t fr = { 0 }, a1 = { 0 }, a2 = { 0 }, t = { 0 };
        apic(&a1, 0, "image/png", 4, "back", 0x10, 300);
        apic(&a2, 1, "image/jpeg", 3, "front", 0x20, 5000);
        buf_t tit = { 0 };
        put8(&tit, 0); puts_(&tit, "Title");
        id3_frame(&fr, 3, "TIT2", &tit, 0);
        id3_frame(&fr, 3, "APIC", &a1, 0);
        id3_frame(&fr, 3, "APIC", &a2, 0);
        id3_tag(&t, 3, 0, &fr);
        for (int i = 0; i < 1000; i++) put8(&t, 0xAA);   /* "audio" */
        expect(&t, 0x20, 5000, "id3v2.3 front over back");
        free(fr.p); free(a1.p); free(a2.p); free(t.p); free(tit.p);
    }
    /* ID3v2.3 with only a non-front picture: that one */
    {
        buf_t fr = { 0 }, a1 = { 0 }, t = { 0 };
        apic(&a1, 3, "image/png", 0, "", 0x30, 777);
        id3_frame(&fr, 3, "APIC", &a1, 0);
        id3_tag(&t, 3, 0, &fr);
        expect(&t, 0x30, 777, "id3v2.3 other picture");
        free(fr.p); free(a1.p); free(t.p);
    }
    /* ID3v2.3, whole tag unsynchronised */
    {
        buf_t fr = { 0 }, a1 = { 0 }, t = { 0 }, us = { 0 };
        apic(&a1, 0, "image/jpeg", 3, "", 0x40, 2000);
        id3_frame(&fr, 3, "APIC", &a1, 0);
        unsync_into(&us, &fr);
        id3_tag(&t, 3, 0x80, &us);
        expect(&t, 0x40, 2000, "id3v2.3 unsynchronised tag");
        free(fr.p); free(a1.p); free(t.p); free(us.p);
    }
    /* ID3v2.4: frame-level unsynchronisation + data length indicator */
    {
        buf_t a1 = { 0 }, body = { 0 }, fr = { 0 }, t = { 0 }, us = { 0 };
        apic(&a1, 3, "image/jpeg", 3, "x", 0x50, 3000);
        ss32(&body, (unsigned)a1.n);
        unsync_into(&us, &a1);
        put(&body, us.p, us.n);
        id3_frame(&fr, 4, "APIC", &body, 0x0003);
        id3_tag(&t, 4, 0, &fr);
        expect(&t, 0x50, 3000, "id3v2.4 unsync + data length");
        free(a1.p); free(body.p); free(fr.p); free(t.p); free(us.p);
    }
    /* ID3v2.2 PIC */
    {
        buf_t p = { 0 }, fr = { 0 }, t = { 0 };
        put8(&p, 0); puts_(&p, "JPG"); put8(&p, 3); puts_(&p, "d"); put8(&p, 0);
        picture(&p, 0x60, 1234);
        id3_frame(&fr, 2, "PIC", &p, 0);
        id3_tag(&t, 2, 0, &fr);
        expect(&t, 0x60, 1234, "id3v2.2 PIC");
        free(p.p); free(fr.p); free(t.p);
    }
    /* a "-->" link is not a picture */
    {
        buf_t a1 = { 0 }, fr = { 0 }, t = { 0 };
        put8(&a1, 0); puts_(&a1, "-->"); put8(&a1, 0); put8(&a1, 3); put8(&a1, 0); puts_(&a1, "http://x/y.jpg");
        id3_frame(&fr, 3, "APIC", &a1, 0);
        id3_tag(&t, 3, 0, &fr);
        void *d = NULL;
        size_t l;
        CHECK(cz_decoder_cover_mem(t.p, t.n, &d, &l) == -CZ_ENOENT, "link");
        free(d); free(a1.p); free(fr.p); free(t.p);
    }
    /* FLAC: STREAMINFO, a PADDING, two PICTURE blocks (icon first, then front) */
    {
        buf_t f = { 0 }, p1 = { 0 }, p2 = { 0 };
        puts_(&f, "fLaC");
        put8(&f, 0); be24(&f, 34); for (int i = 0; i < 34; i++) put8(&f, 0);
        put8(&f, 1); be24(&f, 100); for (int i = 0; i < 100; i++) put8(&f, 0);
        flac_pic(&p1, 1, "image/png", 0x70, 200);
        flac_pic(&p2, 3, "image/jpeg", 0x71, 9000);
        put8(&f, 6); be24(&f, (unsigned)p1.n); put(&f, p1.p, p1.n);
        put8(&f, 0x80 | 6); be24(&f, (unsigned)p2.n); put(&f, p2.p, p2.n);
        expect(&f, 0x71, 9000, "flac picture");
        /* the same FLAC behind an ID3v2 tag without a picture */
        buf_t t = { 0 }, fr = { 0 }, tit = { 0 };
        put8(&tit, 0); puts_(&tit, "T");
        id3_frame(&fr, 3, "TIT2", &tit, 0);
        id3_tag(&t, 3, 0, &fr);
        put(&t, f.p, f.n);
        expect(&t, 0x71, 9000, "id3 + flac picture");
        free(f.p); free(p1.p); free(p2.p); free(t.p); free(fr.p); free(tit.p);
    }
    /* Ogg Vorbis: METADATA_BLOCK_PICTURE (base64) in a comment packet spanning pages */
    for (int opus = 0; opus < 2; opus++) {
        buf_t pk[3] = { { 0 } }, fp = { 0 }, enc = { 0 }, o = { 0 };
        if (opus) {
            puts_(&pk[0], "OpusHead"); for (int i = 0; i < 11; i++) put8(&pk[0], 1);
            puts_(&pk[1], "OpusTags");
        } else {
            put8(&pk[0], 1); puts_(&pk[0], "vorbis"); for (int i = 0; i < 23; i++) put8(&pk[0], 1);
            put8(&pk[1], 3); puts_(&pk[1], "vorbis");
        }
        flac_pic(&fp, 3, "image/jpeg", 0x80, 120000);
        puts_(&enc, "METADATA_BLOCK_PICTURE=");
        b64(&enc, &fp);
        le32(&pk[1], 6); puts_(&pk[1], "vendor");
        le32(&pk[1], 2);
        le32(&pk[1], 7); puts_(&pk[1], "TITLE=x");
        le32(&pk[1], (unsigned)enc.n); put(&pk[1], enc.p, enc.n);
        if (!opus) put8(&pk[1], 1);                     /* framing bit */
        put(&pk[2], "setup", 5);
        ogg_packets(&o, pk, 3, 1234);
        expect(&o, 0x80, 120000, opus ? "ogg opus picture" : "ogg vorbis picture");
        for (int i = 0; i < 3; i++) free(pk[i].p);
        free(fp.p); free(enc.p); free(o.p);
    }
    /* Ogg with the legacy COVERART= (raw base64 image) */
    {
        buf_t pk[2] = { { 0 } }, raw = { 0 }, enc = { 0 }, o = { 0 };
        put8(&pk[0], 1); puts_(&pk[0], "vorbis"); for (int i = 0; i < 23; i++) put8(&pk[0], 1);
        put8(&pk[1], 3); puts_(&pk[1], "vorbis");
        picture(&raw, 0x90, 4321);
        puts_(&enc, "coverart=");
        b64(&enc, &raw);
        le32(&pk[1], 0);
        le32(&pk[1], 1);
        le32(&pk[1], (unsigned)enc.n); put(&pk[1], enc.p, enc.n);
        ogg_packets(&o, pk, 2, 9);
        expect(&o, 0x90, 4321, "ogg COVERART");
        free(pk[0].p); free(pk[1].p); free(raw.p); free(enc.p); free(o.p);
    }
    /* MP4: ftyp, mdat, moov > udta > meta(full box) > hdlr, ilst > covr > data */
    {
        buf_t ftyp = { 0 }, mdat = { 0 }, data = { 0 }, covr = { 0 }, nam = { 0 }, ilst = { 0 }, hdlr = { 0 },
              metab = { 0 }, meta = { 0 }, udta = { 0 }, mvhd = { 0 }, moovb = { 0 }, f = { 0 }, namd = { 0 };
        puts_(&ftyp, "M4A "); be32(&ftyp, 0); puts_(&ftyp, "isomM4A ");
        for (int i = 0; i < 500; i++) put8(&mdat, 0x55);
        be32(&data, 13); be32(&data, 0); picture(&data, 0xA0, 6000);
        box(&covr, "data", &data);
        be32(&namd, 1); be32(&namd, 0); puts_(&namd, "Song");
        box(&nam, "\xA9nam", &namd);
        buf_t il = { 0 };
        put(&il, nam.p, nam.n);
        box(&il, "covr", &covr);
        box(&ilst, "ilst", &il);
        for (int i = 0; i < 25; i++) put8(&hdlr, 0);
        be32(&metab, 0);
        box(&metab, "hdlr", &hdlr);
        put(&metab, ilst.p, ilst.n);
        box(&meta, "meta", &metab);
        box(&udta, "udta", &meta);
        for (int i = 0; i < 100; i++) put8(&mvhd, 0);
        box(&moovb, "mvhd", &mvhd);
        put(&moovb, udta.p, udta.n);
        box(&f, "ftyp", &ftyp);
        box(&f, "mdat", &mdat);
        box(&f, "moov", &moovb);
        expect(&f, 0xA0, 6000, "mp4 covr");
        free(ftyp.p); free(mdat.p); free(data.p); free(covr.p); free(nam.p); free(ilst.p); free(hdlr.p);
        free(metab.p); free(meta.p); free(udta.p); free(mvhd.p); free(moovb.p); free(f.p); free(namd.p); free(il.p);
    }
    /* WAV with an "id3 " chunk */
    {
        buf_t w = { 0 }, fr = { 0 }, a1 = { 0 }, t = { 0 };
        apic(&a1, 0, "image/png", 3, "", 0xB0, 999);
        id3_frame(&fr, 3, "APIC", &a1, 0);
        id3_tag(&t, 3, 0, &fr);
        puts_(&w, "RIFF"); le32(&w, 0); puts_(&w, "WAVE");
        puts_(&w, "fmt "); le32(&w, 16); for (int i = 0; i < 16; i++) put8(&w, 1);
        puts_(&w, "data"); le32(&w, 11); for (int i = 0; i < 12; i++) put8(&w, 0);   /* odd + pad */
        puts_(&w, "id3 "); le32(&w, (unsigned)t.n); put(&w, t.p, t.n);
        expect(&w, 0xB0, 999, "wav id3 chunk");
        free(w.p); free(fr.p); free(a1.p); free(t.p);
    }
    /* nothing / truncated / garbage */
    {
        void *d = NULL;
        size_t l;
        static const unsigned char junk[64] = "not an audio file at all";
        CHECK(cz_decoder_cover_mem(junk, sizeof(junk), &d, &l) == -CZ_ENOENT, "junk");
        buf_t fr = { 0 }, a1 = { 0 }, t = { 0 };
        apic(&a1, 0, "image/png", 3, "", 0xC0, 5000);
        id3_frame(&fr, 3, "APIC", &a1, 0);
        id3_tag(&t, 3, 0, &fr);
        for (size_t cut = 0; cut < t.n; cut += 97) {
            int r = cz_decoder_cover_mem(t.p, cut, &d, &l);
            CHECK(r == -CZ_ENOENT, "truncated at %zu: r=%d", cut, r);
            if (r == 0) free(d);
        }
        free(fr.p); free(a1.p); free(t.p);
    }
    printf("cover: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
