/* Partition table parser (drivers/storage/sd_part.c): good tables, every kind
 * of damage, and random damage.  The disk is a sparse map of sectors, so that
 * big disks cost nothing, and reads outside the disk are caught.            */
#include "sd_part.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKEQ(e, w) do { long long v_ = (long long)(e), w_ = (long long)(w); checks++; if (v_ != w_) { fails++; \
    printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #e, v_, w_); } } while (0)

#define MAXS 700
static struct { u64 lba; u8 d[512]; } disk[MAXS];
static int ndisk;
static u64 blocks, bad_lba;
static int reads, wild;

static u8 *sect(u64 lba)
{
    for (int i = 0; i < ndisk; i++)
        if (disk[i].lba == lba)
            return disk[i].d;
    if (ndisk == MAXS)
        abort();
    disk[ndisk].lba = lba;
    memset(disk[ndisk].d, 0, 512);
    return disk[ndisk++].d;
}

static int rd(void *ctx, u64 lba, u32 n, void *buf)
{
    (void)ctx;
    reads++;
    if (lba >= blocks || n > blocks - lba) {
        wild++;
        return -CZ_EINVAL;
    }
    for (u32 k = 0; k < n; k++) {
        if (bad_lba && lba + k == bad_lba)
            return -CZ_EIO;
        u8 *p = (u8 *)buf + 512 * k;
        memset(p, 0, 512);
        for (int i = 0; i < ndisk; i++)
            if (disk[i].lba == lba + k)
                memcpy(p, disk[i].d, 512);
    }
    return 0;
}

static void w32(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void w64(u8 *p, u64 v) { w32(p, (u32)v); w32(p + 4, (u32)(v >> 32)); }
static const u8 DATA[16] = { 0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 };
static const u8 ESP[16] = { 0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B };
static const u8 LINUX[16] = { 0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47, 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4 };

typedef struct { const u8 *type; u64 first, last; } ent_t;
static u32 g_entries, g_esize;

static void mbr_entry(int i, u8 type, u32 start, u32 count)
{
    u8 *s = sect(0);
    s[446 + 16 * i + 4] = type;
    w32(s + 446 + 16 * i + 8, start);
    w32(s + 446 + 16 * i + 12, count);
    s[510] = 0x55;
    s[511] = 0xAA;
}

static void fix_hdr(u64 lba)
{
    u8 *h = sect(lba);
    w32(h + 16, 0);
    u32 c = sd_part_crc32(0, h, 92);
    w32(h + 16, c);
}

static u32 array_crc(u64 lba)
{
    u32 crc = 0;
    size_t left = (size_t)g_entries * g_esize;
    for (; left; lba++) {
        size_t n = left < 512 ? left : 512;
        crc = sd_part_crc32(crc, sect(lba), n);
        left -= n;
    }
    return crc;
}

static void gpt_copy(u64 at, u64 alt, u64 arr, const ent_t *e, int n)
{
    u64 as = ((u64)g_entries * g_esize + 511) / 512;
    for (int i = 0; i < n; i++) {
        size_t off = (size_t)i * g_esize;
        u8 *p = sect(arr + off / 512) + off % 512;
        memcpy(p, e[i].type, 16);
        p[16] = (u8)(i + 1);
        w64(p + 32, e[i].first);
        w64(p + 40, e[i].last);
    }
    u8 *h = sect(at);
    memcpy(h, "EFI PART", 8);
    w32(h + 8, 0x10000);
    w32(h + 12, 92);
    w64(h + 24, at);
    w64(h + 32, alt);
    w64(h + 40, 2 + as);
    w64(h + 48, blocks - 2 - as);
    w64(h + 72, arr);
    w32(h + 80, g_entries);
    w32(h + 84, g_esize);
    w32(h + 88, array_crc(arr));
    fix_hdr(at);
}

static void gpt(u64 nblk, const ent_t *e, int n)
{
    ndisk = 0;
    blocks = nblk;
    bad_lba = 0;
    mbr_entry(0, 0xEE, 1, nblk - 1 > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)(nblk - 1));
    u64 as = ((u64)g_entries * g_esize + 511) / 512;
    gpt_copy(1, nblk - 1, 2, e, n);
    gpt_copy(nblk - 1, 1, nblk - 1 - as, e, n);
}

static sd_part_t out[5];
static sd_table_info_t ti;
static u8 *work;
static int scan(void)
{
    reads = wild = 0;
    memset(out, 0xEE, sizeof out);
    return sd_part_scan(rd, NULL, blocks, out, 5, &ti, work);
}

static const ent_t two[] = { { ESP, 2048, 206847 }, { DATA, 206848, 1000000 } };
#define DISK 2000000u

static void test_gpt(void)
{
    g_entries = 128;
    g_esize = 128;
    CHECKEQ(sd_part_crc32(0, "123456789", 9), 0xCBF43926);
    gpt(DISK, two, 2);
    CHECKEQ(scan(), 2);
    CHECKEQ(ti.table, SD_TABLE_GPT);
    CHECK(!ti.gpt_backup && !ti.ignored && !ti.note[0] && !wild);
    CHECK(out[0].num == 1 && out[0].kind == SD_PART_ESP && out[0].start == 2048 && out[0].count == 204800);
    CHECK(out[1].num == 2 && out[1].kind == SD_PART_DATA && out[1].start == 206848);
    /* more than 2 TiB */
    ent_t big = { DATA, 0x1FFFFFFF0ull, 0x200000FFFull };
    gpt(0x300000000ull, &big, 1);
    CHECKEQ(scan(), 1);
    CHECK(out[0].start == 0x1FFFFFFF0ull && out[0].count == 0x1010);
    /* other entry sizes and counts */
    static const u32 geo[][2] = { { 128, 256 }, { 4, 128 }, { 16, 4096 }, { 1, 512 }, { 1024, 128 }, { 5, 128 } };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(geo); i++) {
        g_entries = geo[i][0];
        g_esize = geo[i][1];
        gpt(DISK, two, CZ_MIN(2, (int)g_entries));
        CHECKEQ(scan(), CZ_MIN(2, (int)g_entries));
        CHECKEQ(ti.table, SD_TABLE_GPT);
    }
    g_entries = 128;
    g_esize = 128;
    /* other types are left alone; more partitions than room: data first */
    ent_t many[8];
    for (int i = 0; i < 8; i++)
        many[i] = (ent_t){ i < 4 ? ESP : i == 4 ? LINUX : DATA, 4096u * (i + 1), 4096u * (i + 1) + 4095 };
    gpt(DISK, many, 8);
    CHECKEQ(scan(), 5);
    int data = 0;
    for (int i = 0; i < 5; i++) {
        data += out[i].kind == SD_PART_DATA;
        CHECK(out[i].num != 5);
    }
    CHECKEQ(data, 3);
    CHECKEQ(ti.ignored, 2);
}

/* Damage to the primary: the backup must be used, with the same result. */
static void test_backup(void)
{
    enum { SIG, REV, HSIZE, HCRC, LBA, ARRAY, ARRCRC, ESIZE, COUNT, USABLE, UNREAD_H, UNREAD_A, INSIDE, OVER, KINDS };
    for (int k = 0; k < KINDS; k++) {
        gpt(DISK, two, 2);
        u8 *h = sect(1);
        bool fix = true;
        switch (k) {
        case SIG: h[0] = 'X'; break;
        case REV: w32(h + 8, 0x0000FFFF); break;
        case HSIZE: w32(h + 12, 0xFFFFFFFF); fix = false; break;
        case HCRC: h[60] ^= 1; fix = false; break;
        case LBA: w64(h + 24, 7); break;
        case ARRAY: w64(h + 72, 0xFFFFFFFFFFFFFFF0ull); break;
        case ARRCRC: sect(2)[40] ^= 0x10; fix = false; break;
        case ESIZE: w32(h + 84, 129); break;
        case COUNT: w32(h + 80, 0x02000001); break;
        case USABLE: w64(h + 48, DISK); break;
        case UNREAD_H: bad_lba = 1; fix = false; break;
        case UNREAD_A: bad_lba = 5; fix = false; break;
        case INSIDE: w64(h + 72, 5000); break;
        case OVER: w64(h + 72, 1); break;
        }
        if (fix)
            fix_hdr(1);
        CHECKEQ(scan(), 2);
        CHECK(ti.table == SD_TABLE_GPT && ti.gpt_backup && ti.note[0]);
        CHECK(out[0].start == 2048 && out[1].start == 206848);
        CHECKEQ(wild, 0);
        /* and with the backup gone too: nothing, and no guess */
        sect(DISK - 1)[1] = 0;
        if (k != HCRC && k != SIG) {
            CHECKEQ(scan(), 0);
            CHECKEQ(ti.table, SD_TABLE_BAD);
        }
        CHECKEQ(wild, 0);
    }
    /* an image written to a bigger card: the backup is not in the last sector,
     * but the primary's header still says where it is */
    gpt(DISK, two, 2);
    blocks = DISK * 2;
    CHECKEQ(scan(), 2);
    CHECK(!ti.gpt_backup);
    sect(2)[40] ^= 1;
    CHECKEQ(scan(), 2);
    CHECK(ti.gpt_backup);
    /* ... to a smaller card: the usable range does not fit */
    gpt(DISK, two, 2);
    blocks = DISK - 5000;
    CHECKEQ(scan(), 0);
    CHECKEQ(ti.table, SD_TABLE_BAD);
    CHECKEQ(wild, 0);
}

static void test_entries(void)
{
    static const struct { ent_t e[3]; int n, want, ignored; } t[] = {
        { { { DATA, 5000, 4000 }, { DATA, 6000, 7000 } }, 2, 1, 1 },                  /* ends before it starts */
        { { { DATA, 3, 4000 }, { DATA, 6000, 7000 } }, 2, 1, 1 },                     /* over the table */
        { { { DATA, 6000, 0xFFFFFFFFFFFFFFFFull } }, 1, 0, 1 },
        { { { DATA, 6000, DISK - 1 } }, 1, 0, 1 },                                    /* over the backup */
        { { { DATA, 6000, 7000 }, { ESP, 7000, 8000 }, { DATA, 9000, 9999 } }, 3, 1, 2 },   /* overlap */
        { { { LINUX, 6000, 7000 }, { DATA, 6500, 6600 } }, 2, 0, 1 },
        { { { DATA, 6000, 6000 } }, 1, 1, 0 },
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(t); i++) {
        gpt(DISK, t[i].e, t[i].n);
        CHECKEQ(scan(), t[i].want);
        CHECKEQ(ti.table, SD_TABLE_GPT);
        CHECKEQ(ti.ignored, t[i].ignored);
    }
}

static void ebr(u64 at, u8 type, u32 rel, u32 count, u32 next, u32 ncount)
{
    u8 *s = sect(at);
    s[446 + 4] = type;
    w32(s + 446 + 8, rel);
    w32(s + 446 + 12, count);
    s[446 + 16 + 4] = next ? 0x05 : 0;
    w32(s + 446 + 16 + 8, next);
    w32(s + 446 + 16 + 12, ncount);
    s[510] = 0x55;
    s[511] = 0xAA;
}

static void test_mbr(void)
{
    ndisk = 0;
    blocks = DISK;
    CHECKEQ(scan(), 0);
    CHECKEQ(ti.table, SD_TABLE_NONE);
    mbr_entry(0, 0x0C, 2048, 100000);
    mbr_entry(1, 0x83, 102048, 1000);
    mbr_entry(2, 0x05, 200000, 300000);
    mbr_entry(3, 0x07, DISK - 1000, 5000);             /* clipped to the card */
    ebr(200000, 0x0B, 2048, 50000, 100000, 60000);
    ebr(300000, 0x06, 63, 59000, 0, 0);
    CHECKEQ(scan(), 5);
    CHECKEQ(ti.table, SD_TABLE_MBR);
    CHECK(out[0].num == 1 && out[1].kind == SD_PART_OTHER && out[2].count == 1000);
    CHECK(out[3].num == 5 && out[3].start == 202048 && out[3].count == 50000);
    CHECK(out[4].num == 6 && out[4].start == 300063);
    /* damaged chains end */
    ebr(300000, 0x06, 63, 59000, 100000, 60000);       /* links to itself */
    CHECKEQ(scan(), 5);
    ebr(300000, 0x06, 63, 59000, 0xFFFFFFF0, 60000);   /* out of the extended partition */
    CHECKEQ(scan(), 5);
    ebr(200000, 0x0B, 2048, 500000, 0, 0);             /* longer than the extended partition */
    CHECKEQ(scan(), 3);
    CHECKEQ(ti.ignored, 1);
    ebr(200000, 0x0B, 0, 50, 0, 0);                    /* over its own EBR */
    CHECKEQ(scan(), 3);
    CHECKEQ(wild, 0);
    /* hybrid MBR whose GPT is broken: its own entries count */
    ndisk = 0;
    mbr_entry(0, 0xEE, 1, 2047);
    mbr_entry(1, 0x0C, 2048, 100000);
    CHECKEQ(scan(), 1);
    CHECK(ti.table == SD_TABLE_MBR && out[0].num == 2);
    /* a file system without a table */
    ndisk = 0;
    u8 *s = sect(0);
    memcpy(s, "\xEB\x58\x90MSDOS5.0", 11);
    s[12] = 2;
    memcpy(s + 82, "FAT32   ", 8);
    s[510] = 0x55;
    s[511] = 0xAA;
    CHECKEQ(scan(), 0);
    CHECKEQ(ti.table, SD_TABLE_SFD);
    bad_lba = 0;
    blocks = 0;
    CHECK(scan() < 0);
}

static u32 rnd(void)
{
    static u32 x = 0x12345678;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

/* Random damage, with the CRCs made right again half of the time so that the
 * checks behind them are reached.  Whatever comes out must lie on the disk
 * and not overlap in a GPT. */
static void test_fuzz(int rounds)
{
    int found = 0;
    for (int i = 0; i < rounds; i++) {
        bool g = rnd() % 4 != 0;
        g_entries = 128;
        g_esize = 128;
        if (g) {
            gpt(DISK, two, 2);
        } else {
            ndisk = 0;
            blocks = DISK;
            mbr_entry(0, 0x0C, 2048, 100000);
            mbr_entry(1, 0x0F, 200000, 300000);
            ebr(200000, 0x0B, 2048, 50000, 100000, 60000);
            ebr(300000, 0x06, 63, 59000, 150000, 1000);
            ebr(350000, 0x06, 63, 900, 0, 0);
        }
        for (int k = 1 + rnd() % 6; k; k--) {
            u8 *s = disk[rnd() % ndisk].d;
            u32 at = g ? rnd() % 160 : 446 + rnd() % 66;
            if (rnd() % 3 == 0)
                w32(s + (at & ~3u), rnd() >> (rnd() % 32));
            else
                s[at] = (u8)rnd();
        }
        if (g && rnd() % 2) {
            for (int c = 0; c < 2; c++) {
                u64 at = c ? DISK - 1 : 1;
                w32(sect(at) + 88, array_crc(c ? DISK - 33 : 2));
                fix_hdr(at);
            }
        }
        int n = scan();
        CHECK(n >= 0 && n <= 5);
        CHECKEQ(wild, 0);
        CHECK(reads < 100);
        for (int a = 0; a < n; a++) {
            CHECK(out[a].count && out[a].start && out[a].start < blocks && out[a].count <= blocks - out[a].start);
            for (int b = 0; ti.table == SD_TABLE_GPT && b < a; b++)
                CHECK(out[a].start + out[a].count <= out[b].start || out[b].start + out[b].count <= out[a].start);
        }
        found += n > 0;
    }
    printf("  fuzz: %d damaged tables, %d still gave partitions\n", rounds, found);
}

int main(int argc, char **argv)
{
    work = aligned_alloc(64, SD_PART_WORK);
    test_gpt();
    test_backup();
    test_entries();
    test_mbr();
    test_fuzz(argc > 1 ? atoi(argv[1]) : 100000);
    free(work);
    printf("partition tables: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
