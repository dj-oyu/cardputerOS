/* SD card protocol layer: card identification (CMD0/8/ACMD41/2/3/9/7),
 * ACMD51 + ACMD6 4-bit bus, CMD6 high-speed (50 MHz), multi-block transfers
 * (CMD17/18/24/25 + CMD12), retries and error recovery, a small write-through
 * sector cache, the "sd0" block device and the `sdinfo` shell command.
 * Host controllers: sdhost.c (default, real hardware) and sdhci.c.
 * (owner: drivers/storage)                                                  */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/hal.h>
#include <cz/fs_sd.h>
#include <cz/tty.h>
#include <string.h>
#include "sd_priv.h"

#define TAG "sd"

/* card status (R1) */
#define R1_OUT_OF_RANGE    (1u << 31)
#define R1_ADDRESS_ERROR   (1u << 30)
#define R1_BLOCK_LEN_ERROR (1u << 29)
#define R1_WP_VIOLATION    (1u << 26)
#define R1_CARD_ECC_FAILED (1u << 21)
#define R1_CC_ERROR        (1u << 20)
#define R1_ERROR           (1u << 19)
#define R1_READY_FOR_DATA  (1u << 8)
#define R1_STATE(x)        (((x) >> 9) & 0xF)
#define R1_DATA_ERRORS (R1_OUT_OF_RANGE | R1_ADDRESS_ERROR | R1_BLOCK_LEN_ERROR | R1_WP_VIOLATION | \
                        R1_CARD_ECC_FAILED | R1_CC_ERROR | R1_ERROR)
enum { ST_IDLE = 0, ST_READY, ST_IDENT, ST_STBY, ST_TRAN, ST_DATA, ST_RCV, ST_PRG, ST_DIS };

#define OCR_BUSY   0x80000000u
#define OCR_CCS    0x40000000u
#define OCR_XPC    0x10000000u
#define OCR_VOLT   0x00FF8000u

#define CACHE_N    32

typedef struct {
    sd_host_t host;
    bool present, v2, sdhc, hs, dma_allowed;
    u32  rca, ocr, cid[4], csd[4];
    u8   scr[8];
    u64  blocks;
    cz_mutex_t lock;
    cz_blockdev_t bdev;
    u64  rd_blocks, wr_blocks;
    u32  rd_reqs, wr_reqs, errors, retries, reinits, hits, misses;
    u32  gen;                   /* cz_sd_media_gen(): ++ when a card comes or goes  */
    u32  insertion;             /* ++ in sd_bringup                                  */
    u64  seen_ms;               /* when the card last answered                       */
    bool table_dirty;           /* something wrote outside the partitions           */
    void (*lost_cb)(void);
} sd_card_t;

static sd_card_t card;
static u8 scratch[512] CZ_ALIGNED(64);

/* ---------------------------------------------------------------- sector cache
 * Write-through LRU cache of single-block reads (FAT / directory sectors).
 * Multi-block reads bypass it (streaming data must not evict metadata).   */
static struct { u64 lba; u32 stamp; bool valid; } centry[CACHE_N];
static u8 *cdata;
static u32 cstamp;

static bool cache_get(u64 lba, void *buf)
{
    if (!cdata)
        return false;
    for (int i = 0; i < CACHE_N; i++) {
        if (centry[i].valid && centry[i].lba == lba) {
            memcpy(buf, cdata + i * 512, 512);
            centry[i].stamp = ++cstamp;
            return true;
        }
    }
    return false;
}

static void cache_put(u64 lba, const void *buf)
{
    if (!cdata)
        return;
    int victim = 0;
    for (int i = 0; i < CACHE_N; i++) {
        if (centry[i].valid && centry[i].lba == lba) { victim = i; break; }
        if (!centry[i].valid) { victim = i; break; }
        if (centry[i].stamp < centry[victim].stamp)
            victim = i;
    }
    memcpy(cdata + victim * 512, buf, 512);
    centry[victim].lba = lba;
    centry[victim].valid = true;
    centry[victim].stamp = ++cstamp;
}

static void cache_update(u64 lba, u32 count, const void *buf, bool invalidate)
{
    for (int i = 0; i < CACHE_N; i++) {
        if (centry[i].valid && centry[i].lba >= lba && centry[i].lba < lba + count) {
            if (invalidate)
                centry[i].valid = false;
            else
                memcpy(cdata + i * 512, (const u8 *)buf + (centry[i].lba - lba) * 512, 512);
        }
    }
}

static void cache_clear(void)
{
    for (int i = 0; i < CACHE_N; i++)
        centry[i].valid = false;
}

/* ---------------------------------------------------------------- commands */
static int cmd(u8 idx, u32 arg, u8 rsp, u32 *resp0)
{
    sd_cmd_t c = { .idx = idx, .arg = arg, .rsp = rsp };
    int r = card.host.ops->cmd(&card.host, &c);
    if (resp0)
        *resp0 = c.resp[0];
    return r;
}

static int read_reg(u8 idx, u32 arg, bool app, void *buf, u32 len)
{
    if (app) {
        u32 st;
        int r = cmd(55, card.rca << 16, SD_RSP_R1, &st);
        if (r)
            return r;
    }
    sd_cmd_t c = { .idx = idx, .arg = arg, .rsp = SD_RSP_R1, .data = SD_DATA_READ,
                   .buf = buf, .blksz = len, .blocks = 1, .timeout_ms = 250 };
    return card.host.ops->cmd(&card.host, &c);
}

static u32 reg_bits(const u32 *r, int start, int len)
{
    u32 v = 0;
    for (int i = len - 1; i >= 0; i--) {
        int b = start + i;
        v = (v << 1) | ((r[b >> 5] >> (b & 31)) & 1u);
    }
    return v;
}

static int wait_ready(int timeout_ms)
{
    u64 t0 = cz_time_us();
    bool slept = false;
    for (;;) {
        u32 st = 0;
        int r = cmd(13, card.rca << 16, SD_RSP_R1, &st);
        if (r == 0 && (st & R1_READY_FOR_DATA) && R1_STATE(st) == ST_TRAN) {
            sd_wstat_note(SDW_READY, t0, slept);
            return 0;
        }
        if (r == 0 && (R1_STATE(st) == ST_DATA || R1_STATE(st) == ST_RCV))
            (void)cmd(12, 0, SD_RSP_R1B, NULL);        /* stuck mid transfer */
        u64 el = cz_time_us() - t0;
        if (el > (u64)timeout_ms * 1000) {
            CZ_LOGD(TAG, "card not ready: r=%d status %08x", r, (unsigned)st);
            sd_wstat_note(SDW_READY, t0, slept);
            return r ? r : -CZ_ETIMEDOUT;
        }
        if (el < 200) {
            cz_delay_us(20);
        } else {
            slept = true;
            sd_wstats[SDW_READY].sleeps++;
            cz_sleep_us(500);
        }
    }
}

/* ---------------------------------------------------------------- identification */
static int card_identify(void)
{
    sd_host_t *h = &card.host;
    card.present = false;
    card.rca = 0;
    card.hs = false;
    card.v2 = false;
    h->card_blocks = 0;
    h->use_dma = false;                 /* tiny register reads: PIO */
    int r = h->ops->init(h);
    if (r)
        return r;
    cz_sleep_ms(1);                     /* >= 74 clocks before CMD0 */

    (void)cmd(0, 0, SD_RSP_NONE, NULL);
    u32 r7 = 0;
    r = cmd(8, 0x1AA, SD_RSP_R1, &r7);
    if (r == 0) {
        if ((r7 & 0xFFF) != 0x1AA) {
            CZ_LOGW(TAG, "CMD8 echo mismatch %08x: unusable card", (unsigned)r7);
            return -CZ_ENODEV;
        }
        card.v2 = true;
    } else if (r == -CZ_ETIMEDOUT) {
        h->ops->reset_lines(h);         /* SD 1.x card (or no card) */
        (void)cmd(0, 0, SD_RSP_NONE, NULL);
    } else {
        return -CZ_ENODEV;
    }

    u32 ocr = 0, arg = OCR_VOLT | (card.v2 ? (OCR_CCS | OCR_XPC) : 0);
    u64 deadline = cz_time_ms() + 1000;
    for (int i = 0;; i++) {
        u32 st;
        r = cmd(55, 0, SD_RSP_R1, &st);
        if (r == 0)
            r = cmd(41, arg, SD_RSP_R3, &ocr);
        if (r) {
            if (i == 0)
                return -CZ_ENODEV;      /* nothing answers: no card */
            h->ops->reset_lines(h);
        } else if (ocr & OCR_BUSY) {
            break;
        }
        if (cz_time_ms() > deadline) {
            CZ_LOGW(TAG, "ACMD41 timeout (ocr %08x)", (unsigned)ocr);
            return -CZ_ETIMEDOUT;
        }
        cz_sleep_ms(5);
    }
    card.ocr = ocr;
    card.sdhc = card.v2 && (ocr & OCR_CCS);

    sd_cmd_t c = { .idx = 2, .rsp = SD_RSP_R2 };
    if ((r = h->ops->cmd(h, &c)) != 0)
        return r;
    memcpy(card.cid, c.resp, sizeof(card.cid));

    for (int i = 0; i < 3; i++) {
        u32 r6 = 0;
        r = cmd(3, 0, SD_RSP_R1, &r6);
        card.rca = r6 >> 16;
        if (r == 0 && card.rca)
            break;
    }
    if (r || !card.rca)
        return r ? r : -CZ_EIO;

    c = (sd_cmd_t){ .idx = 9, .arg = card.rca << 16, .rsp = SD_RSP_R2 };
    if ((r = h->ops->cmd(h, &c)) != 0)
        return r;
    memcpy(card.csd, c.resp, sizeof(card.csd));
    u32 structure = reg_bits(card.csd, 126, 2);
    if (structure == 0) {
        u32 c_size = reg_bits(card.csd, 62, 12), mult = reg_bits(card.csd, 47, 3);
        u32 bl_len = reg_bits(card.csd, 80, 4);
        card.blocks = (((u64)(c_size + 1) << (mult + 2)) << bl_len) >> 9;
    } else if (structure == 1) {
        card.blocks = (u64)(reg_bits(card.csd, 48, 22) + 1) << 10;
    } else {
        card.blocks = (u64)(reg_bits(card.csd, 48, 28) + 1) << 10;
    }
    if (card.blocks > 0xFFFFFFFFull)
        card.blocks = 0xFFFFFFFFull;    /* 32-bit block addressing */
    h->card_blocks = card.blocks;       /* SDHOST hazardous-sector quirk */
    h->byte_addr = !card.sdhc;

    u32 st;
    if ((r = cmd(7, card.rca << 16, SD_RSP_R1B, &st)) != 0)
        return r;
    h->ops->set_clock(h, 25000000);     /* default speed */

    if (read_reg(51, 0, true, scratch, 8) == 0)
        memcpy(card.scr, scratch, 8);
    else
        memset(card.scr, 0, sizeof(card.scr));
    u32 widths = card.scr[1] & 0xF, spec = card.scr[0] & 0xF;
    if (widths & 0x4) {
        r = cmd(55, card.rca << 16, SD_RSP_R1, &st);
        if (r == 0)
            r = cmd(6, 2, SD_RSP_R1, &st);
        if (r == 0)
            h->ops->set_bus_width(h, 4);
        else
            CZ_LOGW(TAG, "4-bit bus switch failed (%d), staying 1-bit", r);
    }
    if (!card.sdhc)
        (void)cmd(16, 512, SD_RSP_R1, &st);

    if (spec >= 1) {
        /* CMD6 mode 0: query; function group 1 bit 1 = high speed */
        if (read_reg(6, 0x00FFFFF1, false, scratch, 64) == 0 && (scratch[13] & 0x02)) {
            if (read_reg(6, 0x80FFFFF1, false, scratch, 64) == 0 && (scratch[16] & 0x0F) == 1) {
                cz_delay_us(10);
                h->ops->set_high_speed(h, true);
                h->ops->set_clock(h, 50000000);
                card.hs = true;
            }
        }
    }
    if ((r = wait_ready(500)) != 0)
        return r;
    card.present = true;
    h->use_dma = card.dma_allowed && sd_dma_available();
    return 0;
}

/* ---------------------------------------------------------------- removal
 * The slot's detect switch is not connected (docs/HARDWARE.md), so a missing
 * card shows only in commands that get no answer.  A card that was out, even
 * for a moment, has lost its RCA and its state: CMD13 to the old RCA stays
 * unanswered although a card is there.  That counts as removed too, because
 * the card may have been written elsewhere meanwhile and everything cached
 * about its file system may be wrong.  A card that does answer, but whose
 * transfers fail, never left: it gets the usual retries.                    */
static bool card_answers(void)
{
    sd_host_t *h = &card.host;
    for (int i = 0; i < 4; i++) {
        if (i == 2) {
            h->ops->reset_lines(h);
            if (h->clock > 25000000)
                h->ops->set_clock(h, 25000000);
        }
        u32 st;
        if (cmd(13, card.rca << 16, SD_RSP_R1, &st) != -CZ_ETIMEDOUT) {
            card.seen_ms = cz_time_ms();
            return true;                    /* also a garbled answer is an answer */
        }
        cz_delay_us(50);
    }
    return false;
}

static void card_lost(void)
{
    if (!card.present && !card.host.ops)
        return;
    CZ_LOGW(TAG, "the SD card does not answer: removed");
    card.present = false;
    card.gen++;
    card.host.ops->shutdown(&card.host);
    card.host.ops = NULL;
    card.host.use_dma = false;
    sd_dma_restore();
    cache_clear();
    card.table_dirty = false;
    sd_blk_hide();
    if (card.lost_cb)
        card.lost_cb();
}

/* ---------------------------------------------------------------- transfers */
static int xfer_once(u64 lba, u32 count, void *buf, bool write)
{
    sd_host_t *h = &card.host;
    sd_cmd_t c = {
        .idx = write ? (count > 1 ? 25 : 24) : (count > 1 ? 18 : 17),
        .rsp = SD_RSP_R1,
        .data = write ? SD_DATA_WRITE : SD_DATA_READ,
        .stop = count > 1,
        .arg = card.sdhc ? (u32)lba : (u32)(lba * 512),
        .buf = buf, .blksz = 512, .blocks = count,
        .timeout_ms = write ? 1000 + (int)count * 4 : 500 + (int)count,
    };
    int r = h->ops->cmd(h, &c);
    if (r == 0 && (c.resp[0] & R1_DATA_ERRORS)) {
        CZ_LOGD(TAG, "CMD%u status %08x", c.idx, (unsigned)c.resp[0]);
        r = -CZ_EIO;
    }
    if (r) {
        h->ops->reset_lines(h);
        if (!card_answers())
            return -CZ_ENODEV;
        (void)cmd(12, 0, SD_RSP_R1B, NULL);
    }
    if (write || r) {
        int w = wait_ready(write ? 1000 : 250);
        if (r == 0)
            r = w;
    }
    return r;
}

static int sd_rw(u64 lba, u32 count, void *buf, bool write)
{
    sd_host_t *h = &card.host;
    if (!card.present)
        return -CZ_ENODEV;
    if (lba + count > card.blocks || lba + count < lba)
        return -CZ_EINVAL;
    h->ops->gate(h, true);
    u8 *p = buf;
    int r = 0;
    while (count) {
        u32 n = CZ_MIN(count, (u32)SD_MAX_BLOCKS);
        bool dma_saved = h->use_dma;
        for (int attempt = 0;; attempt++) {
            r = xfer_once(lba, n, p, write);
            if (r == 0)
                break;
            card.errors++;
            if (r == -CZ_ENODEV) {
                card_lost();
                return r;
            }
            if (attempt >= 3)
                break;
            card.retries++;
            CZ_LOGW(TAG, "%s lba %llu x%u failed (%d), retry %d", write ? "write" : "read",
                    (unsigned long long)lba, (unsigned)n, r, attempt + 1);
            if (attempt == 1) {
                h->use_dma = false;                     /* try PIO */
                if (h->clock > 25000000)
                    h->ops->set_clock(h, 25000000);     /* and a slower clock */
            } else if (attempt == 2) {
                card.reinits++;
                u32 cid[4];
                memcpy(cid, card.cid, sizeof(cid));
                if (card_identify() != 0 || memcmp(cid, card.cid, sizeof(cid)) != 0) {
                    card_lost();                        /* none, or another one */
                    return -CZ_ENODEV;
                }
            }
        }
        h->use_dma = dma_saved && card.dma_allowed && sd_dma_available();
        if (r)
            break;
        if (write) {
            card.wr_blocks += n;
            card.wr_reqs++;
        } else {
            card.rd_blocks += n;
            card.rd_reqs++;
        }
        lba += n;
        p += (size_t)n * 512;
        count -= n;
    }
    h->ops->gate(h, false);
    if (r == 0)
        card.seen_ms = cz_time_ms();
    return r;
}

/* Before old data from the cache is handed out as the card's: is it still there? */
static bool still_there(u32 max_age_ms)
{
    if (!card.present || cz_time_ms() - card.seen_ms < max_age_ms)
        return card.present;
    card.host.ops->gate(&card.host, true);
    if (card_answers()) {
        card.host.ops->gate(&card.host, false);
        return true;
    }
    card_lost();
    return false;
}

/* ---------------------------------------------------------------- block device */
#ifdef CZ_SELFTEST_SDREAD
#include <cz/vfs.h>
#define SAMPLE_SECTORS 2048u
#define SAMPLE_BYTES (SAMPLE_SECTORS * 512u)
/* Trace direct FatFs reads into a private buffer. Protected by card.lock. */
static struct {
    u8 *buf;
    u64 *lbas;
} sample;
#endif

static int bdev_read(cz_blockdev_t *d, u64 lba, u32 count, void *buf)
{
    (void)d;
    if (!count)
        return 0;
    cz_mutex_lock(&card.lock);
    int r = 0;
#ifdef CZ_SELFTEST_SDREAD
    uintptr_t offset = (uintptr_t)buf - (uintptr_t)sample.buf;
    if (sample.buf && offset < SAMPLE_BYTES && !(offset % 512) &&
        count <= SAMPLE_SECTORS - offset/512) {
        for (u32 i = 0; i < count; i++) sample.lbas[offset/512+i] = lba+i;
    }
#endif
    if (!still_there(CZ_SD_TRUST_MS)) {
        r = -CZ_ENODEV;
    } else if (count == 1 && cache_get(lba, buf)) {
        card.hits++;
    } else {
        if (count == 1)
            card.misses++;
        r = sd_rw(lba, count, buf, false);
        if (r == 0 && count == 1)
            cache_put(lba, buf);
    }
    cz_mutex_unlock(&card.lock);
    return r;
}

static int bdev_write(cz_blockdev_t *d, u64 lba, u32 count, const void *buf)
{
    (void)d;
    if (!count)
        return 0;
    cz_mutex_lock(&card.lock);
    int r = sd_rw(lba, count, (void *)buf, true);
    cache_update(lba, count, buf, r != 0);
    if (!sd_blk_inside(lba, count))
        card.table_dirty = true;
    cz_mutex_unlock(&card.lock);
    return r;
}

/* Writes are synchronous (we wait for the card to leave the programming
 * state) and the card's own cache (SD 6.0) is never enabled. */
static int bdev_sync(cz_blockdev_t *d) { (void)d; return card.present ? 0 : -CZ_ENODEV; }

/* ---------------------------------------------------------------- bring-up */
static int default_ctrl(void)
{
#ifdef CZ_SD_SDHCI
    return CZ_SD_CTRL_SDHCI;
#else
    return CZ_SD_CTRL_SDHOST;
#endif
}

static int sd_bringup(int ctrl)
{
    card.host.ops = ctrl == CZ_SD_CTRL_SDHCI ? &cz_sdhci_ops : &cz_sdhost_ops;
    card.host.id = ctrl;
    cache_clear();
    int r = card_identify();
    if (r) {
        card.host.ops->shutdown(&card.host);
        card.present = false;
        return r;
    }
    card.bdev.num_blocks = card.blocks;
    card.gen++;
    card.insertion++;
    card.table_dirty = false;
    card.host.ops->gate(&card.host, false);
    char pnm[6];
    for (int i = 0; i < 5; i++) {
        char ch = (char)reg_bits(card.cid, 96 - 8 * i, 8);
        pnm[i] = (ch >= 32 && ch < 127) ? ch : '?';
    }
    pnm[5] = 0;
    u64 mib = card.blocks >> 11;
    CZ_LOGI(TAG, "%s card '%s' %llu MiB via %s: %d-bit %u kHz%s%s", card.sdhc ? "SDHC/XC" : "SDSC",
            pnm, (unsigned long long)mib, card.host.ops->name, card.host.width,
            (unsigned)(card.host.clock / 1000), card.hs ? " high-speed" : "",
            card.host.use_dma ? " DMA" : " PIO");
    return 0;
}

static int sd_driver_init(void)
{
    cz_mutex_init(&card.lock);
    card.dma_allowed = true;
    cdata = cz_malloc(CACHE_N * 512);
    card.bdev = (cz_blockdev_t){ .name = "sd0", .block_size = 512, .read = bdev_read,
                                 .write = bdev_write, .sync = bdev_sync, .priv = &card };
    int ctrl = default_ctrl();
    int r = sd_bringup(ctrl);
    if (r && cz_platform() != CZ_PLATFORM_HW) {
        int other = ctrl == CZ_SD_CTRL_SDHOST ? CZ_SD_CTRL_SDHCI : CZ_SD_CTRL_SDHOST;
        r = sd_bringup(other);
    }
    if (r) {
        card.host.ops = NULL;
        CZ_LOGW(TAG, "no SD card (%d)", r);
        return 0;
    }
    bool changed;
    sd_blk_publish(&card.bdev, &changed);
    return 0;
}
CZ_INIT(sd_driver_init, CZ_INIT_DRIVER);
#ifdef CZ_HOST_TEST
void cz__sd_host_init(void) { sd_driver_init(); }
#endif

/* ---------------------------------------------------------------- public API */
int cz_sd_reinit(int ctrl)
{
    if (ctrl == CZ_SD_CTRL_NONE)
        ctrl = default_ctrl();
    if (ctrl != CZ_SD_CTRL_SDHOST && ctrl != CZ_SD_CTRL_SDHCI)
        return -CZ_EINVAL;
    /* On the board the Arasan controller belongs to the WiFi SDIO driver. */
    if (ctrl == CZ_SD_CTRL_SDHCI && ctrl != default_ctrl() && cz_platform() == CZ_PLATFORM_HW)
        return -CZ_EBUSY;
    cz_mutex_lock(&card.lock);
    if (card.host.ops)
        card.host.ops->shutdown(&card.host);
    if (card.present)
        card.gen++;
    card.present = false;
    sd_blk_hide();
    int r = sd_bringup(ctrl);
    bool changed;
    if (r)
        card.host.ops = NULL;
    else
        sd_blk_publish(&card.bdev, &changed);
    cz_mutex_unlock(&card.lock);
    return r;
}

u32 cz_sd_media_gen(void) { return card.gen; }
void cz_sd_on_removed(void (*fn)(void)) { card.lost_cb = fn; }

int cz_sd_check(u32 max_age_ms)
{
    cz_mutex_lock(&card.lock);
    int r = still_there(max_age_ms) ? 0 : -CZ_ENODEV;
    cz_mutex_unlock(&card.lock);
    return r;
}

void cz_sd_set_dma(bool enable)
{
    cz_mutex_lock(&card.lock);
    card.dma_allowed = enable;
    card.host.use_dma = enable && card.present && sd_dma_available();
    cz_mutex_unlock(&card.lock);
}

void cz_sd_cache_flush(void)
{
    cz_mutex_lock(&card.lock);
    cache_clear();
    if (card.present && card.table_dirty) {
        /* the PC may have partitioned the card anew */
        bool changed;
        card.table_dirty = false;
        sd_blk_publish(&card.bdev, &changed);
        if (changed)
            card.gen++;
    }
    cz_mutex_unlock(&card.lock);
}

int cz_sd_info(cz_sd_info_t *o)
{
    memset(o, 0, sizeof(*o));
    o->present = card.present;
    if (!card.present)
        return -CZ_ENODEV;
    o->controller = card.host.id;
    o->ctrl_name = card.host.ops ? card.host.ops->name : "none";
    o->sdhc = card.sdhc;
    o->high_speed = card.hs;
    o->dma = card.host.use_dma;
    o->bus_width = card.host.width;
    o->clock_hz = card.host.clock;
    o->blocks = card.blocks;
    o->rca = card.rca;
    o->ocr = card.ocr;
    memcpy(o->cid, card.cid, sizeof(o->cid));
    memcpy(o->csd, card.csd, sizeof(o->csd));
    o->manufacturer = (u8)reg_bits(card.cid, 120, 8);
    o->oem[0] = (char)reg_bits(card.cid, 112, 8);
    o->oem[1] = (char)reg_bits(card.cid, 104, 8);
    for (int i = 0; i < 5; i++)
        o->product[i] = (char)reg_bits(card.cid, 96 - 8 * i, 8);
    o->revision = (u8)reg_bits(card.cid, 56, 8);
    o->serial = reg_bits(card.cid, 24, 32);
    o->year = (u16)(2000 + reg_bits(card.cid, 12, 8));
    o->month = (u8)reg_bits(card.cid, 8, 4);
    o->read_blocks = card.rd_blocks;
    o->write_blocks = card.wr_blocks;
    o->read_reqs = card.rd_reqs;
    o->write_reqs = card.wr_reqs;
    o->errors = card.errors;
    o->retries = card.retries;
    o->reinits = card.reinits;
    o->cache_hits = card.hits;
    o->cache_misses = card.misses;
    o->insertion = card.insertion;
    return 0;
}

static void sdinfo_waits(cz_tty_t *t)
{
    cz_tty_printf(t, "waits:      %-6s %8s %7s %8s %9s %9s %8s\n", "site", "waits", "slept", "sleeps",
                  "irq-waits", "irq-wakes", "max(us)");
    for (int s = 0; s < SDW_NSITES; s++) {
        const sd_wstat_t *w = &sd_wstats[s];
        cz_tty_printf(t, "            %-6s %8u %7u %8u %9u %9u %8u\n", sd_wsite_names[s], (unsigned)w->waits,
                      (unsigned)w->slept, (unsigned)w->sleeps, (unsigned)w->irq_waits,
                      (unsigned)w->irq_wakes, (unsigned)w->max_us);
    }
    sd_irq_info_t q = {0};
    sd_host_irq_info(&q);
    if (q.irq)
        cz_tty_printf(t, "interrupt:  IRQ %d %s, used for %s, %u interrupts, %u storms\n", q.irq,
                      !q.registered ? "not registered" : q.enabled ? "enabled" : "off (storm)",
                      !q.use ? "nothing (polling)" : q.block ? "busy + block end" : "busy only",
                      (unsigned)q.count, (unsigned)q.storms);
}

static int cmd_sdinfo(cz_tty_t *t, int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "-r")) {
        memset(sd_wstats, 0, sizeof(sd_wstats));
        cz_tty_printf(t, "wait statistics reset\n");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "irq")) {
        sd_host_irq_use(!strcmp(argv[2], "on") ? 2 : !strcmp(argv[2], "busy") ? 1 : 0);
        sdinfo_waits(t);
        return 0;
    }
    cz_sd_info_t i;
    if (cz_sd_info(&i) != 0) {
        cz_tty_printf(t, "no SD card\n");
        return 1;
    }
    u64 mib = i.blocks >> 11;
    cz_tty_printf(t, "card:       %s, %llu MiB (%llu blocks)\n", i.sdhc ? "SDHC/SDXC" : "SDSC",
                  (unsigned long long)mib, (unsigned long long)i.blocks);
    cz_tty_printf(t, "cid:        mid %02x oem '%.2s' name '%.5s' rev %u.%u sn %08x date %u-%02u\n",
                  i.manufacturer, i.oem, i.product, i.revision >> 4, i.revision & 15,
                  (unsigned)i.serial, i.year, i.month);
    cz_tty_printf(t, "controller: %s, %d-bit, %u kHz%s, %s\n", i.ctrl_name, i.bus_width,
                  (unsigned)(i.clock_hz / 1000), i.high_speed ? " high-speed" : "",
                  i.dma ? "DMA" : "PIO");
    cz_tty_printf(t, "reads:      %u requests, %llu KiB\n", (unsigned)i.read_reqs,
                  (unsigned long long)(i.read_blocks / 2));
    cz_tty_printf(t, "writes:     %u requests, %llu KiB\n", (unsigned)i.write_reqs,
                  (unsigned long long)(i.write_blocks / 2));
    cz_tty_printf(t, "cache:      %u hits, %u misses\n", (unsigned)i.cache_hits,
                  (unsigned)i.cache_misses);
    cz_tty_printf(t, "errors:     %u (retries %u, re-inits %u)\n", (unsigned)i.errors,
                  (unsigned)i.retries, (unsigned)i.reinits);
    sdinfo_waits(t);
    return 0;
}
CZ_SHELL_CMD(sdinfo, "sdinfo [-r | irq on|busy|off] - SD card / controller information, wait statistics", cmd_sdinfo);

#ifdef CZ_SELFTEST_SDREAD
static int sdread_pass(cz_tty_t *t, cz_file_t *file, u8 *buf, const u64 *map, u32 limit)
{
    cz_sd_info_t a, b;
    if (cz_sd_info(&a)) return 1;
    u64 elapsed = 0, longest = 0;
    u32 calls = 0;
    for (u32 i = 0; i < SAMPLE_SECTORS;) {
        u32 n = CZ_MIN(limit, SAMPLE_SECTORS-i);
        if (!file) {
            u32 run = 1;
            while (run < n && map[i+run] == map[i]+run) run++;
            n = run;
        }
        u8 *dst = buf + 512*i;
        u64 start = cz_time_us();
        if (file) {
            if (cz_read(file, dst, 512*n) != (ssize_t)(512*n)) return 1;
        } else if (bdev_read(&card.bdev, map[i], n, dst)) return 1;
        u64 dt = cz_time_us() - start;
        elapsed += dt;
        if (dt > longest) longest = dt;
        calls++;
        i += n;
        if (!(i % 32) || dt >= 2000) cz_yield();
    }
    if (cz_sd_info(&b)) return 1;
    cz_tty_printf(t, "sdread %s chunk=%u calls=%u us=%lu max=%lu req=%u blocks=%lu hits=%u errors=%u\n",
                  file ? "fat" : "raw", limit*512, calls, elapsed, longest,
                  b.read_reqs-a.read_reqs, b.read_blocks-a.read_blocks,
                  b.cache_hits-a.cache_hits, b.errors-a.errors);
    return b.errors != a.errors;
}

static int cmd_sdread(cz_tty_t *t, int argc, char **argv)
{
    (void)argv;
    if (argc != 1) return 1;
    const char *path = cz_platform() == CZ_PLATFORM_HW ? "/sd/go-time.bin" : "/sd/probe.bin";
    cz_fsinfo_t fs;
    if (cz_fsinfo(path, &fs)) return 1;
    cz_tty_printf(t, "sdread bytes=%u cluster=%u\n", SAMPLE_BYTES, fs.block_size);
    int rc = 1;
    u8 *ref = cz_memalign(64, SAMPLE_BYTES);
    u8 *buf = cz_memalign(64, SAMPLE_BYTES);
    u64 *map = cz_malloc(SAMPLE_SECTORS*sizeof(*map));
    if (!ref || !buf || !map) goto done;
    memset(map, 0xff, SAMPLE_SECTORS*sizeof(*map));
    cz_file_t *f;
    if (cz_open(path, CZ_O_RDONLY, &f)) goto done;
    cz_mutex_lock(&card.lock);
    if (sample.buf) {
        cz_mutex_unlock(&card.lock);
        cz_close(f);
        goto done;
    }
    sample.buf = ref;
    sample.lbas = map;
    cz_mutex_unlock(&card.lock);
    int err = sdread_pass(t, f, ref, NULL, 64);
    cz_mutex_lock(&card.lock);
    sample.buf = NULL;
    sample.lbas = NULL;
    cz_mutex_unlock(&card.lock);
    if (cz_close(f) || err) goto done;
    u32 runs = 1;
    for (u32 i = 0; i < SAMPLE_SECTORS; i++) {
        if (map[i] >= card.bdev.num_blocks) goto done;
        if (i && map[i] != map[i-1]+1) runs++;
    }
    cz_tty_printf(t, "sdread runs=%u\n", runs);
    static const u32 sizes[] = {1, 8, 32, 64, 128, 256};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(sizes[0]); i++) {
        memset(buf, 0, SAMPLE_BYTES);
        if (sdread_pass(t, NULL, buf, map, sizes[i]) || memcmp(ref, buf, SAMPLE_BYTES)) goto done;
    }
    rc = 0;
done:
    cz_free(map);
    cz_free(buf);
    cz_free(ref);
    cz_tty_puts(t, rc ? "sdread failed\n" : "sdread matched\n");
    return rc;
}
CZ_SHELL_CMD(sdread, "sdread - compare 1 MiB of FAT and raw SD reads", cmd_sdread);
#endif
