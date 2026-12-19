/* Host unit tests for services/usb: UDC dispatcher, gadget core (chapter 9
 * enumeration) and the mass storage function (Bulk-Only Transport + SCSI)
 * against a packet-level fake UDC and a RAM block device. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/usb_udc.h>
#include <cz/usb_msc.h>
#include "fake_udc.h"
#include "usb_priv.h"

static int checks, fails;
#define CHECK(c) check_((c), #c, __LINE__)
static void check_(int ok, const char *what, int line)
{
    checks++;
    if (!ok) {
        fails++;
        printf("  FAIL line %d: %s\n", line, what);
    }
}
static void heading(const char *s) { printf("%s\n", s); }

/* ------------------------------------------------------------ RAM disk */
#define DISK_BLOCKS 16384u         /* 8 MiB */
static u8 *disk;
static long long bad_read = -1, bad_write = -1;
static int syncs;
static int rd_read(cz_blockdev_t *d, u64 lba, u32 n, void *buf)
{
    (void)d;
    if (lba + n > DISK_BLOCKS)
        return -CZ_EINVAL;
    if (bad_read >= 0 && (u64)bad_read >= lba && (u64)bad_read < lba + n)
        return -CZ_EIO;
    memcpy(buf, disk + lba * 512, (size_t)n * 512);
    return 0;
}
static int rd_write(cz_blockdev_t *d, u64 lba, u32 n, const void *buf)
{
    (void)d;
    if (lba + n > DISK_BLOCKS)
        return -CZ_EINVAL;
    if (bad_write >= 0 && (u64)bad_write >= lba && (u64)bad_write < lba + n)
        return -CZ_EIO;
    memcpy(disk + lba * 512, buf, (size_t)n * 512);
    return 0;
}
static int rd_sync(cz_blockdev_t *d) { (void)d; syncs++; return 0; }
static cz_blockdev_t ram = { "ram0", 512, DISK_BLOCKS, rd_read, rd_write, rd_sync, NULL };
static cz_blockdev_t sd = { "sd0", 512, DISK_BLOCKS, rd_read, rd_write, rd_sync, NULL };

/* ---------------------------------------------------------------- bits */
static u32 le32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static void pbe32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static void pbe16(u8 *p, u32 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void ple32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static cz_msc_state_t state(void)
{
    cz_msc_info_t i;
    cz_usb_msc_info(&i);
    return i.state;
}

static int ctl(u8 type, u8 req, u16 val, u16 idx, u16 len, void *buf, int *got)
{
    return fu_control(type, req, val, idx, len, buf, got);
}
static int clear_halt(u8 ep) { return ctl(0x02, 0x01, 0, ep, 0, NULL, NULL); }

/* ------------------------------------------------------- BOT host side */
#define EPI USBG_EP_IN
#define EPO USBG_EP_OUT
enum { HN = 0, HI = 1, HO = 2 };
typedef struct {
    int  err;                  /* 0 = got a valid CSW                     */
    u8   status;
    u32  residue, xfer;
    bool stall_data, stall_csw;
} bot_t;
static u32 tagc = 0x5000;

/* like Linux usb-storage: CBW, data stage (STALL -> clear halt), CSW (STALL
 * -> clear halt, retry once) */
static bot_t bot_raw(const u8 *cdb, int cblen, int hdir, u32 hlen, void *data, u32 send_len)
{
    bot_t res = { 0 };
    u8 cbw[31] = { 0 };
    u32 tag = ++tagc, acc;
    ple32(cbw, 0x43425355);
    ple32(cbw + 4, tag);
    ple32(cbw + 8, hlen);
    cbw[12] = hdir == HI ? 0x80 : 0;
    cbw[14] = (u8)cblen;
    memcpy(cbw + 15, cdb, (size_t)cblen);
    int r = fu_bulk_out(EPO, cbw, 31, &acc);
    if (r != FU_OK) {
        res.err = 100 - r;
        return res;
    }
    if (hdir == HI && hlen) {
        r = fu_bulk_in(EPI, data, hlen, &res.xfer);
        if (r == FU_STALL) {
            res.stall_data = true;
            clear_halt(EPI);
        } else if (r != FU_OK) {
            res.err = 200 - r;
            return res;
        }
    } else if (hdir == HO && hlen) {
        r = fu_bulk_out(EPO, data, send_len, &res.xfer);
        if (r == FU_STALL) {
            res.stall_data = true;
            clear_halt(EPO);
        } else if (r != FU_OK) {
            res.err = 300 - r;
            return res;
        }
    }
    u8 csw[64];
    u32 got = 0;
    r = fu_bulk_in(EPI, csw, 13, &got);
    if (r == FU_STALL) {
        res.stall_csw = true;
        clear_halt(EPI);
        r = fu_bulk_in(EPI, csw, 13, &got);
    }
    if (r != FU_OK || got != 13 || le32(csw) != 0x53425355 || le32(csw + 4) != tag) {
        res.err = 400 - r;
        return res;
    }
    res.status = csw[12];
    res.residue = le32(csw + 8);
    return res;
}
static bot_t bot(const u8 *cdb, int cblen, int hdir, u32 hlen, void *data)
{
    return bot_raw(cdb, cblen, hdir, hlen, data, hlen);
}

static bot_t tur(void)
{
    u8 c[6] = { 0x00 };
    return bot(c, 6, HN, 0, NULL);
}
static u32 sense(void)
{
    u8 c[6] = { 0x03, 0, 0, 0, 18, 0 }, b[18];
    bot_t r = bot(c, 6, HI, 18, b);
    if (r.err || r.status || r.xfer != 18 || (b[0] & 0x7F) != 0x70)
        return 0xFFFFFFFF;
    return (u32)(b[2] & 15) << 16 | (u32)b[12] << 8 | b[13];
}
static bot_t rw10(bool write, u32 lba, u16 n, void *buf, u32 hlen)
{
    u8 c[10] = { write ? 0x2A : 0x28 };
    pbe32(c + 2, lba);
    pbe16(c + 7, n);
    return bot(c, 10, write ? HO : HI, hlen, buf);
}

static void fill(u8 *p, size_t n, u32 seed)
{
    for (size_t i = 0; i < n; i++)
        p[i] = (u8)((i * 7 + i / 509 + seed * 13) ^ (seed >> 3));
}

/* -------------------------------------------------------- enumeration */
static void enumerate(int speed)
{
    u8 b[256];
    int got;
    fu_reset(speed);
    CHECK(ctl(0x80, 0x06, 0x0100, 0, 64, b, &got) == FU_OK && got == 18);
    CHECK(ctl(0x00, 0x05, 7, 0, 0, NULL, NULL) == FU_OK);
    CHECK(ctl(0x00, 0x09, 1, 0, 0, NULL, NULL) == FU_OK);
    CHECK(state() == CZ_MSC_CONNECTED);
}

static void t_enumeration(void)
{
    heading("enumeration (high speed)");
    u8 b[512];
    int got;
    fu_reset(CZ_USB_SPEED_HIGH);
    CHECK(state() == CZ_MSC_WAITING);
    /* device descriptor, as Windows asks first: 64 bytes */
    CHECK(ctl(0x80, 0x06, 0x0100, 0, 64, b, &got) == FU_OK);
    CHECK(got == 18 && b[0] == 18 && b[1] == 1);
    CHECK(le16(b + 2) == 0x0200);
    CHECK(b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] == 64);
    CHECK(le16(b + 8) == 0x1209 && le16(b + 10) == 0x0001);
    CHECK(le16(b + 12) == 0x0010);                 /* "0.1" */
    CHECK(b[14] == 1 && b[15] == 2 && b[16] == 3 && b[17] == 1);
    CHECK(ctl(0x80, 0x06, 0x0100, 0, 8, b, &got) == FU_OK && got == 8);   /* Linux: first 8 bytes */
    CHECK(ctl(0x00, 0x05, 5, 0, 0, NULL, NULL) == FU_OK && fu_address() == 5);
    /* configuration */
    CHECK(ctl(0x80, 0x06, 0x0200, 0, 9, b, &got) == FU_OK && got == 9 && le16(b + 2) == 32);
    CHECK(ctl(0x80, 0x06, 0x0200, 0, 255, b, &got) == FU_OK && got == 32);
    CHECK(b[1] == 2 && b[4] == 1 && b[5] == 1 && b[7] == 0xC0);           /* self-powered */
    CHECK(b[9] == 9 && b[10] == 4 && b[13] == 2 && b[14] == 0x08 && b[15] == 0x06 && b[16] == 0x50);
    CHECK(b[18] == 7 && b[19] == 5 && b[20] == 0x81 && b[21] == 2 && le16(b + 22) == 512);
    CHECK(b[25] == 7 && b[26] == 5 && b[27] == 0x01 && b[28] == 2 && le16(b + 29) == 512);
    /* qualifier + other speed */
    CHECK(ctl(0x80, 0x06, 0x0600, 0, 10, b, &got) == FU_OK && got == 10 && b[1] == 6 && b[8] == 1);
    CHECK(ctl(0x80, 0x06, 0x0700, 0, 255, b, &got) == FU_OK && got == 32 && b[1] == 7);
    CHECK(le16(b + 22) == 64 && le16(b + 29) == 64);
    /* strings */
    CHECK(ctl(0x80, 0x06, 0x0300, 0, 255, b, &got) == FU_OK && got == 4 && le16(b + 2) == 0x0409);
    CHECK(ctl(0x80, 0x06, 0x0301, 0x0409, 255, b, &got) == FU_OK && got == 2 + 2 * 11 && b[2] == 'C' && b[22] == 'S');
    CHECK(ctl(0x80, 0x06, 0x0302, 0x0409, 255, b, &got) == FU_OK && got == 2 + 2 * 14 && b[2] == 'C');
    CHECK(ctl(0x80, 0x06, 0x0303, 0x0409, 255, b, &got) == FU_OK);
    char ser[64] = { 0 };
    for (int i = 0; i < (got - 2) / 2 && i < 63; i++)
        ser[i] = (char)b[2 + 2 * i];
    CHECK(strcmp(ser, "00000000CAFE0042") == 0);   /* ram0: board serial */
    CHECK(ctl(0x80, 0x06, 0x0303, 0x0409, 2, b, &got) == FU_OK && got == 2);
    CHECK(ctl(0x80, 0x06, 0x0304, 0x0409, 255, b, &got) == FU_STALL);
    CHECK(ctl(0x80, 0x06, 0x0F00, 0, 255, b, &got) == FU_STALL);           /* BOS: not for 2.00 */
    CHECK(ctl(0x80, 0x06, 0x0201, 0, 255, b, &got) == FU_STALL);
    /* status / configuration */
    CHECK(ctl(0x80, 0x00, 0, 0, 2, b, &got) == FU_OK && got == 2 && b[0] == 1 && b[1] == 0);
    CHECK(ctl(0x80, 0x08, 0, 0, 1, b, &got) == FU_OK && got == 1 && b[0] == 0);
    CHECK(ctl(0x81, 0x0A, 0, 0, 1, b, &got) == FU_STALL);                  /* not configured */
    CHECK(ctl(0x00, 0x09, 2, 0, 0, NULL, NULL) == FU_STALL);
    CHECK(ctl(0xA1, 0xFE, 0, 0, 1, b, &got) == FU_STALL);                  /* class: not configured */
    CHECK(ctl(0x00, 0x09, 1, 0, 0, NULL, NULL) == FU_OK);
    CHECK(fu_configured() == 1);
    CHECK(state() == CZ_MSC_CONNECTED);
    cz_msc_info_t mi;
    cz_usb_msc_info(&mi);
    CHECK(mi.speed == CZ_USB_SPEED_HIGH && mi.blocks == DISK_BLOCKS && !mi.read_only);
    CHECK(ctl(0x80, 0x08, 0, 0, 1, b, &got) == FU_OK && b[0] == 1);
    CHECK(ctl(0x81, 0x0A, 0, 0, 1, b, &got) == FU_OK && got == 1 && b[0] == 0);
    CHECK(ctl(0x01, 0x0B, 1, 0, 0, NULL, NULL) == FU_STALL);
    CHECK(ctl(0x01, 0x0B, 0, 0, 0, NULL, NULL) == FU_OK);
    CHECK(ctl(0x81, 0x00, 0, 0, 2, b, &got) == FU_OK && b[0] == 0);
    CHECK(ctl(0x81, 0x00, 0, 1, 2, b, &got) == FU_STALL);
    /* endpoint halt */
    CHECK(ctl(0x82, 0x00, 0, 0x81, 2, b, &got) == FU_OK && b[0] == 0);
    CHECK(ctl(0x02, 0x03, 0, 0x81, 0, NULL, NULL) == FU_OK && fu_halted(0x81));
    CHECK(ctl(0x82, 0x00, 0, 0x81, 2, b, &got) == FU_OK && b[0] == 1);
    CHECK(clear_halt(0x81) == FU_OK && !fu_halted(0x81));
    CHECK(ctl(0x82, 0x00, 0, 0x85, 2, b, &got) == FU_STALL);
    CHECK(ctl(0x82, 0x00, 0, 0x00, 2, b, &got) == FU_OK && b[0] == 0);
    /* unsupported */
    CHECK(ctl(0x00, 0x03, 2, 0x0100, 0, NULL, NULL) == FU_STALL);          /* TEST_MODE */
    CHECK(ctl(0x00, 0x03, 1, 0, 0, NULL, NULL) == FU_STALL);               /* remote wakeup */
    CHECK(ctl(0x82, 0x0C, 0, 0x81, 2, b, &got) == FU_STALL);               /* SYNCH_FRAME */
    CHECK(ctl(0xC0, 0x33, 0, 0, 4, b, &got) == FU_STALL);                  /* vendor */
    /* class requests */
    CHECK(ctl(0xA1, 0xFE, 0, 0, 1, b, &got) == FU_OK && got == 1 && b[0] == 0);
    CHECK(ctl(0xA1, 0xFE, 1, 0, 1, b, &got) == FU_STALL);
    CHECK(ctl(0xA1, 0xFE, 0, 1, 1, b, &got) == FU_STALL);
    CHECK(ctl(0x21, 0xFF, 0, 0, 1, b, &got) == FU_STALL);
    CHECK(ctl(0x21, 0xFF, 0, 0, 0, NULL, NULL) == FU_OK);
    CHECK(tur().err == 0);
}

static void t_scsi(void)
{
    heading("SCSI commands");
    u8 b[4096], c[16];
    bot_t r;
    memset(c, 0, sizeof(c));
    c[0] = 0x12; c[4] = 36;
    r = bot(c, 6, HI, 36, b);
    CHECK(!r.err && r.status == 0 && r.residue == 0 && r.xfer == 36);
    CHECK(b[0] == 0 && b[1] == 0x80 && b[3] == 2 && b[4] == 31);
    CHECK(!memcmp(b + 8, "CardptOS", 8) && !memcmp(b + 16, "Cardputer Zero  ", 16) && !memcmp(b + 32, "0.1", 3));
    c[4] = 96;                                     /* case 5: 36 of 96, short packet */
    r = bot(c, 6, HI, 96, b);
    CHECK(!r.err && r.status == 0 && r.xfer == 36 && r.residue == 60 && !r.stall_data);
    c[1] = 1;                                      /* EVPD */
    r = bot(c, 6, HI, 96, b);
    CHECK(!r.err && r.status == 1 && r.stall_data && r.residue == 96);
    CHECK(sense() == 0x052400);
    r = tur();
    CHECK(!r.err && r.status == 0 && r.residue == 0);
    CHECK(sense() == 0);
    /* capacities */
    memset(c, 0, sizeof(c));
    c[0] = 0x25;
    r = bot(c, 10, HI, 8, b);
    CHECK(!r.err && r.status == 0 && r.xfer == 8 && be32(b) == DISK_BLOCKS - 1 && be32(b + 4) == 512);
    c[0] = 0x9E; c[1] = 0x10; c[13] = 32;
    r = bot(c, 16, HI, 32, b);
    CHECK(!r.err && r.status == 0 && r.xfer == 32 && be32(b) == 0 && be32(b + 4) == DISK_BLOCKS - 1);
    memset(c, 0, sizeof(c));
    c[0] = 0x23; c[8] = 0xFC;
    r = bot(c, 10, HI, 0xFC, b);
    CHECK(!r.err && r.status == 0 && r.xfer == 12 && b[3] == 8 && be32(b + 4) == DISK_BLOCKS && b[8] == 2);
    /* mode sense */
    memset(c, 0, sizeof(c));
    c[0] = 0x1A; c[2] = 0x3F; c[4] = 0xC0;
    r = bot(c, 6, HI, 0xC0, b);
    CHECK(!r.err && r.status == 0 && r.xfer == 24 && r.residue == 0xC0 - 24 && b[0] == 23 && b[2] == 0);
    CHECK(b[4] == 0x08 && b[5] == 18 && (b[6] & 0x04));
    c[0] = 0x5A; c[2] = 0x08; c[4] = 0; c[8] = 0xFF;
    r = bot(c, 10, HI, 0xFF, b);
    CHECK(!r.err && r.status == 0 && r.xfer == 28 && b[1] == 26 && b[3] == 0 && b[8] == 0x08);
    c[0] = 0x1A; c[2] = 0x1C; c[4] = 0xC0; c[8] = 0;
    r = bot(c, 6, HI, 0xC0, b);
    CHECK(!r.err && r.status == 1 && r.stall_data && r.residue == 0xC0);
    CHECK(sense() == 0x052400);
    c[2] = 0xC8;                                   /* PC = saved */
    r = bot(c, 6, HI, 0xC0, b);
    CHECK(!r.err && r.status == 1);
    CHECK(sense() == 0x053900);
    /* read / write */
    r = rw10(false, 0, 1, b, 512);
    CHECK(!r.err && r.status == 0 && r.xfer == 512 && !memcmp(b, disk, 512));
    u8 *w = malloc(1 << 20), *rb = malloc(1 << 20);
    fill(w, 3 * 512, 1);
    r = rw10(true, 100, 3, w, 1536);
    CHECK(!r.err && r.status == 0 && r.residue == 0 && !memcmp(disk + 100 * 512, w, 1536));
    r = rw10(false, 100, 3, rb, 1536);
    CHECK(!r.err && r.status == 0 && !memcmp(rb, w, 1536));
    fill(w, 1 << 20, 2);                           /* 1 MiB: 16 chunks, both buffers */
    r = rw10(true, 1000, 2048, w, 1 << 20);
    CHECK(!r.err && r.status == 0 && r.residue == 0 && !memcmp(disk + 1000 * 512, w, 1 << 20));
    memset(rb, 0, 1 << 20);
    r = rw10(false, 1000, 2048, rb, 1 << 20);
    CHECK(!r.err && r.status == 0 && r.xfer == 1u << 20 && !memcmp(rb, w, 1 << 20));
    /* (12) and (16) */
    fill(w, 4096, 3);
    memset(c, 0, sizeof(c));
    c[0] = 0xAA; pbe32(c + 2, 3000); pbe32(c + 6, 8);
    r = bot(c, 12, HO, 4096, w);
    CHECK(!r.err && r.status == 0 && !memcmp(disk + 3000 * 512, w, 4096));
    c[0] = 0xA8;
    r = bot(c, 12, HI, 4096, rb);
    CHECK(!r.err && r.status == 0 && !memcmp(rb, w, 4096));
    fill(w, 4096, 4);
    memset(c, 0, sizeof(c));
    c[0] = 0x8A; pbe32(c + 6, 4000); pbe32(c + 10, 8);
    r = bot(c, 16, HO, 4096, w);
    CHECK(!r.err && r.status == 0 && !memcmp(disk + 4000 * 512, w, 4096));
    c[0] = 0x88;
    r = bot(c, 16, HI, 4096, rb);
    CHECK(!r.err && r.status == 0 && !memcmp(rb, w, 4096));
    r = rw10(false, 0, 0, NULL, 0);                /* zero blocks */
    CHECK(!r.err && r.status == 0);
    /* out of range */
    r = rw10(false, DISK_BLOCKS - 1, 2, rb, 1024);
    CHECK(!r.err && r.status == 1 && r.stall_data && r.residue == 1024);
    memset(c, 0, sizeof(c));
    c[0] = 0x03; c[4] = 18;
    r = bot(c, 6, HI, 18, b);
    CHECK(b[0] == 0xF0 && b[2] == 5 && b[12] == 0x21 && be32(b + 3) == DISK_BLOCKS - 1);
    r = rw10(true, DISK_BLOCKS, 1, w, 512);        /* case 9: data taken, dropped */
    CHECK(!r.err && r.status == 1 && !r.stall_data && r.residue == 512 && r.xfer == 512);
    CHECK(sense() == 0x052100);
    /* sync / verify */
    int s0 = syncs;
    memset(c, 0, sizeof(c));
    c[0] = 0x35;
    CHECK(bot(c, 10, HN, 0, NULL).status == 0 && syncs == s0 + 1);
    c[0] = 0x91;
    CHECK(bot(c, 16, HN, 0, NULL).status == 0 && syncs == s0 + 2);
    memset(c, 0, sizeof(c));
    c[0] = 0x2F; pbe16(c + 7, 300);
    CHECK(bot(c, 10, HN, 0, NULL).status == 0);
    pbe32(c + 2, DISK_BLOCKS - 10);
    CHECK(bot(c, 10, HN, 0, NULL).status == 1 && sense() == 0x052100);
    c[1] = 0x02;
    CHECK(bot(c, 10, HN, 0, NULL).status == 1 && sense() == 0x052400);
    /* prevent / allow, stop */
    memset(c, 0, sizeof(c));
    c[0] = 0x1E; c[4] = 1;
    cz_msc_info_t mi;
    CHECK(bot(c, 6, HN, 0, NULL).status == 0);
    cz_usb_msc_info(&mi);
    CHECK(mi.prevent_removal);
    memset(c, 0, sizeof(c));
    c[0] = 0x1B; c[4] = 0x02;                      /* eject while prevented */
    CHECK(bot(c, 6, HN, 0, NULL).status == 1 && sense() == 0x055302 && state() == CZ_MSC_CONNECTED);
    c[0] = 0x1E; c[4] = 0;
    CHECK(bot(c, 6, HN, 0, NULL).status == 0);
    cz_usb_msc_info(&mi);
    CHECK(!mi.prevent_removal);
    c[0] = 0x1B; c[4] = 0x00;                      /* STOP without eject: flush only */
    s0 = syncs;
    CHECK(bot(c, 6, HN, 0, NULL).status == 0 && syncs == s0 + 1 && state() == CZ_MSC_CONNECTED);
    /* unknown */
    memset(c, 0, sizeof(c));
    c[0] = 0xC5;
    r = bot(c, 12, HI, 64, b);
    CHECK(!r.err && r.status == 1 && r.stall_data && r.residue == 64);
    CHECK(sense() == 0x052000);
    c[0] = 0x15;                                   /* MODE SELECT(6) with data: case 9 */
    r = bot(c, 6, HO, 24, b);
    CHECK(!r.err && r.status == 1 && r.residue == 24 && !r.stall_data);
    CHECK(sense() == 0x052000);
    CHECK(sense() == 0);                           /* sense is cleared after reading */
    cz_usb_msc_info(&mi);
    CHECK(mi.commands > 30 && mi.errors >= 8 && mi.read_bytes >= (1u << 20) && mi.write_bytes >= (1u << 20));
    free(w);
    free(rb);
}

static void t_cases(void)
{
    heading("bulk-only thirteen cases and error handling");
    u8 b[4096], c[16], save[1024];
    bot_t r;
    memset(c, 0, sizeof(c));
    c[0] = 0x12; c[4] = 36;
    r = bot(c, 6, HN, 0, NULL);                    /* 2: Hn < Di */
    CHECK(!r.err && r.status == 2);
    memcpy(save, disk + 200 * 512, 512);
    fill(b, 512, 9);
    r = rw10(true, 200, 1, b, 0);                  /* 3: Hn < Do */
    CHECK(!r.err && r.status == 2 && !memcmp(save, disk + 200 * 512, 512));
    c[0] = 0x00; c[4] = 0;
    r = bot(c, 6, HI, 512, b);                     /* 4: Hi > Dn */
    CHECK(!r.err && r.status == 0 && r.stall_data && r.residue == 512);
    r = rw10(false, 0, 1, b, 1024);                /* 5: Hi > Di, ZLP after 512 */
    CHECK(!r.err && r.status == 0 && !r.stall_data && r.xfer == 512 && r.residue == 512);
    r = rw10(false, 0, 2, b, 512);                 /* 7: Hi < Di */
    CHECK(!r.err && r.status == 2 && r.xfer == 512 && !memcmp(b, disk, 512));
    memset(c, 0, sizeof(c));
    c[0] = 0x2A; pbe16(c + 7, 1);
    r = bot(c, 10, HI, 512, b);                    /* 8: Hi <> Do */
    CHECK(!r.err && r.status == 2 && r.stall_data && r.residue == 512);
    c[0] = 0x00; c[8] = 0;
    r = bot(c, 6, HO, 512, b);                     /* 9: Ho > Dn */
    CHECK(!r.err && r.status == 0 && r.xfer == 512 && r.residue == 512);
    memset(c, 0, sizeof(c));
    c[0] = 0x28; pbe32(c + 2, 200); pbe16(c + 7, 1);
    r = bot(c, 10, HO, 512, b);                    /* 10: Ho <> Di */
    CHECK(!r.err && r.status == 2 && !memcmp(save, disk + 200 * 512, 512));
    fill(b, 1024, 10);
    r = rw10(true, 200, 1, b, 1024);               /* 11: Ho > Do */
    CHECK(!r.err && r.status == 0 && r.xfer == 1024 && r.residue == 512 && !memcmp(b, disk + 200 * 512, 512));
    memcpy(save, disk + 300 * 512, 1024);
    r = rw10(true, 300, 2, b, 512);                /* 13: Ho < Do */
    CHECK(!r.err && r.status == 2 && !memcmp(save, disk + 300 * 512, 1024));
    CHECK(tur().status == 0);
    /* short OUT data stage: host sends 1000 of 2048 bytes */
    memset(c, 0, sizeof(c));
    c[0] = 0x2A; pbe32(c + 2, 400); pbe16(c + 7, 4);
    fill(b, 2048, 11);
    r = bot_raw(c, 10, HO, 2048, b, 1000);
    CHECK(!r.err && r.status == 0 && r.residue == 2048 - 512 && !memcmp(b, disk + 400 * 512, 512));
    CHECK(tur().status == 0);
    /* command block shorter than the command */
    memset(c, 0, sizeof(c));
    c[0] = 0x28; c[8] = 1;
    r = bot(c, 6, HI, 512, b);
    CHECK(!r.err && r.status == 2);

    heading("invalid CBW -> stall until reset recovery");
    u32 acc;
    u8 cbw[31] = { 0x55, 0x53, 0x42, 0x44 };       /* wrong signature */
    CHECK(fu_bulk_out(EPO, cbw, 31, &acc) == FU_OK);
    CHECK(fu_halted(EPI) && fu_halted(EPO));
    CHECK(clear_halt(EPO) == FU_OK && clear_halt(EPI) == FU_OK);
    CHECK(fu_halted(EPI) && fu_halted(EPO));       /* wedged: clear ignored */
    CHECK(fu_bulk_out(EPO, cbw, 31, &acc) == FU_STALL);
    CHECK(fu_bulk_in(EPI, b, 13, &acc) == FU_STALL);
    CHECK(ctl(0x21, 0xFF, 0, 0, 0, NULL, NULL) == FU_OK);
    CHECK(fu_halted(EPI) && fu_halted(EPO));
    CHECK(clear_halt(EPI) == FU_OK && clear_halt(EPO) == FU_OK && !fu_halted(EPI) && !fu_halted(EPO));
    CHECK(tur().status == 0);
    struct { int len; u8 flags, lun, cblen; } bad[] = { { 30, 0, 0, 6 }, { 31, 0, 1, 6 }, { 31, 0x40, 0, 6 },
                                                         { 31, 0, 0, 0 }, { 31, 0, 0, 17 }, { 64, 0, 0, 6 } };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        u8 x[64] = { 0 };
        ple32(x, 0x43425355);
        x[12] = bad[i].flags; x[13] = bad[i].lun; x[14] = bad[i].cblen;
        fu_bulk_out(EPO, x, (u32)bad[i].len, &acc);
        CHECK(fu_halted(EPI) && fu_halted(EPO));
        CHECK(ctl(0x21, 0xFF, 0, 0, 0, NULL, NULL) == FU_OK);
        clear_halt(EPI);
        clear_halt(EPO);
        CHECK(tur().status == 0);
    }

    heading("reset recovery in the middle of a data stage");
    memset(c, 0, sizeof(c));
    c[0] = 0x28; pbe32(c + 2, 1000); pbe16(c + 7, 2048);
    memset(cbw, 0, sizeof(cbw));
    ple32(cbw, 0x43425355);
    ple32(cbw + 4, 77);
    ple32(cbw + 8, 1 << 20);
    cbw[12] = 0x80; cbw[14] = 10;
    memcpy(cbw + 15, c, 10);
    CHECK(fu_bulk_out(EPO, cbw, 31, &acc) == FU_OK);
    CHECK(fu_bulk_in(EPI, b, 4096, &acc) == FU_OK && acc == 4096);
    CHECK(ctl(0x21, 0xFF, 0, 0, 0, NULL, NULL) == FU_OK);
    clear_halt(EPI);
    clear_halt(EPO);
    CHECK(tur().status == 0);
    u8 *big = malloc(1 << 20);
    r = rw10(false, 1000, 2048, big, 1 << 20);
    CHECK(!r.err && r.status == 0 && !memcmp(big, disk + 1000 * 512, 1 << 20));
    free(big);

    heading("block device errors");
    bad_read = 5000;
    r = rw10(false, 4990, 20, b, 10240);
    CHECK(!r.err && r.status == 1 && r.stall_data && r.xfer == 0 && r.residue == 10240);
    CHECK(sense() == 0x031100);
    big = malloc(1 << 17);
    r = rw10(false, 5000 - 128, 256, big, 1 << 17);   /* first chunk good, second fails */
    CHECK(!r.err && r.status == 1 && r.stall_data && r.xfer == 65536 && r.residue == 65536);
    memset(c, 0, sizeof(c));
    c[0] = 0x03; c[4] = 18;
    r = bot(c, 6, HI, 18, b);
    CHECK(b[0] == 0xF0 && b[2] == 3 && b[12] == 0x11 && be32(b + 3) == 5000);
    bad_read = -1;
    bad_write = 6000;
    fill(big, 1 << 17, 12);
    r = rw10(true, 6000 - 128, 256, big, 1 << 17);
    CHECK(!r.err && r.status == 1 && !r.stall_data && r.xfer == 1u << 17 && r.residue == 65536);
    CHECK(sense() == 0x030C00);
    CHECK(!memcmp(disk + (6000 - 128) * 512, big, 65536));
    bad_write = -1;
    CHECK(tur().status == 0);
    free(big);
}

static void t_eject(void)
{
    heading("eject / load / state machine");
    u8 c[16] = { 0 }, b[64];
    cz_msc_info_t mi;
    cz_usb_msc_info(&mi);
    u32 seq = mi.state_seq;
    CHECK(cz_usb_msc_wait(seq, 0) == -CZ_ETIMEDOUT);
    int s0 = syncs;
    c[0] = 0x1B; c[4] = 0x02;                      /* LoEj, Start = 0 */
    {   /* the state change is published once the host has the CSW */
        u8 cbw[31] = { 0 }, csw[13];
        u32 acc, got;
        ple32(cbw, 0x43425355);
        ple32(cbw + 4, 0x77);
        cbw[14] = 6;
        memcpy(cbw + 15, c, 6);
        CHECK(fu_bulk_out(EPO, cbw, 31, &acc) == FU_OK);
        CHECK(state() == CZ_MSC_CONNECTED && syncs > s0);
        CHECK(fu_bulk_in(EPI, csw, 13, &got) == FU_OK && got == 13 && csw[12] == 0);
    }
    CHECK(state() == CZ_MSC_EJECTED);
    CHECK(cz_usb_msc_wait(seq, 0) == (int)seq + 1);
    CHECK(tur().status == 1 && sense() == 0x023A00);
    CHECK(rw10(false, 0, 1, b, 512).status == 1 && sense() == 0x023A00);
    memset(c, 0, sizeof(c));
    c[0] = 0x25;
    CHECK(bot(c, 10, HI, 8, b).status == 1 && sense() == 0x023A00);
    c[0] = 0x12; c[4] = 36;
    CHECK(bot(c, 6, HI, 36, b).status == 0);       /* INQUIRY still works */
    memset(c, 0, sizeof(c));
    c[0] = 0x1B; c[4] = 0x03;                      /* load */
    CHECK(bot(c, 6, HN, 0, NULL).status == 0 && state() == CZ_MSC_CONNECTED);
    CHECK(tur().status == 0);

    heading("suspend (PC asleep / cable out without VBUS sensing) is not a disconnect");
    cz_usb_msc_info(&mi);
    seq = mi.state_seq;
    s0 = syncs;
    fu_suspend(true);
    cz_usb_msc_info(&mi);
    CHECK(mi.state == CZ_MSC_CONNECTED && mi.suspended && syncs > s0);   /* flushed, still exported */
    CHECK(cz_usb_msc_wait(seq, 0) == (int)seq + 1);                     /* UI is woken */
    fu_suspend(true);                                                   /* repeated: no extra event */
    cz_usb_msc_info(&mi);
    CHECK(mi.state_seq == seq + 1);
    fu_suspend(false);
    cz_usb_msc_info(&mi);
    CHECK(!mi.suspended && mi.state == CZ_MSC_CONNECTED && mi.state_seq == seq + 2);
    CHECK(tur().status == 0);
    fu_suspend(true);
    fu_reset(CZ_USB_SPEED_HIGH);                                        /* bus reset ends a suspend */
    cz_usb_msc_info(&mi);
    CHECK(!mi.suspended);
    enumerate(CZ_USB_SPEED_HIGH);
    fu_suspend(true);
    fu_disconnect();
    cz_usb_msc_info(&mi);
    CHECK(mi.state == CZ_MSC_DISCONNECTED && !mi.suspended);
    enumerate(CZ_USB_SPEED_HIGH);
    CHECK(tur().status == 0);

    heading("disconnect / reconnect / deconfigure");
    s0 = syncs;
    fu_disconnect();
    CHECK(state() == CZ_MSC_DISCONNECTED && syncs > s0);
    enumerate(CZ_USB_SPEED_HIGH);
    CHECK(tur().status == 0);
    fu_reset(CZ_USB_SPEED_HIGH);                   /* re-enumeration keeps the state */
    CHECK(state() == CZ_MSC_CONNECTED && !fu_configured());
    CHECK(ctl(0x00, 0x09, 1, 0, 0, NULL, NULL) == FU_OK && tur().status == 0);
    CHECK(ctl(0x00, 0x09, 0, 0, 0, NULL, NULL) == FU_OK);   /* host lets go */
    CHECK(state() == CZ_MSC_EJECTED);
    fu_disconnect();
    CHECK(state() == CZ_MSC_DISCONNECTED);
}

static void t_full_speed(void)
{
    heading("full speed");
    u8 b[256], w[4096], rb[4096];
    int got;
    enumerate(CZ_USB_SPEED_FULL);
    CHECK(ctl(0x80, 0x06, 0x0200, 0, 255, b, &got) == FU_OK && le16(b + 22) == 64 && le16(b + 29) == 64);
    CHECK(ctl(0x80, 0x06, 0x0700, 0, 255, b, &got) == FU_OK && le16(b + 22) == 512);
    cz_msc_info_t mi;
    cz_usb_msc_info(&mi);
    CHECK(mi.speed == CZ_USB_SPEED_FULL);
    fill(w, 4096, 20);
    CHECK(rw10(true, 7000, 8, w, 4096).status == 0 && !memcmp(disk + 7000 * 512, w, 4096));
    CHECK(rw10(false, 7000, 8, rb, 4096).status == 0 && !memcmp(rb, w, 4096));
    bot_t r = rw10(false, 7000, 1, rb, 600);       /* 512 = 8 x 64: then ZLP */
    CHECK(!r.err && r.status == 0 && r.xfer == 512 && r.residue == 88);
}

static void t_read_only(void)
{
    heading("read-only export");
    u8 b[1024], c[16] = { 0 };
    cz_usb_msc_stop();
    CHECK(cz_usb_msc_start("ram0", true) == 0);
    enumerate(CZ_USB_SPEED_HIGH);
    cz_msc_info_t mi;
    cz_usb_msc_info(&mi);
    CHECK(mi.read_only);
    c[0] = 0x1A; c[2] = 0x3F; c[4] = 0xC0;
    bot_t r = bot(c, 6, HI, 0xC0, b);
    CHECK(r.status == 0 && b[2] == 0x80);
    c[0] = 0x5A; c[4] = 0; c[8] = 0xC0;
    r = bot(c, 10, HI, 0xC0, b);
    CHECK(r.status == 0 && b[3] == 0x80);
    u8 save[512];
    memcpy(save, disk + 50 * 512, 512);
    fill(b, 512, 30);
    r = rw10(true, 50, 1, b, 512);
    CHECK(!r.err && r.status == 1 && r.residue == 512 && !memcmp(save, disk + 50 * 512, 512));
    CHECK(sense() == 0x072700);
    CHECK(rw10(false, 50, 1, b, 512).status == 0 && !memcmp(b, save, 512));
}

int main(int argc, char **argv)
{
    extern int shim_verbose;
    shim_verbose = argc > 1 && !strcmp(argv[1], "-v");
    disk = malloc((size_t)DISK_BLOCKS * 512);
    for (u32 i = 0; i < DISK_BLOCKS * 512; i++)
        disk[i] = (u8)(i * 31 + (i >> 9));
    cz_blockdev_register(&ram);
    cz_blockdev_register(&sd);

    heading("dispatcher without a driver");
    cz_udc_info_t ui;
    CHECK(!cz_udc_present());
    CHECK(cz_udc_info(&ui) == -CZ_ENODEV && ui.driver == NULL);
    static const cz_usb_gadget_ops_t dummy;
    CHECK(cz_udc_start(&dummy, NULL) == -CZ_ENODEV);
    CHECK(cz_usb_msc_start("ram0", false) == -CZ_ENODEV);
    CHECK(state() == CZ_MSC_OFF);
    fu_register();
    CHECK(cz_udc_present());
    static const cz_udc_driver_t other = { .name = "other" };
    CHECK(cz_udc_register_driver(&other) != 0);
    CHECK(cz_udc_info(&ui) == 0 && !strcmp(ui.driver, "fake") && !ui.started);

    heading("start / stop");
    CHECK(cz_usb_msc_start("nope", false) == -CZ_ENODEV);
    CHECK(cz_usb_msc_start("ram0", false) == 0);
    CHECK(state() == CZ_MSC_WAITING && fu_started());
    CHECK(cz_usb_msc_start("ram0", false) == -CZ_EBUSY);
    CHECK(cz_udc_info(&ui) == 0 && ui.started);

    t_enumeration();
    t_scsi();
    t_cases();
    t_eject();
    t_full_speed();
    t_read_only();

    heading("stop and serial number from the SD card");
    int s0 = syncs;
    cz_usb_msc_stop();
    CHECK(state() == CZ_MSC_OFF && !fu_started() && syncs > s0);
    cz_usb_msc_stop();                             /* again: harmless */
    CHECK(cz_usb_msc_start("sd0", false) == 0);
    fu_reset(CZ_USB_SPEED_HIGH);
    u8 b[256];
    int got;
    CHECK(ctl(0x80, 0x06, 0x0303, 0x0409, 255, b, &got) == FU_OK);
    char ser[64] = { 0 };
    for (int i = 0; i < (got - 2) / 2 && i < 63; i++)
        ser[i] = (char)b[2 + 2 * i];
    CHECK(strcmp(ser, "1B534D12345678187") == 0);
    if (strcmp(ser, "1B534D12345678187"))
        printf("  serial = %s\n", ser);
    cz_usb_msc_stop();
    CHECK(fu_contract_errors() == 0);

    printf("USB HOST TESTS: %d checks, %d failed -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    free(disk);
    return fails ? 1 : 0;
}
