/* Cross-module host test of the real-hardware USB path:
 *
 *     PC (this file) --tokens--> DWC2 register model (tests/host/usb_dwc2/model.c)
 *        --registers/IRQ--> drivers/usb (dwc2.c, dwc2_cmd.c)
 *        --cz_udc_driver_t--> services/usb (udc.c, gadget.c, msc.c, cmd_usbmsc.c)
 *        --cz_blockdev_t--> 64 MiB RAM disk "sd0" (MBR + FAT32 made by mtools)
 *
 * The PC enumerates the device like Windows / Linux do, then talks Bulk-Only
 * Transport + SCSI to it like Linux usb-storage (CBW, data stage, CSW; a
 * stalled data stage or CSW is cleared with CLEAR_FEATURE(HALT)).  It copies
 * an update package onto the FAT partition (sector diff of the image mtools
 * prepared), and run.sh checks the resulting image with mtools.  After a CSW
 * the PC alternates between sending the next CBW at once and leaving the
 * device time (both completion orders inside the DWC2 worker).
 * contract.c checks the UDC contract between the real gadget and the real
 * driver; the model counts every DWC2 programming rule the driver breaks.
 *
 *   test_stack [-v] [--images sd.img sd_pc.img out.img]
 *   test_stack --mkdisk sd.img        (64 MiB LBA-stamped pattern + MBR)  */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/usb_udc.h>
#include <cz/usb_msc.h>
#include "model.h"
#include "stack.h"

host_t H;
extern u32 ct_callbacks, ct_completions, ct_shutdowns, ct_cancels;
int ct_outstanding(void);

/* ======================================================================
 * RAM disk "sd0"
 * ====================================================================== */
#define DISK_BLOCKS 131072u                 /* 64 MiB */
#define DISK_BYTES  ((size_t)DISK_BLOCKS * 512u)
#define PART_START  2048u
#define PART_BLOCKS (DISK_BLOCKS - PART_START)

static u8 *disk;            /* the card                                        */
static u8 *pc_disk;         /* the card after the PC copied the update (mtools) */
static int bd_reads, bd_writes, bd_syncs, bd_bad_ctx;
static u64 bd_read_blocks, bd_write_blocks;

static void bd_ctx(const char *what, bool main_ok)
{
    bool ok = !sh_in_irq && (cz_thread_self() == T_WORKER || (main_ok && cz_thread_self() == T_MAIN));
    if (!ok && bd_bad_ctx++ < 5)
        CHECK(0, "block device %s from the wrong context (irq %d, %s thread)", what, sh_in_irq,
              cz_thread_self() == T_WORKER ? "worker" : "main");
}

static int rd_read(cz_blockdev_t *d, u64 lba, u32 n, void *buf)
{
    (void)d;
    bd_ctx("read", false);
    CHECK(lba + n <= DISK_BLOCKS && n, "read lba %llu+%u beyond the card", (unsigned long long)lba, n);
    if (lba + n > DISK_BLOCKS)
        return -CZ_EINVAL;
    memcpy(buf, disk + lba * 512, (size_t)n * 512);
    bd_reads++;
    bd_read_blocks += n;
    return 0;
}

static int rd_write(cz_blockdev_t *d, u64 lba, u32 n, const void *buf)
{
    (void)d;
    bd_ctx("write", false);
    CHECK(lba + n <= DISK_BLOCKS && n, "write lba %llu+%u beyond the card", (unsigned long long)lba, n);
    if (lba + n > DISK_BLOCKS)
        return -CZ_EINVAL;
    memcpy(disk + lba * 512, buf, (size_t)n * 512);
    bd_writes++;
    bd_write_blocks += n;
    return 0;
}

static int rd_sync(cz_blockdev_t *d)
{
    (void)d;
    bd_ctx("sync", true);
    bd_syncs++;
    return 0;
}

static cz_blockdev_t sd0 = { "sd0", 512, DISK_BLOCKS, rd_read, rd_write, rd_sync, NULL };

/* ---------------------------------------------------------------- bits */
static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u32 le32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void ple32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void pbe32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static void pbe16(u8 *p, u32 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }

static u64 rng = 0x9E3779B97F4A7C15ull;
static void rand_fill(u8 *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        p[i] = (u8)(rng >> 29);
    }
}

/* every sector carries its LBA: a misdirected read / write shows */
static void pattern_sector(u8 *s, u32 lba)
{
    u32 x = lba * 2654435761u ^ 0x9E3779B9u;
    for (int i = 0; i < 512; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memcpy(s + i, &x, 4);
    }
    ple32(s, lba);
    ple32(s + 4, ~lba);
}

static void make_pattern_disk(u8 *dk)
{
    for (u32 lba = 0; lba < DISK_BLOCKS; lba++)
        pattern_sector(dk + (size_t)lba * 512, lba);
    u8 *mbr = dk;
    memset(mbr, 0, 512);
    ple32(mbr + 440, 0xC2D00001u);                  /* disk signature */
    u8 *e = mbr + 446;                               /* partition 1: FAT32 LBA */
    e[0] = 0x00;
    e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;
    e[4] = 0x0C;
    e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
    ple32(e + 8, PART_START);
    ple32(e + 12, PART_BLOCKS);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
}

static u8 *load_image(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        exit(2);
    }
    u8 *p = malloc(DISK_BYTES);
    size_t n = fread(p, 1, DISK_BYTES, f);
    int extra = fgetc(f);
    fclose(f);
    if (n != DISK_BYTES || extra != EOF) {
        printf("%s: not a 64 MiB image\n", path);
        exit(2);
    }
    return p;
}

/* ======================================================================
 * the PC: tokens, control transfers, bulk transfers
 * ====================================================================== */
static u16 hmps = 512;          /* bulk wMaxPacketSize of the current enumeration */
static u32 host_naks;

static int tok_in(int ep, u8 *buf, u32 *len)
{
    for (int i = 0; i < 400; i++) {
        int r = host_in(ep, buf, len);
        if (r != H_NAK)
            return r;
        host_naks++;
        st_pump();
    }
    return H_NAK;
}

static int tok_out(int ep, const u8 *data, u32 len)
{
    for (int i = 0; i < 400; i++) {
        int r = host_out(ep, data, len);
        if (r != H_NAK)
            return r;
        host_naks++;
        st_pump();
    }
    return H_NAK;
}

enum { HC_OK = 0, HC_STALL = -1, HC_ERR = -2 };

static int h_control(u8 bm, u8 req, u16 val, u16 idx, u16 len, u8 *data, u32 *got)
{
    u8 s[8] = { bm, req, (u8)val, (u8)(val >> 8), (u8)idx, (u8)(idx >> 8), (u8)len, (u8)(len >> 8) };
    st_pump();
    if (got)
        *got = 0;
    if (host_setup(s) != H_ACK)
        return HC_ERR;
    u32 total = 0, n;
    u8 pkt[1024];
    if (bm & 0x80) {
        while (len) {
            int r = tok_in(0, pkt, &n);
            if (r == H_STALL) { st_pump(); return HC_STALL; }
            if (r != H_ACK) return HC_ERR;
            if (total + n > len) { CHECK(0, "ep0: device sent more than wLength"); return HC_ERR; }
            memcpy(data + total, pkt, n);
            total += n;
            if (n < 64 || total == len)
                break;
        }
        int r = tok_out(0, NULL, 0);
        if (r == H_STALL) { st_pump(); return HC_STALL; }
        if (r != H_ACK) return HC_ERR;
    } else {
        while (total < len) {
            n = CZ_MIN(64u, len - total);
            int r = tok_out(0, data + total, n);
            if (r == H_STALL) { st_pump(); return HC_STALL; }
            if (r != H_ACK) return HC_ERR;
            total += n;
        }
        int r = tok_in(0, pkt, &n);
        if (r == H_STALL) { st_pump(); return HC_STALL; }
        if (r != H_ACK || n != 0) return HC_ERR;
        /* host side state that follows a successful status stage */
        if (req == 5 && bm == 0)
            H.addr = (u8)val;
        if ((req == 9 && bm == 0) || (req == 0x0B && bm == 1)) {   /* SET_CONFIGURATION / SET_INTERFACE */
            memset(H.tog_in, 0, sizeof(H.tog_in));
            memset(H.tog_out, 0, sizeof(H.tog_out));
        }
        if (req == 1 && bm == 2 && val == 0) {       /* CLEAR_FEATURE(ENDPOINT_HALT) */
            if (idx & 0x80)
                H.tog_in[idx & 15] = 0;
            else
                H.tog_out[idx & 15] = 0;
        }
    }
    st_pump();
    if (got)
        *got = total;
    return HC_OK;
}

static int get_desc(u8 type, u8 index, u16 langid, u16 len, u8 *b, u32 *got)
{
    return h_control(0x80, 6, (u16)(type << 8 | index), langid, len, b, got);
}

static int clear_halt(u8 ep) { return h_control(0x02, 1, 0, ep, 0, NULL, NULL); }

static int ep_status(u8 ep)
{
    u8 b[2] = { 0xEE, 0xEE };
    u32 got;
    if (h_control(0x82, 0, 0, ep, 2, b, &got) != HC_OK || got != 2)
        return -1;
    return le16(b);
}

/* bulk IN until a short packet / ZLP or max bytes (the host's buffer) */
static int h_bulk_in(int ep, u8 *buf, u32 max, u32 *got)
{
    u32 total = 0, n;
    u8 pkt[1024];
    for (;;) {
        int r = tok_in(ep & 0x0F, pkt, &n);
        if (r != H_ACK) {
            *got = total;
            return r;
        }
        if (total + n > max) {
            CHECK(0, "bulk IN babble: %u bytes into a %u byte buffer", total + n, max);
            *got = total;
            return H_NORESP;
        }
        memcpy(buf + total, pkt, n);
        total += n;
        if (n < hmps || total >= max)
            break;
    }
    *got = total;
    return H_ACK;
}

/* bulk OUT: whole packets, the last one short (BOT hosts send no ZLP) */
static int h_bulk_out(int ep, const u8 *buf, u32 len, u32 *sent)
{
    u32 off = 0;
    while (off < len) {
        u32 n = CZ_MIN((u32)hmps, len - off);
        int r = tok_out(ep & 0x0F, buf + off, n);
        if (r != H_ACK) {
            *sent = off;
            return r;
        }
        off += n;
    }
    *sent = off;
    return H_ACK;
}

/* ======================================================================
 * the PC: Bulk-Only Transport (like Linux usb-storage)
 * ====================================================================== */
enum { HN = 0, HI = 1, HO = 2 };
enum { E_OK = 0, E_CBW, E_DATA, E_CSW };
typedef struct {
    int  err;
    u8   status;
    u32  residue, xfer;
    bool stall_data, stall_csw;
} bot_t;
static u32 tagc = 0x00C0FFEEu;
/* After a CSW a fast PC sends the next CBW before the device's worker has
 * seen the CSW's IN completion; a slow one leaves it time.  -1: alternate. */
static int host_think = -1;

static int bot_cbw(const u8 *cdb, int cblen, int hdir, u32 hlen, u32 tag)
{
    u8 cbw[31] = { 0 };
    ple32(cbw, 0x43425355u);
    ple32(cbw + 4, tag);
    ple32(cbw + 8, hlen);
    cbw[12] = hdir == HI ? 0x80 : 0;
    cbw[14] = (u8)cblen;
    memcpy(cbw + 15, cdb, (size_t)cblen);
    u32 sent;
    return h_bulk_out(0x01, cbw, 31, &sent);
}

static void bot_csw(bot_t *res, u32 tag)
{
    u8 csw[1024];
    u32 got = 0;
    int r = h_bulk_in(0x81, csw, 13, &got);
    if (r == H_STALL) {
        res->stall_csw = true;
        clear_halt(0x81);
        r = h_bulk_in(0x81, csw, 13, &got);
    }
    if (r != H_ACK || got != 13 || le32(csw) != 0x53425355u || le32(csw + 4) != tag) {
        res->err = E_CSW;
        if (verbose)
            printf("    bad CSW: r %d got %u sig %08x tag %08x/%08x\n", r, got, got >= 4 ? le32(csw) : 0,
                   got >= 8 ? le32(csw + 4) : 0, tag);
        return;
    }
    res->status = csw[12];
    res->residue = le32(csw + 8);
}

static bot_t bot(const u8 *cdb, int cblen, int hdir, u32 hlen, void *data)
{
    bot_t res = { 0 };
    u32 tag = ++tagc;
    if (bot_cbw(cdb, cblen, hdir, hlen, tag) != H_ACK) {
        res.err = E_CBW;
        return res;
    }
    if (hdir == HI && hlen) {
        int r = h_bulk_in(0x81, data, hlen, &res.xfer);
        if (r == H_STALL) {
            res.stall_data = true;
            clear_halt(0x81);
        } else if (r != H_ACK) {
            res.err = E_DATA;
            return res;
        }
    } else if (hdir == HO && hlen) {
        int r = h_bulk_out(0x01, data, hlen, &res.xfer);
        if (r == H_STALL) {
            res.stall_data = true;
            clear_halt(0x01);
        } else if (r != H_ACK) {
            res.err = E_DATA;
            return res;
        }
    }
    bot_csw(&res, tag);
    if (host_think > 0 || (host_think < 0 && (tag & 1)))
        st_pump();
    return res;
}

#define BOT_GOOD(r) ((r).err == 0 && (r).status == 0)

static bot_t tur(void)
{
    u8 c[6] = { 0x00 };
    return bot(c, 6, HN, 0, NULL);
}

typedef struct { u32 key; bool valid; u32 info; int err; } sense_t;
static sense_t req_sense(void)
{
    u8 c[6] = { 0x03, 0, 0, 0, 18, 0 }, b[18];
    memset(b, 0xEE, sizeof(b));
    bot_t r = bot(c, 6, HI, 18, b);
    sense_t s = { 0 };
    if (!BOT_GOOD(r) || r.xfer != 18 || (b[0] & 0x7F) != 0x70 || b[7] != 10) {
        s.err = 1;
        return s;
    }
    s.key = (u32)(b[2] & 15) << 16 | (u32)b[12] << 8 | b[13];
    s.valid = (b[0] & 0x80) != 0;
    s.info = be32(b + 3);
    return s;
}

static bot_t rw10(bool write, u32 lba, u16 n, void *buf, u32 hlen)
{
    u8 c[10] = { write ? 0x2A : 0x28 };
    pbe32(c + 2, lba);
    pbe16(c + 7, n);
    return bot(c, 10, write ? HO : HI, hlen, buf);
}

static bot_t start_stop(bool loej, bool start)
{
    u8 c[6] = { 0x1B, 0, 0, 0, (u8)((loej ? 2 : 0) | (start ? 1 : 0)), 0 };
    return bot(c, 6, HN, 0, NULL);
}

static bot_t prevent(bool on)
{
    u8 c[6] = { 0x1E, 0, 0, 0, on ? 1 : 0, 0 };
    return bot(c, 6, HN, 0, NULL);
}

/* ======================================================================
 * observation helpers
 * ====================================================================== */
static cz_msc_info_t msc(void)
{
    cz_msc_info_t i;
    cz_usb_msc_info(&i);
    return i;
}
static cz_msc_state_t state(void) { return msc().state; }

static cz_udc_info_t udc(void)
{
    cz_udc_info_t i;
    cz_udc_info(&i);
    return i;
}

static dwc2_status_t dw(void)
{
    dwc2_status_t s;
    dwc2_get_status(&s);
    return s;
}

static u32 base_errors, base_timeouts, base_dropped;
static void no_violations(const char *where)
{
    CHECK(M.violations == 0, "%s: %u model violations", where, M.violations);
    CHECK(M.toggle_errors == 0, "%s: %u data toggle errors", where, M.toggle_errors);
    CHECK(M.setup_while_disabled == 0, "%s: %u SETUPs while ep0 OUT was disarmed", where,
          M.setup_while_disabled);
    CHECK(M.unpowered_access == 0, "%s: %u register accesses while unpowered", where, M.unpowered_access);
    M.violations = M.toggle_errors = M.setup_while_disabled = 0;
    dwc2_status_t s = dw();
    CHECK(s.errors == base_errors && s.timeouts == base_timeouts && s.rx_dropped == base_dropped,
          "%s: dwc2 errors %u timeouts %u rx dropped %u", where, s.errors - base_errors,
          s.timeouts - base_timeouts, s.rx_dropped - base_dropped);
    base_errors = s.errors;
    base_timeouts = s.timeouts;
    base_dropped = s.rx_dropped;
}

static void no_warnings(const char *where)
{
    CHECK(sh_warns == 0, "%s: %d warnings/errors logged, last: %s", where, sh_warns, sh_last_warn);
    sh_warns = 0;
}

typedef struct { u64 acc; u32 irqs, steps, naks; } meter_t;
static meter_t meter(void) { return (meter_t){ M.rd + M.wr, sh_irq_calls, sh_worker_steps, host_naks }; }
static void report(const char *what, meter_t a, u32 bytes, u32 pkt, double *acc_per_pkt, double *irq_per_mib)
{
    meter_t b = meter();
    u32 pkts = (bytes + pkt - 1) / pkt;
    double acc = (double)(b.acc - a.acc) / pkts;
    double irqs = (double)(b.irqs - a.irqs) * (1048576.0 / bytes);
    printf("  %-28s %6.1f register accesses per %u-byte packet, %6.1f IRQs/MiB, "
           "%5.1f worker wake-ups/MiB, %5.1f host NAKs/MiB\n", what, acc, pkt, irqs,
           (double)(b.steps - a.steps) * (1048576.0 / bytes), (double)(b.naks - a.naks) * (1048576.0 / bytes));
    if (acc_per_pkt)
        *acc_per_pkt = acc;
    if (irq_per_mib)
        *irq_per_mib = irqs;
}

static int run_cmd(int (*fn)(cz_tty_t *, int, char **), const char *line)
{
    char tmp[160], *argv[10];
    int argc = 0;
    snprintf(tmp, sizeof(tmp), "%s", line);
    for (char *p = strtok(tmp, " "); p && argc < 10; p = strtok(NULL, " "))
        argv[argc++] = p;
    sh_tty_clear();
    int r = fn(NULL, argc, argv);
    if (verbose)
        printf("    $ %s -> %d\n%s", line, r, sh_tty());
    return r;
}

/* ======================================================================
 * enumeration
 * ====================================================================== */
#define SERIAL "1B534D12345678187"      /* msc.c: from the SD CID (shim.c cz_sd_info) */

static void bus_reset(bool hs)
{
    host_bus_reset();
    st_pump();
    host_enum_done(hs);
    st_pump();
    hmps = hs ? 512 : 64;
}

static void check_device_desc(const u8 *b, u32 got, const char *where)
{
    CHECK(got == 18 && b[0] == 18 && b[1] == 1, "%s: device descriptor %u bytes, %u/%u", where, got, b[0], b[1]);
    CHECK(le16(b + 2) == 0x0200, "%s: bcdUSB %04x", where, le16(b + 2));
    CHECK(b[4] == 0 && b[5] == 0 && b[6] == 0, "%s: class per interface", where);
    CHECK(b[7] == 64, "%s: bMaxPacketSize0 %u", where, b[7]);
    CHECK(le16(b + 8) == 0x1209 && le16(b + 10) == 0x0001, "%s: %04x:%04x", where, le16(b + 8), le16(b + 10));
    CHECK(le16(b + 12) == 0x0010, "%s: bcdDevice %04x", where, le16(b + 12));
    CHECK(b[14] == 1 && b[15] == 2 && b[16] == 3 && b[17] == 1, "%s: string indexes / configurations", where);
}

static void check_config_desc(const u8 *b, u32 got, u8 type, u16 mps, const char *where)
{
    CHECK(got >= 9 && b[0] == 9 && b[1] == type, "%s: config header %u bytes, %u/%u", where, got, b[0], b[1]);
    if (got < 9)
        return;
    CHECK(le16(b + 2) == got && got == 32, "%s: wTotalLength %u, got %u", where, le16(b + 2), got);
    CHECK(b[4] == 1 && b[5] == 1, "%s: bNumInterfaces %u bConfigurationValue %u", where, b[4], b[5]);
    CHECK((b[7] & 0xE0) == 0xC0, "%s: bmAttributes %02x (self-powered, no remote wakeup)", where, b[7]);
    CHECK(b[8] >= 1 && b[8] <= 250, "%s: bMaxPower %u", where, b[8]);
    u32 off = 9;
    int nif = 0, neps = 0;
    bool in = false, out = false;
    while (off + 2 <= got) {
        u8 len = b[off], dt = b[off + 1];
        if (len < 2 || off + len > got) {
            CHECK(0, "%s: descriptor at %u has bLength %u", where, off, len);
            break;
        }
        if (dt == 4) {
            nif++;
            CHECK(len == 9 && b[off + 2] == 0 && b[off + 3] == 0 && b[off + 4] == 2,
                  "%s: interface %u alt %u eps %u", where, b[off + 2], b[off + 3], b[off + 4]);
            CHECK(b[off + 5] == 0x08 && b[off + 6] == 0x06 && b[off + 7] == 0x50,
                  "%s: interface class %02x/%02x/%02x", where, b[off + 5], b[off + 6], b[off + 7]);
        } else if (dt == 5) {
            neps++;
            u8 a = b[off + 2];
            CHECK(len == 7 && (b[off + 3] & 3) == 2, "%s: ep %02x not bulk (%02x)", where, a, b[off + 3]);
            CHECK(le16(b + off + 4) == mps, "%s: ep %02x wMaxPacketSize %u, want %u", where, a,
                  le16(b + off + 4), mps);
            CHECK(b[off + 6] == 0, "%s: ep %02x bInterval %u", where, a, b[off + 6]);
            if (a == 0x81)
                in = true;
            else if (a == 0x01)
                out = true;
            else
                CHECK(0, "%s: unexpected endpoint %02x", where, a);
        } else {
            CHECK(0, "%s: unexpected descriptor type %u", where, dt);
        }
        off += len;
    }
    CHECK(off == got && nif == 1 && neps == 2 && in && out, "%s: %d interfaces %d endpoints in %d out %d",
          where, nif, neps, in, out);
}

static void check_string(u8 idx, const char *want)
{
    u8 b[256];
    u32 got = 0;
    memset(b, 0, sizeof(b));
    CHECK(get_desc(3, idx, 0x0409, 255, b, &got) == HC_OK, "string %u", idx);
    size_t n = strlen(want);
    CHECK(got == 2 + 2 * n && b[0] == got && b[1] == 3, "string %u: %u bytes, bLength %u", idx, got, b[0]);
    bool same = got == 2 + 2 * n;
    for (size_t i = 0; same && i < n; i++)
        same = b[2 + 2 * i] == (u8)want[i] && b[3 + 2 * i] == 0;
    CHECK(same, "string %u differs from \"%s\"", idx, want);
}

/* Full enumeration as an OS does it; validates everything it reads. */
static void enumerate_full(bool hs, u8 addr)
{
    const char *sp = hs ? "HS" : "FS";
    u16 mps = hs ? 512 : 64, other = hs ? 64 : 512;
    u8 b[512], first[18];
    u32 got = 0;
    cz_msc_info_t mi0 = msc();

    bus_reset(hs);
    CHECK(msc().speed == (hs ? CZ_USB_SPEED_HIGH : CZ_USB_SPEED_FULL), "%s: msc speed %d", sp, msc().speed);
    CHECK(udc().connected && !udc().configured && udc().address == 0, "%s: udc after reset", sp);
    CHECK(state() == mi0.state, "%s: state changed by a bus reset (%d -> %d)", sp, mi0.state, state());
    /* Windows: 64 bytes at address 0, then a second bus reset */
    CHECK(get_desc(1, 0, 0, 64, b, &got) == HC_OK, "%s: GET_DESCRIPTOR(device, 64) at address 0", sp);
    check_device_desc(b, got, "device@0");
    memcpy(first, b, 18);
    bus_reset(hs);
    /* Linux "old scheme": the first 8 bytes */
    CHECK(get_desc(1, 0, 0, 8, b, &got) == HC_OK && got == 8 && b[0] == 18 && b[1] == 1 && b[7] == 64,
          "%s: GET_DESCRIPTOR(device, 8): %u bytes", sp, got);
    CHECK(h_control(0x00, 5, addr, 0, 0, NULL, NULL) == HC_OK, "%s: SET_ADDRESS(%u)", sp, addr);
    CHECK(M.eff_addr == addr && H.addr == addr && udc().address == addr, "%s: address %u/%u/%u", sp,
          M.eff_addr, H.addr, udc().address);
    CHECK(get_desc(1, 0, 0, 18, b, &got) == HC_OK, "%s: GET_DESCRIPTOR(device, 18)", sp);
    check_device_desc(b, got, "device");
    CHECK(!memcmp(b, first, 18), "%s: device descriptor changed", sp);
    /* configuration: header, then the whole of it (Linux: wTotalLength; Windows: 255) */
    CHECK(get_desc(2, 0, 0, 9, b, &got) == HC_OK && got == 9 && b[1] == 2 && le16(b + 2) == 32,
          "%s: config header: %u bytes, total %u", sp, got, le16(b + 2));
    CHECK(get_desc(2, 0, 0, le16(b + 2), b, &got) == HC_OK, "%s: config wTotalLength", sp);
    check_config_desc(b, got, 2, mps, "config");
    CHECK(get_desc(2, 0, 0, 255, b, &got) == HC_OK, "%s: config 255", sp);
    check_config_desc(b, got, 2, mps, "config/255");
    /* strings */
    CHECK(get_desc(3, 0, 0, 255, b, &got) == HC_OK && got == 4 && b[0] == 4 && b[1] == 3 && le16(b + 2) == 0x0409,
          "%s: LANGID table: %u bytes", sp, got);
    check_string(1, "CardputerOS");
    check_string(2, "Cardputer Zero");
    check_string(3, SERIAL);
    CHECK(get_desc(3, 3, 0x0409, 2, b, &got) == HC_OK && got == 2 && b[0] == 2 + 2 * strlen(SERIAL),
          "%s: string header only", sp);
    CHECK(get_desc(3, 4, 0x0409, 255, b, &got) == HC_STALL, "%s: string 4 must stall", sp);
    /* high-speed capable device: qualifier + other speed configuration */
    CHECK(get_desc(6, 0, 0, 10, b, &got) == HC_OK && got == 10 && b[0] == 10 && b[1] == 6 &&
          le16(b + 2) == 0x0200 && b[7] == 64 && b[8] == 1 && b[9] == 0, "%s: device qualifier %u", sp, got);
    CHECK(get_desc(7, 0, 0, 255, b, &got) == HC_OK, "%s: other speed config", sp);
    check_config_desc(b, got, 7, other, "other-speed");
    CHECK(get_desc(0x0F, 0, 0, 5, b, &got) == HC_STALL, "%s: BOS stalls (USB 2.00)", sp);
    CHECK(h_control(0x80, 0, 0, 0, 2, b, &got) == HC_OK && got == 2 && le16(b) == 1, "%s: GET_STATUS(device)", sp);
    CHECK(h_control(0x80, 8, 0, 0, 1, b, &got) == HC_OK && got == 1 && b[0] == 0, "%s: GET_CONFIGURATION 0", sp);
    CHECK(h_control(0xA1, 0xFE, 0, 0, 1, b, &got) == HC_STALL, "%s: class request before configuration", sp);
    /* configure */
    u32 seq = msc().state_seq;
    CHECK(h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK, "%s: SET_CONFIGURATION(1)", sp);
    CHECK(state() == CZ_MSC_CONNECTED && msc().state_seq != seq, "%s: state %d after configuration", sp, state());
    CHECK(udc().configured && udc().speed == (hs ? CZ_USB_SPEED_HIGH : CZ_USB_SPEED_FULL), "%s: udc configured", sp);
    CHECK(h_control(0x80, 8, 0, 0, 1, b, &got) == HC_OK && got == 1 && b[0] == 1, "%s: GET_CONFIGURATION 1", sp);
    memset(b, 0xEE, 4);
    CHECK(h_control(0xA1, 0xFE, 0, 0, 1, b, &got) == HC_OK && got == 1 && b[0] == 0, "%s: Get Max LUN: %u %u",
          sp, got, b[0]);
    CHECK(ep_status(0x81) == 0 && ep_status(0x01) == 0, "%s: bulk endpoints not halted", sp);
    /* what the controller ended up with */
    CHECK(M.in[1].usbactep && M.out[1].usbactep && M.in[1].mps == mps && M.out[1].mps == mps &&
          M.in[1].type == 2 && M.out[1].type == 2, "%s: DxEPCTL1 active %d/%d mps %u/%u type %u/%u", sp,
          M.in[1].usbactep, M.out[1].usbactep, M.in[1].mps, M.out[1].mps, M.in[1].type, M.out[1].type);
    CHECK(M.in[1].txfnum != 0, "%s: bulk IN on a dedicated TX FIFO", sp);
    CHECK(M.out[1].epena && !M.out[1].nak && M.out[1].xfersize >= 31, "%s: CBW buffer armed (%u bytes)", sp,
          M.out[1].xfersize);
}

/* Short enumeration (re-enumeration after a reset). */
static void enumerate_quick(bool hs, u8 addr)
{
    u8 b[64];
    u32 got;
    bus_reset(hs);
    CHECK(get_desc(1, 0, 0, 64, b, &got) == HC_OK && got == 18, "quick: device descriptor");
    CHECK(h_control(0x00, 5, addr, 0, 0, NULL, NULL) == HC_OK, "quick: SET_ADDRESS");
    CHECK(get_desc(2, 0, 0, 255, b, &got) == HC_OK && got == 32, "quick: config");
    CHECK(h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK, "quick: SET_CONFIGURATION");
    CHECK(state() == CZ_MSC_CONNECTED, "quick: state %d", state());
}

/* ======================================================================
 * tests
 * ====================================================================== */
static void t_before_start(void)
{
    printf("registration / idle\n");
    CHECK(dwc2_test_initcall() == 0, "dwc2 initcall");
    CHECK(cz_udc_present(), "dwc2 registered with the services/usb dispatcher");
    cz_udc_info_t ui = udc();
    CHECK(ui.driver && !strcmp(ui.driver, "dwc2") && !ui.started, "udc info: %s", ui.driver ? ui.driver : "-");
    CHECK(!M.powered && !sh_irq_registered() && sh_power_on_calls == 0, "controller untouched before start");
    CHECK(state() == CZ_MSC_OFF, "state off");
    CHECK(cz_usb_msc_start("sd9", false) == -CZ_ENODEV && !M.powered, "unknown block device");
    CHECK(state() == CZ_MSC_OFF, "state still off");
    no_warnings("before start");
}

static void t_start(void)
{
    printf("cz_usb_msc_start(\"sd0\")\n");
    u32 seq = msc().state_seq;
    CHECK(cz_usb_msc_start("sd0", false) == 0, "start");
    st_pump();
    cz_msc_info_t mi = msc();
    CHECK(mi.state == CZ_MSC_WAITING && mi.state_seq != seq && mi.blocks == DISK_BLOCKS && !mi.read_only,
          "waiting: state %d blocks %llu", mi.state, (unsigned long long)mi.blocks);
    CHECK(M.powered && sh_power_on_calls == 1 && sh_irq_registered() && M.dev_mode, "powered, IRQ, device mode");
    CHECK(!(M.dctl & DCTL_SFTDISCON) && M.connects == 1 && M.layout_checked == 1, "soft-connected once");
    CHECK(M.out[0].epena && sh_threads_created == 1, "ep0 armed, one worker thread");
    CHECK(udc().started && !udc().connected, "udc started, no host yet");
    CHECK(cz_usb_msc_start("sd0", false) == -CZ_EBUSY, "second start");
    CHECK(cz_udc_start(NULL, NULL) == -CZ_EBUSY, "controller owned");
    /* waiting for a host: no interrupts, no worker wake-ups */
    u32 irqs = sh_irq_calls, steps = sh_worker_steps;
    now_us += 60000000;
    st_pump();
    CHECK(sh_irq_calls == irqs && sh_worker_steps == steps, "idle: %u irqs %u wake-ups",
          sh_irq_calls - irqs, sh_worker_steps - steps);
    no_violations("start");
    no_warnings("start");
}

static void t_enumeration_hs(void)
{
    printf("enumeration at high speed\n");
    enumerate_full(true, 5);
    cz_msc_info_t mi = msc();
    CHECK(mi.speed == CZ_USB_SPEED_HIGH && !mi.suspended && !mi.prevent_removal, "msc info after enumeration");
    CHECK(dw().resets == 2 && dw().configured && dw().address == 5, "dwc2: resets %u", dw().resets);
    no_violations("HS enumeration");
    no_warnings("HS enumeration");
}

static double hs_rd_acc, hs_rd_irq, hs_wr_acc, hs_wr_irq;

static void t_scsi(void)
{
    printf("SCSI over bulk-only transport (high speed)\n");
    u8 *b = malloc(1 << 20), *rnd = malloc(1 << 20), *orig = malloc(1 << 20);
    bot_t r;
    sense_t s;

    /* INQUIRY */
    u8 inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    memset(b, 0xEE, 64);
    r = bot(inq, 6, HI, 36, b);
    CHECK(BOT_GOOD(r) && r.xfer == 36 && r.residue == 0, "INQUIRY: err %d status %u xfer %u", r.err, r.status, r.xfer);
    CHECK(b[0] == 0x00 && b[1] == 0x80 && b[4] == 31, "INQUIRY: PDT %02x RMB %02x len %u", b[0], b[1], b[4]);
    CHECK(!memcmp(b + 8, "CardptOS", 8) && !memcmp(b + 16, "Cardputer Zero  ", 16) && !memcmp(b + 32, "0.1 ", 4),
          "INQUIRY strings: %.28s", (char *)b + 8);
    u8 inq255[6] = { 0x12, 0, 0, 0, 255, 0 };
    r = bot(inq255, 6, HI, 255, b);
    CHECK(BOT_GOOD(r) && r.xfer == 36 && r.residue == 255 - 36, "INQUIRY 255: xfer %u residue %u", r.xfer, r.residue);
    u8 evpd[6] = { 0x12, 1, 0x80, 0, 255, 0 };
    r = bot(evpd, 6, HI, 255, b);
    CHECK(r.err == 0 && r.status == 1 && r.stall_data && r.residue == 255, "INQUIRY EVPD: status %u stall %d",
          r.status, r.stall_data);
    s = req_sense();
    CHECK(!s.err && s.key == 0x052400, "sense after EVPD: %06x", s.key);

    /* TEST UNIT READY, capacities */
    r = tur();
    CHECK(BOT_GOOD(r) && r.residue == 0, "TEST UNIT READY: %d/%u", r.err, r.status);
    u8 rfc[10] = { 0x23, 0, 0, 0, 0, 0, 0, 0, 252, 0 };
    r = bot(rfc, 10, HI, 252, b);
    CHECK(BOT_GOOD(r) && r.xfer == 12 && r.residue == 240 && b[3] == 8 && be32(b + 4) == DISK_BLOCKS &&
          b[8] == 2 && (be32(b + 8) & 0xFFFFFF) == 512, "READ FORMAT CAPACITIES: xfer %u blocks %u", r.xfer,
          be32(b + 4));
    u8 rc[10] = { 0x25 };
    r = bot(rc, 10, HI, 8, b);
    CHECK(BOT_GOOD(r) && r.xfer == 8 && be32(b) == DISK_BLOCKS - 1 && be32(b + 4) == 512,
          "READ CAPACITY(10): last %u block %u", be32(b), be32(b + 4));
    u8 rc16[16] = { 0x9E, 0x10 };
    pbe32(rc16 + 10, 32);
    r = bot(rc16, 16, HI, 32, b);
    CHECK(BOT_GOOD(r) && r.xfer == 32 && be32(b) == 0 && be32(b + 4) == DISK_BLOCKS - 1 && be32(b + 8) == 512,
          "READ CAPACITY(16)");

    /* MODE SENSE(6): all pages (Linux sd: 192 bytes), caching page WCE */
    u8 ms[6] = { 0x1A, 0, 0x3F, 0, 192, 0 };
    r = bot(ms, 6, HI, 192, b);
    CHECK(BOT_GOOD(r) && r.xfer == 24 && r.residue == 192 - 24, "MODE SENSE(6): xfer %u", r.xfer);
    CHECK(b[0] == 23 && b[1] == 0 && !(b[2] & 0x80) && b[3] == 0, "mode header %02x %02x %02x %02x", b[0], b[1],
          b[2], b[3]);
    CHECK(b[4] == 0x08 && b[5] == 18 && (b[6] & 0x04), "caching page %02x len %u WCE %d", b[4], b[5], b[6] & 4);
    u8 ms1c[6] = { 0x1A, 0, 0x1C, 0, 192, 0 };    /* Windows: informational exceptions page */
    r = bot(ms1c, 6, HI, 192, b);
    CHECK(r.err == 0 && r.status == 1 && r.stall_data, "MODE SENSE page 1C rejected: %d/%u", r.err, r.status);
    s = req_sense();
    CHECK(!s.err && s.key == 0x052400, "sense: %06x", s.key);

    /* READ(10) LBA 0: the MBR */
    memset(b, 0xEE, 512);
    r = rw10(false, 0, 1, b, 512);
    CHECK(BOT_GOOD(r) && r.xfer == 512 && r.residue == 0 && !memcmp(b, disk, 512), "READ(10) LBA 0");
    CHECK(b[510] == 0x55 && b[511] == 0xAA && b[446 + 4] == 0x0C && le32(b + 446 + 8) == PART_START &&
          le32(b + 446 + 12) == PART_BLOCKS, "MBR over USB: sig %02x%02x type %02x start %u", b[510], b[511],
          b[450], le32(b + 454));
    r = rw10(false, PART_START, 1, b, 512);
    CHECK(BOT_GOOD(r) && !memcmp(b, disk + (size_t)PART_START * 512, 512), "READ(10) partition boot sector");
    if (pc_disk)
        CHECK(!memcmp(b + 82, "FAT32   ", 8) && b[510] == 0x55 && b[511] == 0xAA, "FAT32 boot sector: %.8s",
              (char *)b + 82);

    /* READ(10) 1 MiB */
    const u32 RLBA = 65536, WLBA = 98304;
    memset(b, 0xEE, 1 << 20);
    u64 rb = msc().read_bytes;
    meter_t m0 = meter();
    r = rw10(false, RLBA, 2048, b, 1 << 20);
    report("HS READ(10) 1 MiB:", m0, 1 << 20, 512, &hs_rd_acc, &hs_rd_irq);
    CHECK(BOT_GOOD(r) && r.xfer == 1 << 20 && r.residue == 0, "READ 1 MiB: err %d status %u xfer %u", r.err,
          r.status, r.xfer);
    CHECK(!memcmp(b, disk + (size_t)RLBA * 512, 1 << 20), "READ 1 MiB data differs from the card");
    CHECK(msc().read_bytes - rb == 1 << 20, "read_bytes +%llu", (unsigned long long)(msc().read_bytes - rb));
    CHECK(hs_rd_acc <= 160 && hs_rd_irq <= 2048 / 4 + 64, "HS IN overhead: %.1f accesses/packet, %.0f IRQs/MiB",
          hs_rd_acc, hs_rd_irq);

    /* WRITE(10) 1 MiB random, read back, restore */
    memcpy(orig, disk + (size_t)WLBA * 512, 1 << 20);
    u8 before[512], after[512];
    memcpy(before, disk + (size_t)(WLBA - 1) * 512, 512);
    memcpy(after, disk + (size_t)(WLBA + 2048) * 512, 512);
    rand_fill(rnd, 1 << 20);
    u64 wb = msc().write_bytes;
    int w0 = bd_writes;
    m0 = meter();
    r = rw10(true, WLBA, 2048, rnd, 1 << 20);
    report("HS WRITE(10) 1 MiB:", m0, 1 << 20, 512, &hs_wr_acc, &hs_wr_irq);
    CHECK(BOT_GOOD(r) && r.xfer == 1 << 20 && r.residue == 0, "WRITE 1 MiB: err %d status %u residue %u",
          r.err, r.status, r.residue);
    CHECK(!memcmp(disk + (size_t)WLBA * 512, rnd, 1 << 20), "WRITE 1 MiB did not reach the card");
    CHECK(!memcmp(disk + (size_t)(WLBA - 1) * 512, before, 512) &&
          !memcmp(disk + (size_t)(WLBA + 2048) * 512, after, 512), "blocks around the write untouched");
    CHECK(msc().write_bytes - wb == 1 << 20 && bd_writes - w0 >= 16, "write_bytes +%llu in %d writes",
          (unsigned long long)(msc().write_bytes - wb), bd_writes - w0);
    CHECK(hs_wr_acc <= 160 && hs_wr_irq <= 2048 / 8, "HS OUT overhead: %.1f accesses/packet, %.0f IRQs/MiB",
          hs_wr_acc, hs_wr_irq);
    memset(b, 0, 1 << 20);
    r = rw10(false, WLBA, 2048, b, 1 << 20);
    CHECK(BOT_GOOD(r) && r.xfer == 1 << 20 && !memcmp(b, rnd, 1 << 20), "read back of the 1 MiB write");
    r = rw10(true, WLBA, 2048, orig, 1 << 20);
    CHECK(BOT_GOOD(r) && !memcmp(disk + (size_t)WLBA * 512, orig, 1 << 20), "restore 1 MiB");

    /* host buffer larger than the data: 4 blocks + ZLP, residue */
    r = rw10(false, RLBA, 4, b, 4096);
    CHECK(BOT_GOOD(r) && r.xfer == 2048 && r.residue == 2048 && !memcmp(b, disk + (size_t)RLBA * 512, 2048),
          "READ 4 blocks into 4096: xfer %u residue %u", r.xfer, r.residue);
    r = rw10(false, RLBA, 0, NULL, 0);
    CHECK(BOT_GOOD(r) && r.residue == 0, "READ(10) of 0 blocks");
    /* odd transfer: 3 blocks = 1536 bytes, a multiple of 512 again at HS */
    r = rw10(false, 77777, 3, b, 1536);
    CHECK(BOT_GOOD(r) && r.xfer == 1536 && !memcmp(b, disk + (size_t)77777 * 512, 1536), "READ 3 blocks");

    /* out of range */
    r = rw10(false, DISK_BLOCKS, 1, b, 512);
    CHECK(r.err == 0 && r.status == 1 && r.stall_data && r.residue == 512 && r.xfer == 0,
          "READ past the end: err %d status %u stall %d residue %u", r.err, r.status, r.stall_data, r.residue);
    s = req_sense();
    CHECK(!s.err && s.key == 0x052100 && s.valid && s.info == DISK_BLOCKS, "sense: %06x valid %d info %u",
          s.key, s.valid, s.info);
    s = req_sense();
    CHECK(!s.err && s.key == 0 && !s.valid, "sense cleared: %06x", s.key);
    u8 last[512];
    memcpy(last, disk + DISK_BYTES - 512, 512);
    memset(b, 0x5A, 1024);
    r = rw10(true, DISK_BLOCKS - 1, 2, b, 1024);
    CHECK(r.err == 0 && r.status == 1 && !r.stall_data && r.xfer == 1024 && r.residue == 1024,
          "WRITE across the end: err %d status %u xfer %u residue %u", r.err, r.status, r.xfer, r.residue);
    CHECK(!memcmp(disk + DISK_BYTES - 512, last, 512), "last block untouched by the rejected WRITE");
    s = req_sense();
    CHECK(!s.err && s.key == 0x052100 && s.valid && s.info == DISK_BLOCKS - 1, "sense: %06x info %u", s.key, s.info);
    u8 bogus[6] = { 0xC7 };
    r = bot(bogus, 6, HN, 0, NULL);
    CHECK(r.err == 0 && r.status == 1, "unknown opcode: %u", r.status);
    s = req_sense();
    CHECK(!s.err && s.key == 0x052000, "sense: %06x", s.key);

    /* PREVENT / ALLOW MEDIUM REMOVAL, SYNCHRONIZE CACHE */
    r = prevent(true);
    CHECK(BOT_GOOD(r) && msc().prevent_removal, "PREVENT MEDIUM REMOVAL");
    r = start_stop(true, false);
    CHECK(r.err == 0 && r.status == 1 && state() == CZ_MSC_CONNECTED, "eject while prevented: %u", r.status);
    s = req_sense();
    CHECK(!s.err && s.key == 0x055302, "sense: %06x", s.key);
    r = prevent(false);
    CHECK(BOT_GOOD(r) && !msc().prevent_removal, "ALLOW MEDIUM REMOVAL");
    int sy = bd_syncs;
    u8 sc[10] = { 0x35 };
    r = bot(sc, 10, HN, 0, NULL);
    CHECK(BOT_GOOD(r) && bd_syncs == sy + 1, "SYNCHRONIZE CACHE(10): syncs +%d", bd_syncs - sy);
    u8 vf[10] = { 0x2F, 0, 0, 0, 0x10, 0, 0, 0, 64, 0 };
    r = bot(vf, 10, HN, 0, NULL);
    CHECK(BOT_GOOD(r), "VERIFY(10) 64 blocks");

    cz_msc_info_t mi = msc();
    CHECK(mi.state == CZ_MSC_CONNECTED && mi.last_io_us != 0, "still connected");
    free(b);
    free(rnd);
    free(orig);
    no_violations("SCSI");
    no_warnings("SCSI");
}

/* The PC copies an update package onto the FAT partition: write every sector
 * mtools changed in sd_pc.img (runs of <= 240 blocks, Linux usb-storage's
 * max_sectors), then SYNCHRONIZE CACHE. */
static void t_pc_copies_update(void)
{
    printf("PC copies an update package onto the card\n");
    if (!pc_disk) {
        printf("  (no FAT images: mtools not found, skipped)\n");
        return;
    }
    u32 cmds = 0, secs = 0;
    for (u32 lba = 0; lba < DISK_BLOCKS;) {
        if (!memcmp(disk + (size_t)lba * 512, pc_disk + (size_t)lba * 512, 512)) {
            lba++;
            continue;
        }
        u32 n = 1;
        while (lba + n < DISK_BLOCKS && n < 240 &&
               memcmp(disk + (size_t)(lba + n) * 512, pc_disk + (size_t)(lba + n) * 512, 512))
            n++;
        bot_t r = rw10(true, lba, (u16)n, pc_disk + (size_t)lba * 512, n * 512);
        CHECK(BOT_GOOD(r) && r.residue == 0, "WRITE(10) lba %u+%u: err %d status %u", lba, n, r.err, r.status);
        cmds++;
        secs += n;
        lba += n;
    }
    u8 sc[10] = { 0x35 };
    bot_t r = bot(sc, 10, HN, 0, NULL);
    CHECK(BOT_GOOD(r), "SYNCHRONIZE CACHE");
    printf("  %u sectors (%u KiB) in %u WRITE(10) commands\n", secs, secs / 2, cmds);
    CHECK(cmds > 0 && secs > 100, "the update changed %u sectors", secs);
    CHECK(!memcmp(disk, pc_disk, DISK_BYTES), "card differs from the PC's image after the copy");
    /* and the PC reads it all back (FAT + directory + file) */
    u8 *b = malloc(240 * 512);
    bool same = true;
    for (u32 lba = PART_START; lba < PART_START + 8192 && same; lba += 240) {
        bot_t rr = rw10(false, lba, 240, b, 240 * 512);
        same = BOT_GOOD(rr) && !memcmp(b, pc_disk + (size_t)lba * 512, 240 * 512);
    }
    CHECK(same, "read back of the first 4 MiB of the partition");
    free(b);
    no_violations("PC copy");
    no_warnings("PC copy");
}

static void t_invalid_cbw(void)
{
    printf("invalid CBW -> stall until Reset Recovery\n");
    u32 errs = msc().errors, n;
    u8 buf[512];
    /* 31 bytes, wrong signature */
    u8 cbw[31] = { 'U', 'S', 'B', 'X' };
    u32 sent;
    CHECK(h_bulk_out(0x01, cbw, 31, &sent) == H_ACK, "bad CBW sent");
    st_pump();
    CHECK(host_in(1, buf, &n) == H_STALL, "bulk IN stalled");
    u8 tcdb[6] = { 0 };
    CHECK(bot_cbw(tcdb, 6, HN, 0, 0x1234) == H_STALL, "bulk OUT stalled");
    CHECK(cz_udc_ep_is_halted(0x81) && cz_udc_ep_is_halted(0x01), "both halted (udc)");
    CHECK(M.in[1].stall && M.out[1].stall, "both STALL in DxEPCTL1");
    CHECK(msc().errors == errs + 1 && strstr(sh_last_warn, "CBW"), "error counted, logged: %s", sh_last_warn);
    sh_warns = 0;
    /* CLEAR_FEATURE alone does not unwedge */
    CHECK(clear_halt(0x81) == HC_OK && clear_halt(0x01) == HC_OK, "CLEAR_FEATURE ACKed");
    CHECK(host_in(1, buf, &n) == H_STALL && host_out(1, buf, 31) == H_STALL, "still stalled");
    CHECK(ep_status(0x81) == 1 && ep_status(0x01) == 1, "GET_STATUS: halted");
    /* Reset Recovery: Bulk-Only Mass Storage Reset, then clear both halts */
    CHECK(h_control(0x21, 0xFF, 0, 0, 0, NULL, NULL) == HC_OK, "Bulk-Only Mass Storage Reset");
    CHECK(cz_udc_ep_is_halted(0x81) && cz_udc_ep_is_halted(0x01), "halts kept until cleared");
    CHECK(clear_halt(0x81) == HC_OK && clear_halt(0x01) == HC_OK, "clear halts");
    CHECK(ep_status(0x81) == 0 && ep_status(0x01) == 0 && !M.in[1].stall && !M.out[1].stall, "not halted");
    bot_t r = tur();
    CHECK(BOT_GOOD(r), "TEST UNIT READY after Reset Recovery: %d/%u", r.err, r.status);
    r = rw10(false, 4096, 64, buf, 512);
    CHECK(r.err == 0 && r.status == 2, "READ 64 blocks into 512: phase error %d/%u", r.err, r.status);
    /* phase error: Linux does a Reset Recovery */
    CHECK(h_control(0x21, 0xFF, 0, 0, 0, NULL, NULL) == HC_OK && clear_halt(0x81) == HC_OK &&
          clear_halt(0x01) == HC_OK, "Reset Recovery after the phase error");
    u8 *big = malloc(32768);
    r = rw10(false, 4096, 64, big, 32768);
    CHECK(BOT_GOOD(r) && r.xfer == 32768 && !memcmp(big, disk + (size_t)4096 * 512, 32768), "READ after recovery");
    free(big);
    sh_warns = 0;                   /* phase error: none logged, but don't depend on it */

    /* meaningful check: LUN 1 */
    u8 c2[31] = { 0 };
    ple32(c2, 0x43425355u);
    ple32(c2 + 4, 77);
    c2[13] = 1;
    c2[14] = 6;
    CHECK(h_bulk_out(0x01, c2, 31, &sent) == H_ACK, "LUN 1 CBW sent");
    st_pump();
    CHECK(host_in(1, buf, &n) == H_STALL && cz_udc_ep_is_halted(0x01), "LUN 1: wedged");
    CHECK(h_control(0x21, 0xFF, 0, 0, 0, NULL, NULL) == HC_OK && clear_halt(0x81) == HC_OK &&
          clear_halt(0x01) == HC_OK, "Reset Recovery");
    r = tur();
    CHECK(BOT_GOOD(r), "TEST UNIT READY: %d/%u", r.err, r.status);
    CHECK(strstr(sh_last_warn, "CBW") != NULL, "logged: %s", sh_last_warn);
    sh_warns = 0;
    no_violations("invalid CBW");
}

static void t_reset_mid_read(void)
{
    printf("bus reset in the middle of a 256 KiB READ\n");
    u8 cdb[10] = { 0x28 };
    const u32 lba = 70000;
    pbe32(cdb + 2, lba);
    pbe16(cdb + 7, 512);
    u8 *buf = malloc(256 * 1024);
    CHECK(bot_cbw(cdb, 10, HI, 256 * 1024, ++tagc) == H_ACK, "CBW");
    u32 n, got = 0;
    for (int i = 0; i < 40; i++) {
        CHECK(tok_in(1, buf + got, &n) == H_ACK && n == 512, "packet %d", i);
        got += n;
    }
    CHECK(!memcmp(buf, disk + (size_t)lba * 512, got), "first 20 KiB");
    u32 seq = msc().state_seq;
    int resets = (int)dw().resets;
    host_bus_reset();
    st_pump();
    CHECK(!M.in[1].usbactep && !M.out[1].usbactep && !udc().configured && udc().address == 0,
          "endpoints deactivated by the reset");
    host_enum_done(true);
    st_pump();
    CHECK((int)dw().resets == resets + 1 && udc().connected, "reset seen");
    CHECK(state() == CZ_MSC_CONNECTED && msc().state_seq == seq, "a bus reset is not a disconnect (state %d)",
          state());
    u8 b[8];
    u32 g2;
    CHECK(h_control(0x80, 8, 0, 0, 1, b, &g2) == HC_OK && b[0] == 0, "unconfigured after the reset");
    enumerate_quick(true, 6);
    memset(buf, 0, 256 * 1024);
    bot_t r = rw10(false, lba, 512, buf, 256 * 1024);
    CHECK(BOT_GOOD(r) && r.xfer == 256 * 1024 && !memcmp(buf, disk + (size_t)lba * 512, 256 * 1024),
          "256 KiB READ after re-enumeration: err %d status %u xfer %u", r.err, r.status, r.xfer);
    r = tur();
    CHECK(BOT_GOOD(r), "TEST UNIT READY");
    free(buf);
    no_violations("reset mid-read");
    no_warnings("reset mid-read");
}

/* Linux usb-storage aborts a command that timed out with a Bulk-Only Mass
 * Storage Reset (+ CLEAR_FEATURE on both endpoints) in the middle of its data
 * stage: the driver has to stop an active IN / OUT transfer. */
static void t_bot_reset_mid_transfer(void)
{
    printf("Bulk-Only Mass Storage Reset in the middle of a READ and of a WRITE\n");
    u8 *buf = malloc(256 * 1024), pkt[1024];
    u32 n;
    u32 c0 = ct_cancels;
    /* READ: 12 packets in flight, then the reset */
    u8 rd[10] = { 0x28 };
    pbe32(rd + 2, 30000);
    pbe16(rd + 7, 512);
    CHECK(bot_cbw(rd, 10, HI, 256 * 1024, ++tagc) == H_ACK, "READ CBW");
    for (int i = 0; i < 12; i++)
        CHECK(tok_in(1, pkt, &n) == H_ACK && n == 512 && !memcmp(pkt, disk + (size_t)(30000 + i) * 512, 512),
              "READ packet %d", i);
    CHECK(h_control(0x21, 0xFF, 0, 0, 0, NULL, NULL) == HC_OK, "BOT reset during the READ");
    CHECK(clear_halt(0x81) == HC_OK && clear_halt(0x01) == HC_OK, "clear both halts");
    CHECK(host_in(1, pkt, &n) == H_NAK, "no stale READ data after the reset (got %u bytes)", n);
    CHECK(ct_cancels > c0, "READ requests cancelled (%u)", ct_cancels - c0);
    bot_t r = tur();
    CHECK(BOT_GOOD(r), "TEST UNIT READY after the aborted READ: %d/%u", r.err, r.status);
    r = rw10(false, 30000, 512, buf, 256 * 1024);
    CHECK(BOT_GOOD(r) && !memcmp(buf, disk + (size_t)30000 * 512, 256 * 1024), "READ again");
    /* WRITE: 20 packets sent, then the reset; only whole buffers reach the card */
    u8 *orig = malloc(256 * 1024);
    const u32 lba = 110000;
    memcpy(orig, disk + (size_t)lba * 512, 256 * 1024);
    rand_fill(buf, 256 * 1024);
    u8 wr[10] = { 0x2A };
    pbe32(wr + 2, lba);
    pbe16(wr + 7, 512);
    CHECK(bot_cbw(wr, 10, HO, 256 * 1024, ++tagc) == H_ACK, "WRITE CBW");
    for (int i = 0; i < 20; i++)
        CHECK(tok_out(1, buf + i * 512, 512) == H_ACK, "WRITE packet %d", i);
    c0 = ct_cancels;
    CHECK(h_control(0x21, 0xFF, 0, 0, 0, NULL, NULL) == HC_OK, "BOT reset during the WRITE");
    CHECK(clear_halt(0x81) == HC_OK && clear_halt(0x01) == HC_OK, "clear both halts");
    CHECK(ct_cancels > c0, "WRITE requests cancelled");
    CHECK(!memcmp(disk + (size_t)(lba + 20) * 512, orig + 20 * 512, (256 - 10) * 1024),
          "nothing past the aborted data written");
    r = tur();
    CHECK(BOT_GOOD(r), "TEST UNIT READY after the aborted WRITE: %d/%u", r.err, r.status);
    r = rw10(true, lba, 512, orig, 256 * 1024);
    CHECK(BOT_GOOD(r) && !memcmp(disk + (size_t)lba * 512, orig, 256 * 1024), "WRITE (restore) after the abort");
    /* SET_INTERFACE(0): endpoints back to DATA0, the function restarts */
    CHECK(h_control(0x01, 0x0B, 0, 0, 0, NULL, NULL) == HC_OK, "SET_INTERFACE(0)");
    r = rw10(false, 30000, 8, buf, 4096);
    CHECK(BOT_GOOD(r) && !memcmp(buf, disk + (size_t)30000 * 512, 4096), "READ after SET_INTERFACE");
    /* the host halts bulk-IN itself, then clears it */
    CHECK(h_control(0x02, 0x03, 0, 0x81, 0, NULL, NULL) == HC_OK && ep_status(0x81) == 1, "SET_FEATURE(HALT)");
    CHECK(host_in(1, pkt, &n) == H_STALL, "IN stalls");
    CHECK(clear_halt(0x81) == HC_OK && ep_status(0x81) == 0, "CLEAR_FEATURE(HALT)");
    r = tur();
    CHECK(BOT_GOOD(r), "TEST UNIT READY");
    CHECK(state() == CZ_MSC_CONNECTED, "still connected");
    free(buf);
    free(orig);
    no_violations("BOT reset mid-transfer");
    no_warnings("BOT reset mid-transfer");
}

static void t_suspend_resume(void)
{
    printf("suspend / resume\n");
    u32 seq = msc().state_seq;
    int sy = bd_syncs;
    host_suspend();
    st_pump();
    cz_msc_info_t mi = msc();
    CHECK(mi.state == CZ_MSC_CONNECTED && mi.suspended && mi.state_seq != seq, "suspended: state %d susp %d",
          mi.state, mi.suspended);
    CHECK(bd_syncs == sy + 1, "card synced on suspend");
    CHECK(udc().suspended && dw().suspends == 1, "udc suspended");
    u32 irqs = sh_irq_calls, steps = sh_worker_steps;
    now_us += 30000000;
    st_pump();
    CHECK(sh_irq_calls == irqs && sh_worker_steps == steps, "quiet while suspended");
    seq = msc().state_seq;
    host_resume();
    st_pump();
    mi = msc();
    CHECK(mi.state == CZ_MSC_CONNECTED && !mi.suspended && mi.state_seq != seq && !udc().suspended, "resumed");
    u8 *b = malloc(65536);
    bot_t r = rw10(false, 1000, 128, b, 65536);
    CHECK(BOT_GOOD(r) && !memcmp(b, disk + 1000 * 512, 65536), "READ after resume");
    free(b);
    no_violations("suspend/resume");
    no_warnings("suspend/resume");
}

static void pc_eject(void)
{
    u8 c[6] = { 0x1B, 0, 0, 0, 0x02, 0 };
    u32 tag = ++tagc;
    CHECK(bot_cbw(c, 6, HN, 0, tag) == H_ACK, "eject CBW");
    st_pump();
    CHECK(state() == CZ_MSC_CONNECTED, "ejected before the PC got the CSW");
    bot_t r = { 0 };
    bot_csw(&r, tag);
    CHECK(r.err == 0 && r.status == 0 && r.residue == 0, "eject CSW: %d/%u", r.err, r.status);
    st_pump();
}

static void t_eject(void)
{
    printf("eject (START STOP UNIT) while the app waits in cz_usb_msc_wait()\n");
    u32 seq = msc().state_seq;
    CHECK(cz_usb_msc_wait(seq, 0) == -CZ_ETIMEDOUT, "nothing pending");
    int sy = bd_syncs;
    u64 t0 = now_us;
    sh_bg = pc_eject;
    int w = cz_usb_msc_wait(seq, 5000);
    CHECK(w > 0 && (u32)w == msc().state_seq && (u32)w != seq, "wait returned %d", w);
    CHECK(state() == CZ_MSC_EJECTED, "state %d after eject", state());
    CHECK(now_us - t0 < 1000000, "woken by the eject, not by the timeout");
    CHECK(bd_syncs >= sy + 1, "card synced by the eject");
    bot_t r = tur();
    CHECK(r.err == 0 && r.status == 1, "TEST UNIT READY after eject: %d/%u", r.err, r.status);
    sense_t s = req_sense();
    CHECK(!s.err && s.key == 0x023A00, "NOT READY / MEDIUM NOT PRESENT: %06x", s.key);
    u8 b[512];
    r = rw10(false, 0, 1, b, 512);
    CHECK(r.err == 0 && r.status == 1 && r.stall_data, "READ without medium: %d/%u", r.err, r.status);
    s = req_sense();
    CHECK(!s.err && s.key == 0x023A00, "sense: %06x", s.key);
    u8 inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    r = bot(inq, 6, HI, 36, b);
    CHECK(BOT_GOOD(r) && r.xfer == 36, "INQUIRY still answered");
    /* the PC loads it again (eject + reload, e.g. Linux `eject -t`) */
    seq = msc().state_seq;
    r = start_stop(true, true);
    st_pump();
    CHECK(BOT_GOOD(r) && state() == CZ_MSC_CONNECTED && msc().state_seq != seq, "LOAD: state %d", state());
    r = tur();
    CHECK(BOT_GOOD(r), "TEST UNIT READY after load");
    /* fast PC: the next CBW reaches the device before the worker saw the
     * eject CSW go out - the state must still follow the CSW, and the next
     * command must get its own CSW */
    host_think = 0;
    seq = msc().state_seq;
    r = start_stop(true, false);
    CHECK(BOT_GOOD(r) && state() == CZ_MSC_CONNECTED, "fast eject: CSW %d/%u, state %d", r.err, r.status, state());
    r = tur();
    CHECK(r.err == 0 && r.status == 1 && state() == CZ_MSC_EJECTED && msc().state_seq != seq,
          "fast eject + TEST UNIT READY: %d/%u state %d", r.err, r.status, state());
    r = start_stop(true, true);
    CHECK(BOT_GOOD(r), "fast load");
    r = tur();
    CHECK(BOT_GOOD(r) && state() == CZ_MSC_CONNECTED, "fast load + TEST UNIT READY: %d/%u state %d", r.err,
          r.status, state());
    host_think = -1;
    st_pump();
    no_violations("eject");
    no_warnings("eject");
}

static void t_disconnect(void)
{
    printf("cable pulled (session end)\n");
    u32 seq = msc().state_seq;
    int sy = bd_syncs;
    host_vbus(false);
    st_pump();
    cz_msc_info_t mi = msc();
    CHECK(mi.state == CZ_MSC_DISCONNECTED && mi.state_seq != seq && mi.speed == CZ_USB_SPEED_UNKNOWN,
          "disconnected: state %d speed %d", mi.state, mi.speed);
    CHECK(bd_syncs == sy + 1, "card synced");
    CHECK(!udc().connected && !udc().configured && udc().started && dw().disconnects == 1, "udc: host gone");
    CHECK(!M.in[1].usbactep && !M.out[1].usbactep, "endpoints deactivated");
    u8 s[8] = { 0x80, 6, 0, 1, 0, 0, 18, 0 };
    CHECK(host_setup(s) == H_NORESP, "no bus without VBUS");
    CHECK(M.powered && !(M.dctl & DCTL_SFTDISCON), "still exporting, waiting for the next host");
    no_violations("disconnect");
    no_warnings("disconnect");
}

static double fs_rd_acc, fs_rd_irq, fs_wr_acc, fs_wr_irq;

static void t_full_speed(void)
{
    printf("reconnect to a full-speed host (64-byte bulk packets)\n");
    host_vbus(true);
    st_pump();
    CHECK(dw().sessions >= 1, "session request seen");
    enumerate_full(false, 9);
    CHECK(msc().speed == CZ_USB_SPEED_FULL && M.in[1].mps == 64, "full speed: mps %u", M.in[1].mps);
    u8 *b = malloc(65536), *rnd = malloc(65536), *orig = malloc(65536);
    const u32 lba = 90000;
    memcpy(orig, disk + (size_t)lba * 512, 65536);
    meter_t m0 = meter();
    bot_t r = rw10(false, lba, 128, b, 65536);
    report("FS READ(10) 64 KiB:", m0, 65536, 64, &fs_rd_acc, &fs_rd_irq);
    CHECK(BOT_GOOD(r) && r.xfer == 65536 && !memcmp(b, orig, 65536), "FS READ 64 KiB");
    rand_fill(rnd, 65536);
    m0 = meter();
    r = rw10(true, lba, 128, rnd, 65536);
    report("FS WRITE(10) 64 KiB:", m0, 65536, 64, &fs_wr_acc, &fs_wr_irq);
    CHECK(BOT_GOOD(r) && !memcmp(disk + (size_t)lba * 512, rnd, 65536), "FS WRITE 64 KiB");
    CHECK(fs_rd_acc <= 32 && fs_wr_acc <= 32, "FS overhead: %.1f / %.1f accesses per 64-byte packet", fs_rd_acc,
          fs_wr_acc);
    memset(b, 0, 65536);
    r = rw10(false, lba, 128, b, 65536);
    CHECK(BOT_GOOD(r) && !memcmp(b, rnd, 65536), "FS read back");
    r = rw10(true, lba, 128, orig, 65536);
    CHECK(BOT_GOOD(r) && !memcmp(disk + (size_t)lba * 512, orig, 65536), "FS restore");
    /* 36-byte INQUIRY (short packet) and a 1-block read into a bigger buffer (ZLP at 64) */
    u8 inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    r = bot(inq, 6, HI, 36, b);
    CHECK(BOT_GOOD(r) && r.xfer == 36, "FS INQUIRY");
    r = rw10(false, lba, 1, b, 1024);
    CHECK(BOT_GOOD(r) && r.xfer == 512 && r.residue == 512 && !memcmp(b, orig, 512), "FS READ + ZLP");
    free(b);
    free(rnd);
    free(orig);
    no_violations("full speed");
    no_warnings("full speed");
}

static void t_shell(void)
{
    printf("shell commands while exported\n");
    CHECK(run_cmd(usbmsc_shell_cmd, "usbmsc status") == 0, "usbmsc status");
    CHECK(strstr(sh_tty(), "state:      connected") && strstr(sh_tty(), "dwc2, started, configured") &&
          strstr(sh_tty(), "full speed (12M)") && strstr(sh_tty(), "131072 blocks (64 MiB)") &&
          strstr(sh_tty(), "address 9"), "usbmsc status:\n%s", sh_tty());
    CHECK(run_cmd(dwc2_shell_cmd, "dwc2") == 0 && strstr(sh_tty(), "started, connected, configured") &&
          strstr(sh_tty(), "speed full, address 9"), "dwc2:\n%s", sh_tty());
    CHECK(run_cmd(dwc2_shell_cmd, "dwc2 start") == 1 && strstr(sh_tty(), "controller in use"),
          "test gadget refused while exported:\n%s", sh_tty());
    CHECK(run_cmd(dwc2_shell_cmd, "dwc2 probe") == 0 && strstr(sh_tty(), "in use") && M.powered,
          "probe while exported:\n%s", sh_tty());
    CHECK(run_cmd(dwc2_shell_cmd, "dwc2 regs") == 0 && strstr(sh_tty(), "DIEPCTL"), "regs");
    CHECK(run_cmd(usbmsc_shell_cmd, "usbmsc start") == 1, "usbmsc start while running");
    bot_t r = tur();
    CHECK(BOT_GOOD(r) && state() == CZ_MSC_CONNECTED, "still exported after the shell commands");
    sh_warns = 0;                   /* "start failed" warning of `dwc2 start` */
    no_violations("shell");
}

/* SET_CONFIGURATION(0): Linux deauthorize / udisks power-off = eject */
static void t_deconfigure(void)
{
    printf("SET_CONFIGURATION(0) by the PC\n");
    u32 seq = msc().state_seq;
    CHECK(h_control(0x00, 9, 0, 0, 0, NULL, NULL) == HC_OK, "SET_CONFIGURATION(0)");
    CHECK(state() == CZ_MSC_EJECTED && msc().state_seq != seq, "treated as eject: state %d", state());
    CHECK(!udc().configured && !M.in[1].usbactep && !M.out[1].usbactep && ct_outstanding() == 0,
          "endpoints off, nothing queued");
    u8 b[4];
    u32 got;
    CHECK(h_control(0x80, 8, 0, 0, 1, b, &got) == HC_OK && b[0] == 0, "GET_CONFIGURATION 0");
    CHECK(h_control(0xA1, 0xFE, 0, 0, 1, b, &got) == HC_STALL, "no class requests unconfigured");
    no_violations("deconfigure");
    no_warnings("deconfigure");
}

static void t_stop(void)
{
    printf("cz_usb_msc_stop()\n");
    int off = sh_power_off_calls, sy = bd_syncs;
    cz_usb_msc_stop();
    CHECK(state() == CZ_MSC_OFF, "state %d", state());
    CHECK(!M.powered && sh_power_off_calls == off + 1, "USB power domain off (%d calls)", sh_power_off_calls - off);
    CHECK(!sh_irq_registered(), "IRQ released");
    CHECK(M.dctl & DCTL_SFTDISCON, "soft-disconnected before the power went off");
    CHECK(bd_syncs >= sy + 1, "card synced");
    CHECK(!udc().started && !udc().connected && !dw().started, "udc stopped");
    u8 s[8] = { 0x80, 6, 0, 1, 0, 0, 18, 0 };
    CHECK(host_setup(s) == H_NORESP, "device gone from the bus");
    u64 acc = M.rd + M.wr;
    now_us += 10000000;
    st_pump();
    cz_usb_msc_stop();
    CHECK(M.rd + M.wr == acc && M.unpowered_access == 0, "no register access after stop");
    CHECK(state() == CZ_MSC_OFF, "stop twice");
    CHECK(run_cmd(usbmsc_shell_cmd, "usbmsc status") == 0 && strstr(sh_tty(), "state:      off") &&
          strstr(sh_tty(), "controller: dwc2\n"), "status after stop:\n%s", sh_tty());
    no_violations("stop");
    no_warnings("stop");
}

/* the user flow through the shell: /sd unmounted for the export, stop in the
 * middle of a transfer, /sd mounted again (only once the export is off) */
static void t_shell_flow(void)
{
    printf("usbmsc start -f / stop in the middle of a READ\n");
    sh_set_sd_mounted(true, "sd0p1");
    CHECK(run_cmd(usbmsc_shell_cmd, "usbmsc start") == 1 && strstr(sh_tty(), "is mounted") && !M.powered,
          "refused while /sd is mounted");
    int um = sh_umounts, mo = sh_mounts;
    CHECK(run_cmd(usbmsc_shell_cmd, "usbmsc start -f") == 0 && strstr(sh_tty(), "exporting sd0"), "start -f:\n%s",
          sh_tty());
    CHECK(sh_umounts == um + 1 && !sh_sd_source() && sh_vfs_syncs >= 1, "/sd synced + unmounted");
    CHECK(state() == CZ_MSC_WAITING && M.powered && sh_irq_registered(), "exporting again");
    CHECK(sh_irq_registers == 2 && sh_threads_created == 1, "worker thread reused (%d)", sh_threads_created);
    memset(&H, 0, sizeof(H));
    enumerate_quick(true, 3);
    /* READ in flight, the app stops the export */
    u8 cdb[10] = { 0x28 };
    pbe32(cdb + 2, 50000);
    pbe16(cdb + 7, 512);
    u8 pkt[1024];
    u32 n;
    CHECK(bot_cbw(cdb, 10, HI, 256 * 1024, ++tagc) == H_ACK, "CBW");
    for (int i = 0; i < 10; i++)
        CHECK(tok_in(1, pkt, &n) == H_ACK && n == 512, "packet %d", i);
    int sy = bd_syncs;
    CHECK(run_cmd(usbmsc_shell_cmd, "usbmsc stop") == 0 && strstr(sh_tty(), "/sd mounted again"),
          "stop:\n%s", sh_tty());
    CHECK(sh_mounts == mo + 1 && sh_sd_source() && !strcmp(sh_sd_source(), "sd0p1"), "remounted sd0p1");
    CHECK(state() == CZ_MSC_OFF && !M.powered && !sh_irq_registered() && bd_syncs >= sy + 1, "stopped mid-transfer");
    CHECK(host_in(1, pkt, &n) == H_NORESP, "device gone");
    no_violations("shell flow");
    no_warnings("shell flow");
}

/* board without VBUS sensing semantics: the cable is pulled, the bus goes
 * idle (suspend) and B-session valid drops */
static void t_vbus_lost_on_suspend(void)
{
    printf("cable pulled, seen as suspend without B-session\n");
    sh_set_sd_mounted(false, NULL);
    CHECK(cz_usb_msc_start("sd0", true) == 0, "start read-only");
    memset(&H, 0, sizeof(H));
    enumerate_quick(true, 4);
    CHECK(msc().read_only, "read-only");
    u8 b[1024];
    bot_t r = rw10(true, 5000, 1, b, 512);
    CHECK(r.err == 0 && r.status == 1, "WRITE to a read-only export");
    sense_t s = req_sense();
    CHECK(!s.err && s.key == 0x072700, "DATA PROTECT / WRITE PROTECTED: %06x", s.key);
    u8 ms[6] = { 0x1A, 0, 0x3F, 0, 192, 0 };
    r = bot(ms, 6, HI, 192, b);
    CHECK(BOT_GOOD(r) && (b[2] & 0x80), "MODE SENSE: WP bit");
    M.vbus = false;                  /* B-session valid drops ... */
    host_suspend();                  /* ... and the bus goes idle */
    st_pump();
    CHECK(state() == CZ_MSC_DISCONNECTED && !msc().suspended, "disconnected, not suspended (state %d)", state());
    M.vbus = true;
    cz_usb_msc_stop();
    CHECK(state() == CZ_MSC_OFF && !M.powered, "stopped");
    no_violations("VBUS lost");
    no_warnings("VBUS lost");
}


/* ======================================================================
 * USB serial console (services/usb/acm.c) on the same controller
 * ====================================================================== */
#include <cz/usb_console.h>

/* the session's shell (cz_shell_run) is played by the test: the "usbsh"
 * thread is only run at the end of a session, when its tty is closed */
void cz_shell_run(cz_tty_t *t)
{
    u8 b[16];
    int r = t->read(t, b, sizeof(b), 1000);
    CHECK(r == -CZ_ECLOSED, "session shell: read on a closed port returned %d", r);
}

static cz_usb_console_info_t con(void)
{
    cz_usb_console_info_t ci;
    cz_usb_console_info(&ci);
    return ci;
}

static cz_tty_t *acm_tty(void) { return (cz_tty_t *)sh_usbsh_arg; }   /* sess_t starts with its tty */

static void acm_end_session(void)
{
    cz_thread_fn fn = sh_usbsh_fn;
    sh_usbsh_fn = NULL;
    if (fn)
        fn(sh_usbsh_arg);             /* reads -CZ_ECLOSED, frees the session */
}

static void acm_enumerate(bool hs, u8 addr, bool full)
{
    u8 b[256];
    u32 got;
    bus_reset(hs);
    CHECK(get_desc(1, 0, 0, 18, b, &got) == HC_OK && got == 18, "acm: device descriptor");
    CHECK(b[4] == 2 && b[5] == 0 && b[6] == 0 && le16(b + 8) == 0x1209, "acm: device class %u/%u/%u", b[4], b[5], b[6]);
    CHECK(h_control(0x00, 5, addr, 0, 0, NULL, NULL) == HC_OK, "acm: SET_ADDRESS");
    CHECK(get_desc(2, 0, 0, 9, b, &got) == HC_OK && got == 9 && le16(b + 2) == 67 && b[4] == 2,
          "acm: config header: total %u, %u interfaces", le16(b + 2), b[4]);
    CHECK(get_desc(2, 0, 0, 255, b, &got) == HC_OK && got == 67, "acm: config %u bytes", got);
    if (full) {
        u16 mps = hs ? 512 : 64;
        int ifs = 0, cdc = 0, eps = 0;
        for (u32 p = 0; p + 2 <= got && b[p] >= 2; p += b[p]) {
            if (b[p + 1] == 4) {
                ifs++;
                CHECK(b[p + 2] == 0 ? (b[p + 5] == 2 && b[p + 6] == 2 && b[p + 4] == 1)
                                    : (b[p + 5] == 0x0A && b[p + 4] == 2), "acm: interface %u", b[p + 2]);
            } else if (b[p + 1] == 0x24) {
                cdc++;
            } else if (b[p + 1] == 5) {
                eps++;
                u8 ep = b[p + 2], type = b[p + 3];
                u16 m = le16(b + p + 4);
                CHECK(ep == 0x82 ? (type == 3 && m == 16 && b[p + 6]) : (type == 2 && m == mps && (ep == 0x81 || ep == 0x01)),
                      "acm: endpoint %02x type %u mps %u", ep, type, m);
            }
        }
        CHECK(ifs == 2 && cdc == 4 && eps == 3, "acm: %d interfaces, %d CDC descriptors, %d endpoints", ifs, cdc, eps);
        CHECK(get_desc(7, 0, 0, 255, b, &got) == HC_OK && got == 67 && b[1] == 7, "acm: other speed config");
        CHECK(get_desc(3, 3, 0x0409, 255, b, &got) == HC_OK && got >= 4 && b[2] == 'C' && b[4] == 'Z',
              "acm: serial string");
    }
    CHECK(h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK, "acm: SET_CONFIGURATION");
    CHECK(con().configured, "acm: configured");
}

/* the PC reads whatever the device has queued on bulk IN */
static u8 pc_rx[65536];
static u32 pc_rx_len, pc_rx_want;
static void pc_drain(void)
{
    for (;;) {
        u32 got = 0;
        int r = h_bulk_in(0x81, pc_rx + pc_rx_len, sizeof(pc_rx) - pc_rx_len, &got);
        pc_rx_len += got;
        if (r != H_ACK || !got)
            break;
    }
    if (pc_rx_len < pc_rx_want)
        sh_bg = pc_drain;         /* the writer is still blocked: again at its next sleep */
}

static void t_acm(void)
{
    printf("USB serial console (CDC ACM)\n");
    sh_set_sd_mounted(true, "sd0");
    memset(&H, 0, sizeof(H));
    int created = sh_usbsh_created;
    CHECK(cz_usb_console_start() == 0, "console start");
    st_pump();
    CHECK(M.powered && con().running && !con().configured, "acm: powered, waiting");
    acm_enumerate(true, 7, true);
    CHECK(M.in[1].usbactep && M.in[1].type == 2 && M.in[1].mps == 512, "acm: bulk IN 1");
    CHECK(M.in[2].usbactep && M.in[2].type == 3 && M.in[2].mps == 16, "acm: interrupt IN 2 (type %u mps %u)",
          M.in[2].type, M.in[2].mps);
    CHECK(M.in[2].txfnum && M.in[2].txfnum != M.in[1].txfnum, "acm: TX FIFOs %u / %u", M.in[1].txfnum,
          M.in[2].txfnum);
    CHECK(M.out[1].epena && M.out[1].xfersize >= 512, "acm: OUT armed (%u)", M.out[1].xfersize);
    /* line coding: ep0 OUT data stage */
    u8 lc[7] = { 0x80, 0x25, 0, 0, 0, 0, 8 }, lb[8] = { 0 };
    u32 got;
    CHECK(h_control(0x21, 0x20, 0, 0, 7, lc, NULL) == HC_OK, "SET_LINE_CODING");
    CHECK(h_control(0xA1, 0x21, 0, 0, 7, lb, &got) == HC_OK && got == 7 && !memcmp(lb, lc, 7),
          "GET_LINE_CODING %u %02x%02x", got, lb[0], lb[1]);
    CHECK(con().baud == 9600, "baud %u", con().baud);
    CHECK(h_control(0x21, 0x20, 0, 0, 3, lc, NULL) == HC_STALL, "short SET_LINE_CODING stalls");
    CHECK(h_control(0x21, 0x23, 250, 0, 0, NULL, NULL) == HC_OK, "SEND_BREAK");
    /* DTR: a session + SERIAL_STATE on the interrupt endpoint */
    CHECK(h_control(0x21, 0x22, 3, 0, 0, NULL, NULL) == HC_OK, "SET_CONTROL_LINE_STATE(DTR)");
    CHECK(sh_usbsh_created == created + 1 && con().open && con().sessions >= 1, "session started");
    u8 nb[64];
    CHECK(tok_in(2, nb, &got) == H_ACK && got == 10 && nb[0] == 0xA1 && nb[1] == 0x20 && nb[8] == 3,
          "SERIAL_STATE notification (%u bytes)", got);
    cz_tty_t *t = acm_tty();
    /* PC -> shell */
    u32 sent;
    CHECK(h_bulk_out(0x01, (const u8 *)"hello\r", 6, &sent) == H_ACK && sent == 6, "bulk OUT");
    st_pump();
    char rb[64];
    int n = t->read(t, rb, sizeof(rb), 0);
    CHECK(n == 6 && !memcmp(rb, "hello\r", 6), "tty read %d", n);
    CHECK(t->read(t, rb, sizeof(rb), 0) == 0, "nothing more");
    /* shell -> PC: short, exactly one packet (ZLP), more than the ring (blocks) */
    static u8 pat[20000];
    for (u32 i = 0; i < sizeof(pat); i++)
        pat[i] = (u8)(i * 7 + (i >> 8));
    CHECK(t->write(t, pat, 1000) == 1000, "tty write");
    pc_rx_len = 0;
    CHECK(h_bulk_in(0x81, pc_rx, sizeof(pc_rx), &got) == H_ACK && got == 1000 && !memcmp(pc_rx, pat, 1000),
          "PC got %u", got);
    CHECK(t->write(t, pat, 512) == 512, "tty write 512");
    CHECK(h_bulk_in(0x81, pc_rx, sizeof(pc_rx), &got) == H_ACK && got == 512 && !memcmp(pc_rx, pat, 512),
          "512 bytes end with a ZLP (PC got %u)", got);
    pc_rx_len = 0;
    pc_rx_want = sizeof(pat);
    sh_bg = pc_drain;
    CHECK(t->write(t, pat, sizeof(pat)) == (int)sizeof(pat), "tty write 20000 (ring 16384)");
    sh_bg = NULL;
    pc_drain();
    CHECK(pc_rx_len == sizeof(pat) && !memcmp(pc_rx, pat, sizeof(pat)), "PC got %u of %u in order", pc_rx_len,
          (unsigned)sizeof(pat));
    CHECK(con().tx_dropped == 0, "nothing dropped");
    /* PC -> shell faster than it reads: NAK (flow control), nothing lost */
    CHECK(h_bulk_out(0x01, pat, sizeof(pat), &sent) == H_NAK && sent >= 8192 && sent < sizeof(pat),
          "device NAKs when its ring is full (accepted %u)", sent);
    static u8 back[20000];
    u32 have = 0;
    while (have < sent) {
        n = t->read(t, back + have, sizeof(back) - have, 0);
        if (n <= 0)
            break;
        have += (u32)n;
        st_pump();
    }
    CHECK(have == sent, "shell read %u of %u", have, sent);
    u32 rest;
    CHECK(h_bulk_out(0x01, pat + sent, sizeof(pat) - sent, &rest) == H_ACK && sent + rest == sizeof(pat), "rest");
    st_pump();
    while (have < sizeof(pat) && (n = t->read(t, back + have, sizeof(back) - have, 0)) > 0)
        have += (u32)n;
    CHECK(have == sizeof(pat) && !memcmp(back, pat, sizeof(pat)), "PC -> shell %u bytes in order", have);
    /* DTR off: the session ends; DTR on: a new one */
    CHECK(h_control(0x21, 0x22, 0, 0, 0, NULL, NULL) == HC_OK, "DTR off");
    CHECK(t->read(t, rb, sizeof(rb), 0) == -CZ_ECLOSED && !con().open, "closed session reads -ECLOSED");
    u32 dropped = con().tx_dropped;
    t->write(t, "x", 1);
    CHECK(con().tx_dropped == dropped + 1, "write to a closed session dropped");
    acm_end_session();
    CHECK(h_control(0x21, 0x22, 1, 0, 0, NULL, NULL) == HC_OK && sh_usbsh_created == created + 2, "DTR on again");
    CHECK(tok_in(2, nb, &got) == H_ACK && got == 10, "SERIAL_STATE again");
    /* output the PC never read: the next DTR on drops it and cancels the IN
     * request, the new session's output goes out alone */
    t = acm_tty();
    CHECK(t->write(t, pat, 1000) == 1000, "write that the PC does not read");
    CHECK(h_control(0x21, 0x22, 0, 0, 0, NULL, NULL) == HC_OK, "DTR off with output pending");
    acm_end_session();
    dropped = con().tx_dropped;
    CHECK(h_control(0x21, 0x22, 1, 0, 0, NULL, NULL) == HC_OK && sh_usbsh_created == created + 3, "DTR on: new session");
    st_pump();
    CHECK(con().tx_dropped == dropped + 1000, "unread output dropped (%u)", con().tx_dropped - dropped);
    CHECK(tok_in(2, nb, &got) == H_ACK && got == 10, "SERIAL_STATE");
    t = acm_tty();
    CHECK(t->write(t, "new", 3) == 3, "new session writes");
    st_pump();
    CHECK(h_bulk_in(0x81, pc_rx, sizeof(pc_rx), &got) == H_ACK && got == 3 && !memcmp(pc_rx, "new", 3),
          "PC gets only the new output (%u bytes)", got);
    CHECK(h_bulk_in(0x81, pc_rx, sizeof(pc_rx), &got) == H_NAK, "nothing else queued");
    /* bus reset closes it; the host re-enumerates at full speed */
    t = acm_tty();
    bus_reset(false);
    CHECK(t->read(t, rb, sizeof(rb), 0) == -CZ_ECLOSED, "bus reset closes the session");
    acm_end_session();
    acm_enumerate(false, 8, true);
    CHECK(h_control(0x21, 0x22, 1, 0, 0, NULL, NULL) == HC_OK && sh_usbsh_created == created + 4, "FS session");
    t = acm_tty();
    CHECK(h_bulk_out(0x01, pat, 100, &sent) == H_ACK, "FS OUT");
    st_pump();
    CHECK(t->read(t, rb, sizeof(rb), 0) == 64 && !memcmp(rb, pat, 64), "FS read");
    CHECK(t->write(t, pat, 64) == 64 && h_bulk_in(0x81, pc_rx, sizeof(pc_rx), &got) == H_ACK && got == 64,
          "FS: 64 bytes + ZLP (%u)", got);
    /* the USB drive takes the port; the console comes back after it */
    sh_set_sd_mounted(false, NULL);
    CHECK(cz_usb_msc_start("sd0", false) == 0, "drive start while the console runs");
    st_pump();
    CHECK(con().paused && !con().running, "console paused");
    CHECK(t->read(t, rb, sizeof(rb), 0) == -CZ_ECLOSED, "session closed by the drive");
    acm_end_session();
    memset(&H, 0, sizeof(H));
    enumerate_quick(true, 9);
    u8 inq[6] = { 0x12, 0, 0, 0, 36, 0 }, ib[64];
    bot_t r = bot(inq, 6, HI, 36, ib);
    CHECK(BOT_GOOD(r), "drive works after the console");
    CHECK(cz_usb_console_start() == 0 && con().paused && !con().running, "start while paused: deferred");
    cz_usb_msc_stop();
    st_pump();
    CHECK(con().running && !con().paused && M.powered, "console resumed after the drive");
    memset(&H, 0, sizeof(H));
    acm_enumerate(true, 10, false);
    CHECK(h_control(0x21, 0x22, 1, 0, 0, NULL, NULL) == HC_OK, "DTR after resume");
    t = acm_tty();
    CHECK(t->write(t, "ok", 2) == 2 && h_bulk_in(0x81, pc_rx, sizeof(pc_rx), &got) == H_ACK && got == 2, "data after resume");
    cz_usb_console_stop();
    st_pump();
    CHECK(!con().running && !M.powered, "console off, controller off");
    CHECK(t->read(t, rb, sizeof(rb), 0) == -CZ_ECLOSED, "session closed by stop");
    acm_end_session();
    no_violations("acm");
    no_warnings("acm");
}

/* ====================================================================== */
int main(int argc, char **argv)
{
    const char *img = NULL, *img_pc = NULL, *img_out = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) {
            verbose = true;
        } else if (!strcmp(argv[i], "--mkdisk") && i + 1 < argc) {
            u8 *dk = malloc(DISK_BYTES);
            make_pattern_disk(dk);
            FILE *f = fopen(argv[i + 1], "wb");
            if (!f || fwrite(dk, 1, DISK_BYTES, f) != DISK_BYTES || fclose(f)) {
                printf("cannot write %s\n", argv[i + 1]);
                return 2;
            }
            free(dk);
            return 0;
        } else if (!strcmp(argv[i], "--images") && i + 3 < argc) {
            img = argv[i + 1];
            img_pc = argv[i + 2];
            img_out = argv[i + 3];
            i += 3;
        } else {
            printf("usage: %s [-v] [--images sd.img sd_pc.img out.img] | --mkdisk sd.img\n", argv[0]);
            return 2;
        }
    }
    if (img) {
        disk = load_image(img);
        pc_disk = load_image(img_pc);
        printf("card: %s (MBR + FAT32 by mtools), PC side: %s\n", img, img_pc);
    } else {
        disk = malloc(DISK_BYTES);
        make_pattern_disk(disk);
        printf("card: synthetic 64 MiB pattern disk with an MBR\n");
    }
    CHECK(cz_blockdev_register(&sd0) == 0, "register sd0");
    memset(&M, 0, sizeof(M));
    M.vbus = M.vbus_effective_for_host = true;      /* cable in, Slave position */
    now_us = 1000000;

    t_before_start();
    t_start();
    t_enumeration_hs();
    t_scsi();
    t_pc_copies_update();
    t_invalid_cbw();
    t_reset_mid_read();
    t_bot_reset_mid_transfer();
    t_suspend_resume();
    t_eject();
    t_disconnect();
    t_full_speed();
    t_shell();
    t_deconfigure();
    t_stop();
    t_shell_flow();
    t_vbus_lost_on_suspend();
    t_acm();

    CHECK(bd_bad_ctx == 0, "%d block device calls from the wrong context", bd_bad_ctx);
    CHECK(ct_outstanding() == 0, "%d requests never completed", ct_outstanding());
    printf("contract: %u gadget callbacks + completions checked (%u completions, %u -ESHUTDOWN, %u -ECANCELED)\n",
           ct_callbacks, ct_completions, ct_shutdowns, ct_cancels);
    if (pc_disk)
        CHECK(!memcmp(disk, pc_disk, DISK_BYTES), "final card differs from the PC's image");
    if (img_out) {
        FILE *f = fopen(img_out, "wb");
        CHECK(f && fwrite(disk, 1, DISK_BYTES, f) == DISK_BYTES && !fclose(f), "write %s", img_out);
    }
    printf("summary: HS %.1f / %.1f register accesses per 512-byte packet (IN / OUT), %.0f / %.0f IRQs per MiB;\n"
           "         FS %.1f / %.1f per 64-byte packet, %.0f / %.0f IRQs per MiB; card I/O %d reads (%llu blocks), "
           "%d writes (%llu blocks), %d syncs\n",
           hs_rd_acc, hs_wr_acc, hs_rd_irq, hs_wr_irq, fs_rd_acc, fs_wr_acc, fs_rd_irq, fs_wr_irq, bd_reads,
           (unsigned long long)bd_read_blocks, bd_writes, (unsigned long long)bd_write_blocks, bd_syncs);
    printf("usb_stack: %d checks, %d failed (model: %llu register reads, %llu writes, %u IN / %u OUT packets)\n",
           n_checks, n_fail, (unsigned long long)M.rd, (unsigned long long)M.wr, M.in_pkts, M.out_pkts);
    free(disk);
    free(pc_disk);
    return n_fail ? 1 : 0;
}
