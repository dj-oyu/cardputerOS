/* A hand-made package, then every way to break it that we could think of. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "czapp.h"

#define ABI 7
static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

typedef struct {
    czapp_hdr_t h;
    czapp_cmd_t cmd[1];
    char        str[32];
    czapp_imp_t imp[2];
    czapp_rel_t rel[2];
    czapp_fix_t fix[3];
    u64         img[8];
} pkg_t;

static void seal(pkg_t *p)
{
    p->h.crc = 0;
    p->h.crc = czapp_crc32(0, p, sizeof(*p));
}

static pkg_t good(void)
{
    pkg_t p;
    memset(&p, 0, sizeof(p));
    memcpy(p.h.magic, CZAPP_MAGIC, 8);
    p.h.abi = ABI;
    p.h.file_size = sizeof(p);
    strcpy(p.h.id, "demo_1");
    strcpy(p.h.title, "Demo");
    strcpy(p.h.version, "1.0");
#define TAB(f, n) p.h.f##_off = offsetof(pkg_t, f); p.h.f##_count = n
    TAB(cmd, 1);
    TAB(imp, 2);
    TAB(rel, 2);
    TAB(fix, 3);
    p.h.str_off = offsetof(pkg_t, str);
    p.h.str_size = sizeof(p.str);
    p.h.img_off = offsetof(pkg_t, img);
    p.h.img_size = sizeof(p.img);
    p.h.mem_size = sizeof(p.img) + 64;
    p.h.main = 4;
    memcpy(p.str, "\0alpha\0omega\0run", 16);
    p.cmd[0] = (czapp_cmd_t){ 13, 1, 8, 0 };
    p.imp[0] = (czapp_imp_t){ czapp_hash("alpha"), 1, 0 };
    p.imp[1] = (czapp_imp_t){ czapp_hash("omega"), 7, 1 };
    p.rel[0] = (czapp_rel_t){ 16, 60 };
    p.rel[1] = (czapp_rel_t){ 24, sizeof(p.img) + 64 };       /* one past the end is fine */
    p.fix[0] = (czapp_fix_t){ 32, 0, 0 };
    p.fix[1] = (czapp_fix_t){ 40, 0, -8 };
    p.fix[2] = (czapp_fix_t){ 48, 1, 16 };
    for (int i = 0; i < 8; i++)
        p.img[i] = 0x1111111111111111ull * (u64)i;
    seal(&p);
    return p;
}

static const char *chk(pkg_t p)       /* with a valid checksum */
{
    seal(&p);
    return czapp_check((const u8 *)&p, sizeof(p), ABI);
}

int main(int argc, char **argv)
{
    CHECK(czapp_crc32(0, "123456789", 9) == 0xcbf43926);
    CHECK(czapp_crc32(czapp_crc32(0, "1234", 4), "56789", 5) == 0xcbf43926);
    CHECK(czapp_hash("") == 0xcbf29ce484222325ull && czapp_hash("a") == 0xaf63dc4c8601ec8cull);

    czapp_export_t tab[] = { { 5, 50 }, { 9, 90 }, { czapp_hash("alpha"), 0x1000 }, { ~0ull, 1 } };
    CHECK(czapp_lookup(tab, 4, 5) == 50 && czapp_lookup(tab, 4, 9) == 90 && czapp_lookup(tab, 4, ~0ull) == 1);
    CHECK(czapp_lookup(tab, 4, 0) == 0 && czapp_lookup(tab, 4, 7) == 0 && czapp_lookup(tab, 0, 5) == 0);

    pkg_t p = good();
    CHECK(czapp_check((const u8 *)&p, sizeof(p), ABI) == NULL);
    CHECK(czapp_missing((const u8 *)&p, tab, 4) == NULL);     /* omega is weak */
    const char *m = czapp_missing((const u8 *)&p, tab, 2);
    CHECK(m && strcmp(m, "alpha") == 0);
    u64 mem[16];
    memset(mem, 0xee, sizeof(mem));
    czapp_link((const u8 *)&p, (u8 *)mem, tab, 4);
    CHECK(mem[1] == p.img[1] && mem[7] == p.img[7]);
    CHECK(mem[2] == (u64)(uintptr_t)mem + 60 && mem[3] == (u64)(uintptr_t)mem + 128);
    CHECK(mem[4] == 0x1000 && mem[5] == 0xff8 && mem[6] == 0);
    CHECK(mem[8] == 0 && mem[15] == 0);

#define BAD(stmt) do { p = good(); stmt; CHECK(chk(p) != NULL); } while (0)
    BAD(p.h.magic[7]++);
    BAD(p.h.abi++);
    BAD(p.h.abi--);
    BAD(p.h.file_size++);
    BAD(p.h.id[0] = 0);
    BAD(memset(p.h.id, 'a', sizeof(p.h.id)));
    BAD(strcpy(p.h.id, "../x"));
    BAD(strcpy(p.h.id, "Up"));
    BAD(memset(p.h.title, 'a', sizeof(p.h.title)));
    BAD(memset(p.h.version, 'a', sizeof(p.h.version)));
    BAD(p.h.mem_size = p.h.img_size - 8);
    BAD(p.h.mem_size = 0xfffffff0);
    BAD(p.h.main = p.h.img_size);
    BAD(p.h.main = 2);
    BAD(p.h.img_off += 8);
    BAD(p.h.img_size = 0xfffffff8; p.h.mem_size = 0xfffffff8);
    BAD(p.h.rel_count = 0x20000000);
    BAD(p.h.imp_count = 0x10000000);
    BAD(p.h.fix_off = 0xfffffff8);
    BAD(p.h.fix_off += 4);
    BAD(p.h.cmd_off = 0);
    BAD(p.h.cmd_count = 9);
    BAD(p.h.str_size = 0);
    BAD(p.h.icon_off = 192);
    BAD(p.str[31] = 'x');
    BAD(p.rel[0].slot = 60);
    BAD(p.rel[0].slot = 64);
    BAD(p.rel[0].slot = 0xfffffff8);
    BAD(p.rel[0].target = p.h.mem_size + 1);
    BAD(p.fix[0].slot = 64);
    BAD(p.fix[0].slot = 1);
    BAD(p.fix[0].imp = 2);
    BAD(p.imp[0].name = 32);
    BAD(p.cmd[0].name = 32);
    BAD(p.cmd[0].help = 32);
    BAD(p.cmd[0].fn = 64);
    BAD(p.cmd[0].fn = 1);
    for (size_t n = 0; n < sizeof(p); n++) {                  /* cut off anywhere */
        p = good();
        u8 *cut = malloc(n + 1);
        memcpy(cut, &p, n);
        if (n >= sizeof(czapp_hdr_t))
            CHECK(czapp_check(cut, n, ABI) != NULL);
        else
            CHECK(czapp_check_header((const czapp_hdr_t *)&p, n, ABI) != NULL);
        free(cut);
    }

    /* random damage behind a correct checksum: refused, or linked in bounds */
    srand(1);
    int linked = 0;
    for (int i = 0; i < 200000; i++) {
        p = good();
        for (int k = rand() % 3; k >= 0; k--)
            ((u8 *)&p)[rand() % (int)sizeof(p)] = (u8)(rand() % 4 ? rand() : 0);
        seal(&p);
        if (czapp_check((const u8 *)&p, sizeof(p), ABI) || p.h.mem_size > 65536)
            continue;
        u8 *im = aligned_alloc(64, (p.h.mem_size + 63) & ~63u);
        czapp_missing((const u8 *)&p, tab, 4);
        czapp_link((const u8 *)&p, im, tab, 4);
        free(im);
        linked++;
    }
    CHECK(linked > 1000);

    for (int i = 1; i < argc; i++) {                          /* real packages */
        FILE *f = fopen(argv[i], "rb");
        static u64 buf[1 << 17];
        size_t n = f ? fread(buf, 1, sizeof(buf), f) : 0;
        if (f)
            fclose(f);
        const char *e = czapp_check((const u8 *)buf, n, n >= 12 ? ((const czapp_hdr_t *)buf)->abi : 0);
        printf("%s: %s\n", argv[i], e ? e : "ok");
        CHECK(!e);
    }
    printf("czapp: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
