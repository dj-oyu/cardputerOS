/* Host unit tests for services/update/upd_core.c (package format, image
 * checks, state file, os.txt / tryboot.txt, boot decisions) and ota_index.c
 * (the online release index).
 *   test_update            run all tests
 *   test_update FILE.czu   parse + fully verify a package made by tools/mkupdate.py
 *                          (exit 0 = valid; prints "build <id> version <v>")
 *   test_update --ostxt A  print the os.txt bytes for slot A (compared with mkimage.py)
 *   test_update --index F  parse a release index made by mkupdate.py --index, print it */
#include "upd_core.h"
#include <cz/update.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(c)) {                                                           \
            fails++;                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);               \
        }                                                                     \
    } while (0)
#define CHECK_EQ(a, b)                                                        \
    do {                                                                      \
        long _a = (long)(a), _b = (long)(b);                                  \
        checks++;                                                             \
        if (_a != _b) {                                                       \
            fails++;                                                          \
            printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #a, _a, _b); \
        }                                                                     \
    } while (0)

#define BUILD "0123456789abcdef"
#define VFULL "CardputerOS 0.2 (Dec 19 2026 12:00:00)"
#define IMG_SIZE (200 * 1024 + 13)

/* a fake kernel image: pseudo random bytes + version string + build marker */
static u8 *make_image(size_t size, int markers, const char *build, bool version)
{
    u8 *b = malloc(size);
    u32 x = 12345;
    for (size_t i = 0; i < size; i++) {
        x = x * 1103515245u + 12345u;
        b[i] = (u8)(x >> 16);
        if (b[i] == 'C')                 /* no accidental marker prefixes */
            b[i] = 'c';
    }
    if (version)
        memcpy(b + 70001, VFULL, sizeof(VFULL));          /* with NUL */
    for (int m = 0; m < markers; m++) {
        char mk[32];
        snprintf(mk, sizeof(mk), "CZBUILDID=%s", build);
        memcpy(b + 100003 + (size_t)m * 4099, mk, strlen(mk) + 1);
    }
    return b;
}

static void make_pkg(u8 *hdr, const u8 *img, size_t size, const char *build)
{
    u8 sha[32];
    cz_sha256(img, size, sha);
    czu_make_header(hdr, size, sha, "0.2", build, VFULL, 1797600000);
}

/* stream the image through upd_img in chunks of `chunk` bytes */
static int scan(const u8 *img, size_t size, size_t chunk, const czu_header_t *h, upd_img_t *c)
{
    upd_img_init(c);
    for (size_t o = 0; o < size; o += chunk)
        upd_img_update(c, img + o, size - o < chunk ? size - o : chunk);
    return upd_img_finish(c, h, NULL);
}

static void resum(u8 *hdr) { cz_sha256(hdr, CZU_HDR_SUM_OFF, hdr + CZU_HDR_SUM_OFF); }

static void test_package(void)
{
    u8 *img = make_image(IMG_SIZE, 1, BUILD, true);
    u8 hdr[CZU_HDR_SIZE], h2[CZU_HDR_SIZE];
    czu_header_t h;
    upd_img_t *c = malloc(sizeof(*c));
    make_pkg(hdr, img, IMG_SIZE, BUILD);

    /* good */
    CHECK_EQ(czu_parse_header(hdr, sizeof(hdr), &h), 0);
    CHECK(!strcmp(h.board, CZU_BOARD) && !strcmp(h.version, "0.2") && !strcmp(h.build, BUILD));
    CHECK(!strcmp(h.version_full, VFULL));
    CHECK_EQ(h.image_size, IMG_SIZE);
    CHECK_EQ(h.header_size, CZU_HDR_SIZE);
    CHECK_EQ(czu_check_size(&h, CZU_HDR_SIZE + IMG_SIZE), 0);
    static const size_t chunks[] = { 1, 7, 13, 64, 4096, 16384, IMG_SIZE };
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        CHECK_EQ(scan(img, IMG_SIZE, chunks[i], &h, c), 0);
        CHECK(!strcmp(c->build, BUILD) && !strcmp(c->version, "0.2") && c->nmarkers == 1);
    }
    /* marker split exactly across a chunk boundary */
    upd_img_init(c);
    upd_img_update(c, img, 100003 + 5);
    upd_img_update(c, img + 100003 + 5, IMG_SIZE - 100003 - 5);
    CHECK_EQ(upd_img_finish(c, &h, NULL), 0);

    /* truncated / too long */
    CHECK_EQ(czu_check_size(&h, CZU_HDR_SIZE + IMG_SIZE - 1), CZU_ERR_TRUNCATED);
    CHECK_EQ(czu_check_size(&h, CZU_HDR_SIZE + IMG_SIZE + 1), CZU_ERR_TRUNCATED);
    CHECK_EQ(czu_parse_header(hdr, 100, &h), CZU_ERR_SHORT);
    CHECK_EQ(czu_parse_header(hdr, sizeof(hdr), &h), 0);
    CHECK_EQ(scan(img, IMG_SIZE - 4096, 4096, &h, c), CZU_ERR_TRUNCATED);

    /* bad image hash */
    img[5000] ^= 1;
    CHECK_EQ(scan(img, IMG_SIZE, 4096, &h, c), CZU_ERR_HASH);
    img[5000] ^= 1;

    /* wrong board (valid checksum) / corrupt header (checksum) */
    memcpy(h2, hdr, sizeof(h2));
    memset(h2 + CZU_OFF_BOARD, 0, 32);
    strcpy((char *)h2 + CZU_OFF_BOARD, "cardputer-adv");
    resum(h2);
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_BOARD);
    memcpy(h2, hdr, sizeof(h2));
    h2[CZU_OFF_VERSION] = '9';
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_HDRSUM);

    /* bad headers */
    memcpy(h2, hdr, sizeof(h2));
    h2[0] = 'X';
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_MAGIC);
    memcpy(h2, hdr, sizeof(h2));
    h2[CZU_OFF_FORMAT] = 3;
    resum(h2);
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_FORMAT);
    memcpy(h2, hdr, sizeof(h2));
    h2[CZU_OFF_HDRSIZE] = 100;
    resum(h2);
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_FORMAT);
    memcpy(h2, hdr, sizeof(h2));
    h2[CZU_OFF_TYPE] = 7;
    resum(h2);
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_TYPE);
    memcpy(h2, hdr, sizeof(h2));
    memset(h2 + CZU_OFF_IMGSIZE, 0, 8);
    h2[CZU_OFF_IMGSIZE + 1] = 1;            /* 256 bytes */
    resum(h2);
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_SIZE);
    memcpy(h2, hdr, sizeof(h2));
    memcpy(h2 + CZU_OFF_BUILD, "0123456789ABCDEF", 16);   /* upper case: invalid */
    resum(h2);
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &h), CZU_ERR_BUILD);
    memcpy(h2, hdr, sizeof(h2));
    memset(h2 + CZU_OFF_BOARD, 'x', 32);    /* unterminated string */
    resum(h2);
    CHECK(czu_parse_header(h2, sizeof(h2), &h) != 0);

    /* image checks */
    CHECK_EQ(czu_parse_header(hdr, sizeof(hdr), &h), 0);
    u8 *i0 = make_image(IMG_SIZE, 0, BUILD, true);        /* no marker */
    CHECK_EQ(scan(i0, IMG_SIZE, 4096, NULL, c), CZU_ERR_MARKER);
    u8 *i2 = make_image(IMG_SIZE, 2, BUILD, true);        /* two markers */
    CHECK_EQ(scan(i2, IMG_SIZE, 4096, NULL, c), CZU_ERR_MARKER);
    u8 *iz = make_image(IMG_SIZE, 1, "0000000000000000", true);   /* unstamped */
    CHECK_EQ(scan(iz, IMG_SIZE, 4096, NULL, c), CZU_ERR_MARKER);
    u8 *io = make_image(IMG_SIZE, 1, "fedcba9876543210", true);   /* other build */
    make_pkg(h2, io, IMG_SIZE, BUILD);                    /* header claims BUILD */
    czu_header_t ho;
    CHECK_EQ(czu_parse_header(h2, sizeof(h2), &ho), 0);
    CHECK_EQ(scan(io, IMG_SIZE, 4096, &ho, c), CZU_ERR_MARKER);
    u8 *iv = make_image(IMG_SIZE, 1, BUILD, false);       /* no version string */
    CHECK_EQ(scan(iv, IMG_SIZE, 4096, NULL, c), CZU_ERR_IMAGE);
    CHECK_EQ(scan(img, 32 * 1024, 4096, NULL, c), CZU_ERR_SIZE);   /* too small */
    /* aarch64 Image header claiming fewer bytes than the file */
    u8 *ia = make_image(IMG_SIZE, 1, BUILD, true);
    memcpy(ia + 56, "ARM\x64", 4);
    memset(ia + 16, 0, 8);
    ia[18] = 1;                              /* image_size = 65536 */
    CHECK_EQ(scan(ia, IMG_SIZE, 4096, NULL, c), CZU_ERR_IMAGE);
    ia[18] = 0;
    ia[19] = 1;                              /* 16 MiB: fine */
    CHECK_EQ(scan(ia, IMG_SIZE, 4096, NULL, c), 0);
    for (int e = 1; e < CZU_ERR_MAX; e++)
        CHECK(czu_strerror(e) && czu_strerror(e)[0]);
    free(i0); free(i2); free(iz); free(io); free(iv); free(ia); free(img); free(c);
}

static void test_ids(void)
{
    char v[33];
    CHECK(upd_build_valid(BUILD));
    CHECK(!upd_build_valid("0000000000000000"));
    CHECK(!upd_build_valid("0123456789abcde"));
    CHECK(!upd_build_valid("0123456789abcdef0"));
    CHECK(!upd_build_valid("0123456789abcdeg"));
    CHECK(!upd_build_valid(""));
    CHECK(upd_short_version(VFULL, v, sizeof(v)) && !strcmp(v, "0.2"));
    CHECK(upd_short_version("CardputerOS 1.10-rc2 (x)", v, sizeof(v)) && !strcmp(v, "1.10-rc2"));
}

static void test_ostxt(void)
{
    char a[UPD_OSTXT_SIZE], b[UPD_OSTXT_SIZE];
    upd_ostxt_format('A', a);
    upd_ostxt_format('B', b);
    CHECK(!memcmp(a, "kernel=kernel8.img\n", 19));
    CHECK(!memcmp(b, "kernel=kernel8b.img\n", 20));
    CHECK(a[UPD_OSTXT_SIZE - 1] == '\n' && b[UPD_OSTXT_SIZE - 1] == '\n');
    CHECK(!memchr(a, 0, UPD_OSTXT_SIZE) && !memchr(b, 0, UPD_OSTXT_SIZE));   /* exactly 64 bytes of text */
    CHECK_EQ(upd_ostxt_parse(a, sizeof(a)), 'A');
    CHECK_EQ(upd_ostxt_parse(b, sizeof(b)), 'B');
    /* hand-edited on a PC */
    const char *t1 = "# edited\r\nkernel=kernel8b.img\r\n";
    CHECK_EQ(upd_ostxt_parse(t1, strlen(t1)), 'B');
    const char *t2 = "kernel=kernel8b.img\nkernel=kernel8.img\n";            /* last wins */
    CHECK_EQ(upd_ostxt_parse(t2, strlen(t2)), 'A');
    const char *t3 = "kernel=linux.img\n";
    CHECK_EQ(upd_ostxt_parse(t3, strlen(t3)), 0);
    CHECK_EQ(upd_ostxt_parse("", 0), 0);
    CHECK_EQ(upd_ostxt_parse("kernel=kernel8b.img", 19), 'B');                 /* no newline */
    CHECK(!strcmp(upd_slot_file('A'), "kernel8.img") && !strcmp(upd_slot_file('B'), "kernel8b.img"));
    CHECK(upd_other_slot('A') == 'B' && upd_other_slot('B') == 'A');
}

static void test_tryboot(void)
{
    const char *cfg = "# comment\n[all]\narm_64bit=1\n# kernel=foo\nkernel=kernel8.img\n"
                      "kernel_address=0x80000\n\n[pi4]\narm_boost=1\n[all]\ngpu_mem=16\n"
                      "include extra.txt\ninclude   os.txt\n";
    char out[1024];
    int n = upd_tryboot_format(cfg, strlen(cfg), 'B', out, sizeof(out));
    CHECK(n > 0 && (size_t)n == strlen(out));
    CHECK(strstr(out, "arm_64bit=1\n") && strstr(out, "kernel_address=0x80000\n") && strstr(out, "gpu_mem=16\n"));
    CHECK(strstr(out, "[pi4]\narm_boost=1\n[all]\n") != NULL);
    CHECK(strstr(out, "include extra.txt\n") != NULL);
    CHECK(!strstr(out, "os.txt") && !strstr(out, "kernel=kernel8.img") && !strstr(out, "comment"));
    const char *tail = "[all]\nkernel=kernel8b.img\n";
    CHECK(n >= (int)strlen(tail) && !strcmp(out + n - strlen(tail), tail));
    n = upd_tryboot_format(cfg, strlen(cfg), 'A', out, sizeof(out));
    CHECK(n > 0 && strstr(out, "[all]\nkernel=kernel8.img\n"));
    CHECK_EQ(upd_tryboot_format(cfg, strlen(cfg), 'B', out, 40), -1);        /* too small */
}

static void test_state(void)
{
    upd_state_t s, t;
    char buf[1024];
    upd_state_clear(&s);
    s.state = UPD_ST_TRIAL;
    s.slot = 'B';
    strcpy(s.build, BUILD);
    strcpy(s.version, "0.2");
    s.prev_slot = 'A';
    strcpy(s.prev_build, "fedcba9876543210");
    strcpy(s.prev_version, "0.1");
    s.tryboot = 1;
    s.tries = 2;
    s.time = 1797600000;
    strcpy(s.package, "/sd/cardputeros-0.2-update.czu");
    strcpy(s.reason, "");
    int n = upd_state_format(&s, buf, sizeof(buf));
    CHECK(n > 0);
    CHECK_EQ(upd_state_parse(buf, (size_t)n, &t), 0);
    CHECK(t.state == UPD_ST_TRIAL && t.slot == 'B' && !strcmp(t.build, BUILD) && !strcmp(t.version, "0.2"));
    CHECK(t.prev_slot == 'A' && !strcmp(t.prev_build, "fedcba9876543210") && !strcmp(t.prev_version, "0.1"));
    CHECK(t.tryboot == 1 && t.tries == 2 && t.time == 1797600000);
    CHECK(!strcmp(t.package, s.package));
    CHECK_EQ(upd_state_format(&s, buf, 40), -1);

    const char *crlf = "# x\r\nstate=failed\r\nslot=A\r\nbuild=" BUILD "\r\nreason=the new kernel crashed\r\n"
                       "junk line\r\nunknown=1\r\n";
    CHECK_EQ(upd_state_parse(crlf, strlen(crlf), &t), 0);
    CHECK(t.state == UPD_ST_FAILED && t.slot == 'A' && !strcmp(t.build, BUILD));
    CHECK(!strcmp(t.reason, "the new kernel crashed"));
    CHECK_EQ(upd_state_parse("slot=A\n", 7, &t), -1);                         /* no state= */
    CHECK_EQ(upd_state_parse("state=bogus\n", 12, &t), -1);
    for (int st = UPD_ST_NONE; st <= UPD_ST_ROLLEDBACK; st++) {
        char line[64];
        snprintf(line, sizeof(line), "state=%s\n", upd_state_name(st));
        CHECK_EQ(upd_state_parse(line, strlen(line), &t), 0);
        CHECK_EQ(t.state, st);
    }

    /* boot decisions */
    s.state = UPD_ST_TRIAL;
    CHECK_EQ(upd_boot_decide(&s, BUILD), UPD_BOOT_TRIAL);                    /* new kernel boots */
    CHECK_EQ(upd_boot_decide(&s, "fedcba9876543210"), UPD_BOOT_FAILED);      /* old kernel is back */
    CHECK_EQ(upd_boot_decide(&s, "0000000000000000"), UPD_BOOT_FAILED);
    s.state = UPD_ST_COMMITTED;
    CHECK_EQ(upd_boot_decide(&s, BUILD), UPD_BOOT_NOTHING);
    s.state = UPD_ST_FAILED;
    CHECK_EQ(upd_boot_decide(&s, "fedcba9876543210"), UPD_BOOT_NOTHING);
    upd_state_clear(&s);
    CHECK_EQ(upd_boot_decide(&s, BUILD), UPD_BOOT_NOTHING);
    s.state = UPD_ST_TRIAL;                                                   /* trial without build */
    CHECK_EQ(upd_boot_decide(&s, BUILD), UPD_BOOT_FAILED);

    /* rollback eligibility */
    const char *why;
    CHECK(upd_rollback_ok("fedcba9876543210", BUILD, &why) && why == NULL);
    CHECK(!upd_rollback_ok("", BUILD, &why) && why);
    CHECK(!upd_rollback_ok(BUILD, BUILD, &why) && why);
    CHECK(!upd_rollback_ok("0000000000000000", BUILD, &why) && why);
    CHECK(!upd_rollback_ok("nothex", BUILD, &why) && why);
}

static void test_pick(void)
{
    upd_cand_t c[5] = {
        { "a.czu", 0, "1111111111111111", 100 },
        { "b.czu", 0, "2222222222222222", 300 },
        { "c.czu", CZU_ERR_HASH, "3333333333333333", 900 },
        { "d.czu", 0, "4444444444444444", 200 },
        { "e.czu", 0, "5555555555555555", 300 },
    };
    CHECK_EQ(upd_pick(c, 5, "9999999999999999", NULL), 4);       /* newest valid, tie -> later name */
    CHECK_EQ(upd_pick(c, 5, "5555555555555555", NULL), 1);       /* skip running */
    CHECK_EQ(upd_pick(c, 5, "5555555555555555", "2222222222222222"), 3);   /* skip failed build */
    CHECK_EQ(upd_pick(c, 1, "1111111111111111", NULL), -1);
    CHECK_EQ(upd_pick(c, 0, NULL, NULL), -1);
    CHECK(upd_is_pkg_name("cardputeros-0.2-update.czu"));
    CHECK(upd_is_pkg_name("UPDATE.CZU"));
    CHECK(!upd_is_pkg_name("._cardputeros-0.2-update.czu"));     /* macOS AppleDouble */
    CHECK(!upd_is_pkg_name(".x.czu.part"));                      /* usbupdate temp file */
    CHECK(!upd_is_pkg_name("x.czu.part"));
    CHECK(!upd_is_pkg_name("kernel8.img"));
    CHECK(!upd_is_pkg_name(".czu"));
}

/* verify a package file produced by tools/mkupdate.py */
static int check_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    u8 hdr[CZU_HDR_SIZE];
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    czu_header_t h;
    int r = czu_parse_header(hdr, n, &h);
    if (!r) {
        fseek(f, 0, SEEK_END);
        r = czu_check_size(&h, (u64)ftell(f));
    }
    if (!r) {
        upd_img_t *c = malloc(sizeof(*c));
        static u8 buf[65536];
        upd_img_init(c);
        fseek(f, (long)h.header_size, SEEK_SET);
        while (c->pos < h.image_size) {
            u64 left = h.image_size - c->pos;
            n = fread(buf, 1, left < sizeof(buf) ? (size_t)left : sizeof(buf), f);
            if (!n) break;
            upd_img_update(c, buf, n);
        }
        r = upd_img_finish(c, &h, NULL);
        if (!r && h.probe_size) {
            cz_sha256_ctx sha;
            u8 sum[32];
            cz_sha256_init(&sha);
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
                cz_sha256_update(&sha, buf, n);
            cz_sha256_final(&sha, sum);
            if (memcmp(c->tool_sha, sum, 32)) r = CZU_ERR_HASH;
        }
        free(c);
    }
    fclose(f);
    if (r) {
        printf("%s: %s\n", path, czu_strerror(r));
        return 1;
    }
    printf("build %s version %s\n", h.build, h.version);
    return 0;
}

/* ---- the online release index (ota_index.c) ------------------------------------------ */
#define SHA_A "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
static int parse(const char *text, cz_ota_index_t *ix, char *err)
{
    memset(ix, 0x5a, sizeof(*ix));
    snprintf(ix->url, sizeof(ix->url), "https://example.org/r/latest/index.txt");
    return cz_ota_parse(text, strlen(text), ix, err, 160);
}

static void test_index(void)
{
    static cz_ota_index_t ix;
    char err[160], out[300];
    const char *good =
        "# comment\r\n"
        "format = 1\r\n"
        "  os.version = 0.3\n"
        "os.build=0123456789abcdef\n"
        "os.file = cardputeros-0.3-update.czu\n"
        "os.size = 2895912\n"
        "os.sha256 = " SHA_A "\n"
        "os.time = 1766400000\n"
        "os.future_key = whatever\n"
        "\n"
        "app.hello.title = Hello World  \n"
        "app.hello.abi = 1\n"
        "app.hello.file = hello.elf\n"
        "app.hello.size = 9688\n"
        "app.hello.sha256 = " SHA_A "\n"
        "app.half.file = half.elf\n"                       /* no size / sha: dropped */
        "app.notitle.file = https://cdn.example.org/x/notitle.elf?sig=1\n"
        "app.notitle.size = 1\n"
        "app.notitle.sha256 = " SHA_A "\n"
        "something.else = ignored";                          /* no final newline */
    CHECK_EQ(parse(good, &ix, err), 0);
    CHECK(!strcmp(ix.url, "https://example.org/r/latest/index.txt"));   /* kept */
    CHECK(ix.os_valid && !ix.os_new);
    CHECK(!strcmp(ix.version, "0.3") && !strcmp(ix.build, "0123456789abcdef"));
    CHECK(!strcmp(ix.file, "cardputeros-0.3-update.czu"));
    CHECK(ix.size == 2895912 && ix.time == 1766400000 && ix.sha256[0] == 0x00 && ix.sha256[1] == 0x11 &&
          ix.sha256[31] == 0xff);
    CHECK_EQ(ix.napps, 2);
    CHECK(!strcmp(ix.apps[0].id, "hello") && !strcmp(ix.apps[0].title, "Hello World"));
    CHECK(ix.apps[0].abi == 1 && ix.apps[0].size == 9688 && ix.apps[0].state == 0);
    CHECK(!strcmp(ix.apps[1].id, "notitle") && !strcmp(ix.apps[1].title, "notitle") && ix.apps[1].abi == -1);

    /* rejected indexes */
    CHECK(parse("os.version = 1\n", &ix, err) < 0 && strstr(err, "format"));
    CHECK(parse("format = 2\n", &ix, err) < 0 && strstr(err, "newer"));
    CHECK(parse("format = 1\nno equals sign\n", &ix, err) < 0 && strstr(err, "line 2"));
    CHECK(parse("format = 1\nos.size = 12x\n", &ix, err) < 0);
    CHECK(parse("format = 1\nos.size = 99999999999999999999999\n", &ix, err) < 0);
    CHECK(parse("format = 1\nos.sha256 = 0011\n", &ix, err) < 0);
    CHECK(parse("format = 1\nos.build = 0123456789abcdeg\n", &ix, err) < 0);
    CHECK(parse("format = 1\nos.file = ../kernel8.img\n", &ix, err) < 0);
    CHECK(parse("format = 1\nos.file = .hidden.czu\n", &ix, err) < 0);
    CHECK(parse("format = 1\napp.Hello.file = a.elf\n", &ix, err) < 0);        /* ids: lower case */
    CHECK(parse("format = 1\napp..file = a.elf\n", &ix, err) < 0);
    CHECK(parse("format = 1\napp.x.file = a.txt\n", &ix, err) < 0);            /* not .elf */
    CHECK(parse("format = 1\napp.x.file = sub/a.elf\n", &ix, err) < 0);
    CHECK(parse("format = 1\napp.x.file = ..\\a.elf\n", &ix, err) < 0);
    char longline[400];
    memset(longline, 'a', sizeof(longline));
    memcpy(longline, "format = 1\nx=", 13);
    longline[sizeof(longline) - 1] = 0;
    CHECK(parse(longline, &ix, err) < 0 && strstr(err, "too long"));
    /* OS entry incomplete: no os_valid */
    CHECK(parse("format = 1\nos.build = 0123456789abcdef\nos.file = a.czu\nos.size = 5\n", &ix, err) == 0 &&
          !ix.os_valid);
    /* more apps than we keep: the rest are skipped, not an error */
    char many[8192];
    int w = snprintf(many, sizeof(many), "format = 1\n");
    for (int i = 0; i < CZ_OTA_MAX_APPS + 5; i++)
        w += snprintf(many + w, sizeof(many) - (size_t)w,
                      "app.a%d.file = a%d.elf\napp.a%d.size = 1\napp.a%d.sha256 = " SHA_A "\n", i, i, i, i);
    CHECK(parse(many, &ix, err) == 0 && ix.napps == CZ_OTA_MAX_APPS);

    /* URLs of files */
    CHECK(cz_ota_file_url("https://github.com/o/r/releases/latest/download/cardputeros-index.txt", "x.czu", out,
                          sizeof(out)) == 0 &&
          !strcmp(out, "https://github.com/o/r/releases/latest/download/x.czu"));
    CHECK(cz_ota_file_url("http://10.0.2.2:8000/index.txt", "hello.elf", out, sizeof(out)) == 0 &&
          !strcmp(out, "http://10.0.2.2:8000/hello.elf"));
    CHECK(cz_ota_file_url("https://a.org/i.txt", "https://b.org/y.elf", out, sizeof(out)) == 0 &&
          !strcmp(out, "https://b.org/y.elf"));
    CHECK(cz_ota_file_url("https://a.org", "y.elf", out, sizeof(out)) < 0);         /* no path */
    CHECK(cz_ota_file_url("https://a.org/i.txt", "y.elf", out, 10) < 0);
    /* local names */
    CHECK(cz_ota_local_name("hello.elf", out, sizeof(out)) && !strcmp(out, "hello.elf"));
    CHECK(cz_ota_local_name("https://b.org/p/y.elf?a=b#c", out, sizeof(out)) && !strcmp(out, "y.elf"));
    CHECK(!cz_ota_local_name("https://b.org/", out, sizeof(out)));
    CHECK(!cz_ota_local_name("https://b.org/p/..?x", out, sizeof(out)));
    CHECK(!cz_ota_local_name("a:b.elf", out, sizeof(out)));
    CHECK(!cz_ota_local_name("", out, sizeof(out)));
    CHECK(!cz_ota_local_name("a.elf", out, 4));
}

/* parse an index made by tools/mkupdate.py --index, print what was understood */
static int check_index(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 2;
    static char text[65536];
    size_t n = fread(text, 1, sizeof(text), f);
    fclose(f);
    static cz_ota_index_t ix;
    char err[160];
    if (cz_ota_parse(text, n, &ix, err, sizeof(err)) < 0) {
        printf("ERR %s\n", err);
        return 1;
    }
    printf("os %d %s %s %s %llu\n", ix.os_valid, ix.version, ix.build, ix.file, (unsigned long long)ix.size);
    for (int i = 0; i < ix.napps; i++) {
        printf("app %s|%s|%d|%s|%llu|", ix.apps[i].id, ix.apps[i].title, ix.apps[i].abi, ix.apps[i].file,
               (unsigned long long)ix.apps[i].size);
        for (int k = 0; k < 32; k++)
            printf("%02x", ix.apps[i].sha256[k]);
        printf("\n");
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "--index"))
        return check_index(argv[2]);
    if (argc > 2 && !strcmp(argv[1], "--ostxt")) {      /* raw os.txt bytes (run.sh compares) */
        char o[UPD_OSTXT_SIZE];
        upd_ostxt_format(argv[2][0], o);
        fwrite(o, 1, sizeof(o), stdout);
        return 0;
    }
    if (argc > 1)
        return check_file(argv[1]);
    test_package();
    test_ids();
    test_ostxt();
    test_tryboot();
    test_state();
    test_pick();
    test_index();
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "OK", checks, fails);
    return fails ? 1 : 0;
}
