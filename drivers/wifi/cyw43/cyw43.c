/* CYW43436 WiFi driver (Raspberry Pi CM0 / Zero 2 W wireless) for real
 * hardware (CZ_PLATFORM_HW).  FullMAC: the chip runs Broadcom/Infineon
 * firmware, we talk SDPCM/BCDC over SDIO and use the firmware's internal
 * WPA2 supplicant.
 *
 * Bring-up (power on):
 *   WL_REG_ON (SoC GPIO41 on CM0/Zero 2 W) -> SDIO enumeration (CMD5/3/7,
 *   4-bit, 25 MHz) -> F1 backplane (ALP clock, chip id, EROM core scan) ->
 *   halt ARM, reset D11/SOCRAM -> download firmware + NVRAM to SOCRAM ->
 *   release ARM -> HT clock -> enable F2 -> CLM blob -> iovars -> WLC_UP.
 * Sleep clock: the CM0 has NO external 32.768 kHz LPO (GPIO43 is
 *   EMMC_REENABLE_N in bcm2710-rpi-cm0.dts, not WIFI_CLK as on the Zero 2 W),
 *   so the ".nolpo.txt" NVRAM (boardflags3 internal-LPO bit) is loaded first,
 *   as Raspberry Pi OS does for "raspberrypi,0-compute-module".  Nothing here
 *   touches GPIO43 / GPCLK2.
 * Runtime: one "wifi-io" thread services the chip (card interrupt -> read
 *   frames -> dispatch control responses / events / Ethernet frames, send
 *   queued TX frames within the SDPCM credit window).
 * Power: PM2 (WLC_SET_PM 2) when associated, mpc=1 when not, WL_REG_ON low
 *   + SDIO clocks off + pins pulled down when disabled.
 *
 * Verbose logging: setting wifi.debug=1 (events), 2 (+ioctls, SDIO), 3 (+frames)
 * or `wifi debug <n>`.  Original code; protocol knowledge from the public
 * brcmfmac / Plan 9 ether4330 sources (see docs/modules/wifi.md). */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <cz/vfs.h>
#include <cz/net.h>
#include <cz/services.h>
#include <cz/wireless.h>
#include <cz/wifi_manager.h>
#include <string.h>
#include <stdio.h>
#include <cz/power_pm.h>
#include "cyw43_proto.h"
#include "cyw43_sdio.h"

extern __typeof__(cz_pm_add_shutdown_hook) cz_pm_add_shutdown_hook __attribute__((weak));

#define TAG "cyw43"

/* Cross-module calls are weak so a partial build degrades to an error
 * instead of jumping to address 0. */
extern int  cz_open(const char *path, int flags, cz_file_t **out) CZ_WEAK;
extern ssize_t cz_read(cz_file_t *f, void *buf, size_t n) CZ_WEAK;
extern int  cz_close(cz_file_t *f) CZ_WEAK;
extern int  cz_read_file(const char *path, char **data, size_t *len) CZ_WEAK;
extern int  cz_netdev_register(cz_netdev_t *dev) CZ_WEAK;
extern void cz_netdev_rx(cz_netdev_t *dev, const void *frame, size_t len) CZ_WEAK;
extern void cz_netdev_link(cz_netdev_t *dev, bool up) CZ_WEAK;
extern void cz_wifi_notify_link(bool up) CZ_WEAK;
extern void cz_wifi_notify_fault(const char *why) CZ_WEAK;
extern void cz_gpio_fsel(unsigned pin, unsigned fn) CZ_WEAK;
extern void cz_gpio_write(unsigned pin, bool v) CZ_WEAK;
extern int  cz_mbox_set_gpio_state(u32 gpio, u32 state) CZ_WEAK;

/* ---- SDIO CCCR / F1 registers ------------------------------------------- */
#define CCCR_IOEN       0x02
#define CCCR_IORDY      0x03
#define CCCR_INTEN      0x04
#define CCCR_INTPEND    0x05
#define CCCR_IOABORT    0x06
#define CCCR_BUSIF      0x07
#define CCCR_SPEED      0x13
#define FBR_BLKSIZE(fn) ((fn) * 0x100 + 0x10)

#define F1_SBADDR       0x1000A   /* low/mid/high: backplane window bits 15..31 */
#define F1_FRAMECTRL    0x1000D
#define   SFC_RF_TERM     0x01
#define   SFC_WF_TERM     0x02
#define F1_CHIPCLKCSR   0x1000E
#define   CLK_FORCE_ALP   0x01
#define   CLK_FORCE_HT    0x02
#define   CLK_ALP_REQ     0x08
#define   CLK_HT_REQ      0x10
#define   CLK_HW_REQ_OFF  0x20
#define   CLK_ALP_AVAIL   0x40
#define   CLK_HT_AVAIL    0x80
#define F1_PULLUP       0x1000F
#define F1_WATERMARK    0x10008
#define F1_RFRAMEBC_LO  0x1001B
#define F1_RFRAMEBC_HI  0x1001C
#define F1_SLEEPCSR     0x1001F   /* bit 0 KSO (keep SDIO on), bit 1 device on */
#define   SLEEPCSR_KSO    0x01

#define SB_WINDOW       0x8000
#define SB_ACCESS_32    0x8000

/* core wrapper (agent) registers */
#define AI_IOCTRL       0x408
#define AI_RESETCTRL    0x800
#define SICF_CLOCK_EN   0x01
#define SICF_FGC        0x02

/* SOCRAM core registers */
#define SOCRAM_COREINFO 0x00
#define SOCRAM_BANKIDX  0x10
#define SOCRAM_BANKINFO 0x40
#define SOCRAM_BANKPDA  0x44

/* SDIO device core registers */
#define SD_INTSTATUS    0x20
#define SD_HOSTINTMASK  0x24
#define SD_TOSBMBOX     0x40
#define SD_TOSBMBOXDATA 0x48
#define SD_TOHOSTMBOXDATA 0x4C
#define I_HMB_FC_STATE  0x10
#define I_HMB_FC_CHANGE 0x20
#define I_HMB_FRAME_IND 0x40
#define I_HMB_HOST_INT  0x80
#define HMB_DATA_NAKHANDLED 0x01
#define HMB_DATA_FC      0x04     /* per-priority flow control in bits 31..24 */
#define HMB_DATA_FWREADY 0x08
#define HMB_DATA_FWHALT  0x10
#define SMB_INT_ACK     0x02
#define SDPCM_PROT_VERSION 4

/* firmware ioctls */
#define WLC_GET_VERSION     1
#define WLC_UP              2
#define WLC_DOWN            3
#define WLC_SET_INFRA       20
#define WLC_SET_AUTH        22
#define WLC_GET_BSSID       23
#define WLC_SET_SSID        26
#define WLC_GET_CHANNEL     29
#define WLC_SET_PASSIVE_SCAN 49
#define WLC_DISASSOC        52
#define WLC_SET_PM          86
#define WLC_GET_PKTCNTS     137
#define WLC_GET_RSSI        127
#define WLC_SET_WSEC        134
#define WLC_SET_WPA_AUTH    165
#define WLC_GET_VAR         262
#define WLC_SET_VAR         263
#define WLC_SET_WSEC_PMK    268

/* Something to send and no SDPCM credit for this long: the chip has stopped
 * (seen on HW with A-MPDU on send, see fw_init; credit never came back, not
 * for a mailbox interrupt nor a write-frame terminate); restart it.  Ordinary
 * waits for credit last milliseconds; the firmware gives up on a lost AP in
 * ~8 s and says so with an event, which carries new credit. */
#define STALL_MS    10000
#define IOCTL_TIMEOUTS_MAX 3        /* this many ioctls in a row unanswered: stopped too */
#define TXQ_SLOTS   8
#define MCAST_MAX   16
#define TXQ_WAIT_MS 50              /* nd_tx with the queue full: wait this long */
#define FRAME_BUF   (CYW_MAX_FRAME + 64)
#define SCAN_MAX    32

typedef struct {
    u16 len;
    u8  buf[CYW_SDPCM_HDR_LEN + CYW_SDPCM_DATA_PAD + CYW_BDC_HDR_LEN + 1536 + 8];
} txslot_t;

static struct {
    bool up;                 /* firmware running */
    int  state;              /* CZ_WIFI_* */
    int  debug, poll_ms;
    bool powersave;
    /* chip */
    cyw_cores_t cores;
    u32  chipid, chiprev, ramsize;
    char fwname[40], nvname[40], fwver[80];
    char fw_path[128], nv_path[128], clm_path[128];   /* clm_path "" = built-in CLM */
    bool fw_started, diag_done;
    bool no_idsup;            /* firmware without the in-chip WPA supplicant ("idsup") */
    u32  mfp;                 /* "mfp" last set (0 = firmware default: none) */
    u32  late, nudges;        /* ioctl answers late / firmware nudged for them */
    u8   mac[6];
    /* bus */
    cz_mutex_t bus;
    u32  sbwindow;
    /* SDPCM */
    u8   tx_seq, tx_max, fcmask, rx_seq;
    cz_waitq_t credit_wq;
    cz_waitq_t txq_wq;              /* the IO thread took frames off the TX queue */
    /* ioctl */
    cz_mutex_t ioctl_lock;
    cz_waitq_t ioctl_wq;
    u16  reqid, wait_id;
    volatile bool resp_ready;
    void *resp_buf;
    size_t resp_cap, resp_len;
    i32  resp_status;
    u16  resp_flags;
    u8   *ctl_frame;
    /* rx */
    u8   *rx_frame;
    /* tx queue (filled by the network stack, drained by the I/O thread) */
    txslot_t *txq;
    u32  txq_head, txq_tail;
    /* I/O thread */
    cz_thread_t *io;
    volatile bool io_stop, busy_op;
    /* join / scan */
    cyw_join_t join;
    volatile bool joining;
    cz_waitq_t join_wq;
    volatile bool scanning, scan_done;
    u32  scan_status;
    cz_wifi_ap_t scan_list[SCAN_MAX];
    int  scan_n;
    cz_wifi_ap_t last_scan[SCAN_MAX];
    int  last_scan_n;
    cz_waitq_t scan_wq;
    /* link */
    char ssid[33];
    u8   bssid[6];
    int  channel, rssi;
    u64  rssi_ms;
    bool user_disconnect;
    /* netdev */
    cz_netdev_t nd;
    bool nd_registered, link;
    u8 mcast[4 + 6 * MCAST_MAX];    /* the "mcast_list" iovar: count, addresses */
    /* statistics */
    u32  rx_frames, rx_data, rx_events, rx_errors, tx_frames, tx_drops, tx_waits, ioctls, ioctl_errs, irqs,
         polls;
    u32  empty_wakes;         /* card interrupts with nothing to do (status 0, no frame) */
    /* flow control seen: per-priority bits in frame headers and in the
     * mailbox, the bus-level FC_CHANGE interrupt */
    u32  fc_xoff, fc_xon, fc_mbox, fc_bus;
    u8   mbox_fc;
    u32  bad_hdrs, bad_hdr;   /* frames with a bad SDPCM header, the last one's first word */
    /* stall watch */
    u64  rx_last_ms, tx_last_ms;
    u64  blocked_since;       /* ms: something to send and no credit since then, 0 = not blocked */
    volatile bool ctl_waiting;   /* an ioctl waits for credit */
    volatile bool fw_halted;     /* the mailbox said the firmware halted */
    volatile bool wedged;        /* stopped: no more bus traffic until restarted */
    u32  ioctl_timeouts;      /* in a row */
    u32  stalls;
    char stall_why[40];
    /* frames handed to the firmware, for `wifi counters` (compare with its
     * txframe/txbyte; pure TCP ACKs = TCP over IPv4 without payload) */
    u32  tx_eth_frames, tx_eth_bytes, tx_acks, tx_ack_bytes;
} W;

#define DBG(lvl, ...) do { if (W.debug >= (lvl)) CZ_LOGI(TAG, __VA_ARGS__); } while (0)

/* ======================= backplane access (bus lock held) ================= */
static int f1_r8(u32 addr, u8 *v) { return sdio_read8(SDIO_FN1, addr, v); }
static int f1_w8(u32 addr, u8 v) { return sdio_write8(SDIO_FN1, addr, v); }

static int set_window(u32 addr)
{
    u32 base = addr & ~(u32)(SB_WINDOW - 1);
    if (base == W.sbwindow)
        return 0;
    int r = f1_w8(F1_SBADDR, (u8)(base >> 8));
    if (!r) r = f1_w8(F1_SBADDR + 1, (u8)(base >> 16));
    if (!r) r = f1_w8(F1_SBADDR + 2, (u8)(base >> 24));
    W.sbwindow = r ? 0xFFFFFFFFu : base;
    return r;
}

static int bp_read32(u32 addr, u32 *v)
{
    u8 b[4] CZ_ALIGNED(4);
    int r = set_window(addr);
    if (!r)
        r = sdio_rw_ext(false, SDIO_FN1, (addr & (SB_WINDOW - 1)) | SB_ACCESS_32, true, b, 4, 64);
    *v = r ? 0xFFFFFFFFu : cyw_get32(b);
    return r;
}

static int bp_write32(u32 addr, u32 v)
{
    u8 b[4] CZ_ALIGNED(4);
    cyw_put32(b, v);
    int r = set_window(addr);
    if (!r)
        r = sdio_rw_ext(true, SDIO_FN1, (addr & (SB_WINDOW - 1)) | SB_ACCESS_32, true, b, 4, 64);
    return r;
}

/* Bulk backplane memory access; len must be a multiple of 4. */
static int bp_mem(bool write, u32 addr, u8 *buf, size_t len)
{
    while (len) {
        size_t n = SB_WINDOW - (addr & (SB_WINDOW - 1));
        if (n > len)
            n = len;
        int r = set_window(addr);
        if (!r)
            r = sdio_rw_ext(write, SDIO_FN1, (addr & (SB_WINDOW - 1)) | SB_ACCESS_32, true, buf, n, 64);
        if (r) {
            CZ_LOGE(TAG, "backplane %s %08x+%u failed: %d", write ? "write" : "read", addr, (unsigned)n, r);
            return r;
        }
        addr += (u32)n;
        buf += n;
        len -= n;
    }
    return 0;
}

static bool core_is_up(u32 wrap)
{
    u32 io = 0, rst = 0;
    bp_read32(wrap + AI_IOCTRL, &io);
    bp_read32(wrap + AI_RESETCTRL, &rst);
    return (io & (SICF_FGC | SICF_CLOCK_EN)) == SICF_CLOCK_EN && !(rst & 1);
}

static void core_disable(u32 wrap, u32 prereset, u32 reset)
{
    u32 v = 0;
    bp_read32(wrap + AI_RESETCTRL, &v);
    if (!(v & 1)) {
        bp_write32(wrap + AI_IOCTRL, prereset | SICF_FGC | SICF_CLOCK_EN);
        bp_read32(wrap + AI_IOCTRL, &v);
        bp_write32(wrap + AI_RESETCTRL, 1);
        cz_delay_us(20);
        for (int i = 0; i < 300; i++) {
            bp_read32(wrap + AI_RESETCTRL, &v);
            if (v & 1)
                break;
            cz_delay_us(10);
        }
    }
    bp_write32(wrap + AI_IOCTRL, reset | SICF_FGC | SICF_CLOCK_EN);
    bp_read32(wrap + AI_IOCTRL, &v);
}

static void core_reset(u32 wrap, u32 prereset, u32 reset, u32 postreset)
{
    u32 v = 0;
    core_disable(wrap, prereset, reset);
    for (int i = 0; i < 50; i++) {
        bp_write32(wrap + AI_RESETCTRL, 0);
        cz_delay_us(40);
        bp_read32(wrap + AI_RESETCTRL, &v);
        if (!(v & 1))
            break;
    }
    bp_write32(wrap + AI_IOCTRL, postreset | SICF_CLOCK_EN);
    bp_read32(wrap + AI_IOCTRL, &v);
    DBG(2, "core %08x reset: ioctrl %08x up %d", wrap, v, core_is_up(wrap));
}

/* ======================= power pin ====================================== */
static void wl_reg_on(bool on)
{
    int gpio = cz_setting_get_int("wifi.wl_on_gpio", 41);   /* CM0/Zero 2 W: GPIO41 "WL_ON" */
    if (gpio >= 128) {
        if (cz_mbox_set_gpio_state)
            cz_mbox_set_gpio_state((u32)gpio, on ? 1 : 0);
    } else if (cz_gpio_fsel && cz_gpio_write) {
        cz_gpio_write((unsigned)gpio, on);
        cz_gpio_fsel((unsigned)gpio, CZ_GPIO_OUT);
        cz_gpio_write((unsigned)gpio, on);
    }
    DBG(1, "WL_REG_ON (gpio %d) = %d", gpio, on);
}

/* ======================= SDIO card bring-up ============================= */
static int card_init(void)
{
    u32 ocr = 0, resp = 0;
    int r;
    sdio_cmd(0, 0, NULL);                      /* GO_IDLE (harmless for IO cards) */
    cz_sleep_ms(2);
    for (int i = 0; i < 10; i++) {
        if (sdio_cmd(5, 0, &ocr) == 0)
            break;
        cz_sleep_ms(10);
    }
    int tries = 0;
    for (;;) {
        r = sdio_cmd(5, 0x00300000, &resp);    /* 3.2-3.4 V window */
        if (!r && (resp & 0x80000000u))
            break;
        if (++tries > 100) {
            CZ_LOGE(TAG, "card not ready (CMD5 r=%d ocr=%08x) - is WL_REG_ON right?", r, resp);
            return -CZ_ENODEV;
        }
        cz_sleep_ms(10);
    }
    DBG(1, "CMD5 ocr %08x (%u functions)", resp, (resp >> 28) & 7);
    if ((r = sdio_cmd(3, 0, &resp)))
        return r;
    u32 rca = resp >> 16;
    if ((r = sdio_cmd(7, rca << 16, NULL)))
        return r;
    DBG(1, "card selected, rca %04x", rca);

    u8 v = 0;
    /* 4-bit bus (+ disconnect the DAT3 card-detect pull-up) */
    if ((r = sdio_read8(SDIO_FN0, CCCR_BUSIF, &v)))
        return r;
    if ((r = sdio_write8(SDIO_FN0, CCCR_BUSIF, (u8)((v & ~3) | 0x80 | 0x02))))
        return r;
    sdio_host_set_bus_width4(true);
    /* optional high speed (50 MHz) */
    u32 hz = (u32)cz_setting_get_int("wifi.sdio_mhz", 25) * 1000000u;
    if (hz > 25000000u) {
        if (!sdio_read8(SDIO_FN0, CCCR_SPEED, &v) && (v & 1) &&
            !sdio_write8(SDIO_FN0, CCCR_SPEED, (u8)(v | 2))) {
            sdio_host_set_highspeed(true);
        } else {
            hz = 25000000u;
        }
    }
    sdio_host_set_clock(hz);
    /* block sizes: F1 64, F2 512 */
    r = sdio_write8(SDIO_FN0, FBR_BLKSIZE(1), 64);
    if (!r) r = sdio_write8(SDIO_FN0, FBR_BLKSIZE(1) + 1, 0);
    if (!r) r = sdio_write8(SDIO_FN0, FBR_BLKSIZE(2), 512 & 0xFF);
    if (!r) r = sdio_write8(SDIO_FN0, FBR_BLKSIZE(2) + 1, 512 >> 8);
    if (r)
        return r;
    /* enable F1 (backplane) */
    if ((r = sdio_write8(SDIO_FN0, CCCR_IOEN, 1 << SDIO_FN1)))
        return r;
    for (int i = 0;; i++) {
        if (!sdio_read8(SDIO_FN0, CCCR_IORDY, &v) && (v & (1 << SDIO_FN1)))
            break;
        if (i > 100) {
            CZ_LOGE(TAG, "F1 not ready");
            return -CZ_EIO;
        }
        cz_sleep_ms(10);
    }
    sdio_write8(SDIO_FN0, CCCR_INTEN, 0);
    return 0;
}

static int alp_clock(void)
{
    u8 v = 0;
    f1_w8(F1_CHIPCLKCSR, CLK_HW_REQ_OFF | CLK_ALP_REQ);
    for (int i = 0;; i++) {
        if (!f1_r8(F1_CHIPCLKCSR, &v) && (v & CLK_ALP_AVAIL))
            break;
        if (i > 1000) {
            CZ_LOGE(TAG, "ALP clock not available (csr %02x)", v);
            return -CZ_EIO;
        }
        cz_delay_us(100);
    }
    f1_w8(F1_CHIPCLKCSR, CLK_HW_REQ_OFF | CLK_FORCE_ALP);
    cz_delay_us(65);                            /* as brcmf_sdio_buscoreprep */
    f1_w8(F1_PULLUP, 0);
    return 0;
}

/* Keep the SDIO core awake (KSO).  The bit exists from SDIO core rev 12 and
 * is what lets the dongle's save/restore sleep power the bus block down;
 * Linux brcmf_sdio_kso_init sets it before talking to the chip. */
static void kso_init(void)
{
    u8 v = 0;
    if (W.cores.sdio_rev < 12)
        return;
    if (!f1_r8(F1_SLEEPCSR, &v) && !(v & SLEEPCSR_KSO))
        f1_w8(F1_SLEEPCSR, (u8)(v | SLEEPCSR_KSO));
    DBG(2, "SDIO core rev %u, sleepcsr %02x", W.cores.sdio_rev, v);
}

static int chip_attach(void)
{
    u32 id = 0;
    int r = bp_read32(0x18000000, &id);
    if (r)
        return r;
    W.chipid = id & 0xFFFF;
    W.chiprev = (id >> 16) & 0xF;
    CZ_LOGI(TAG, "chip %u rev %u (package %u, %u cores)", W.chipid, W.chiprev, (id >> 20) & 0xF, (id >> 24) & 0xF);
    memset(&W.cores, 0, sizeof(W.cores));
    u32 erom = 0;
    bp_read32(0x180000FC, &erom);
    u8 *buf = cz_malloc(512);
    if (buf && erom && !bp_mem(false, erom, buf, 512)) {
        int n = cyw_erom_parse(buf, 512, &W.cores);
        DBG(1, "EROM @%08x: %d cores", erom, n);
    }
    cz_free(buf);
    if (!W.cores.chipcommon || !W.cores.arm_wrap || !W.cores.sdio || !W.cores.socram ||
        !W.cores.socram_wrap || !W.cores.d11_wrap) {
        CZ_LOGW(TAG, "EROM scan incomplete, using the 43430 core map");
        u8 srev = W.cores.socram_rev;
        cyw_cores_default_43430(&W.cores);
        W.cores.socram_rev = srev;
    }
    DBG(1, "cores: cc %08x arm %03x %08x/%08x sdio %08x ram %08x/%08x d11 %08x",
        W.cores.chipcommon, W.cores.arm_core, W.cores.arm, W.cores.arm_wrap, W.cores.sdio,
        W.cores.socram, W.cores.socram_wrap, W.cores.d11_wrap);
    if (W.cores.arm_core != CYW_CORE_ARM_CM3) {
        CZ_LOGE(TAG, "unsupported ARM core %03x", W.cores.arm_core);
        return -CZ_ENOSYS;
    }
    /* halt the ARM, reset D11 (PHY reset + clock) and SOCRAM */
    core_disable(W.cores.arm_wrap, 0, 0);
    core_reset(W.cores.d11_wrap, 0x08 | 0x04, 0x04, 0x04);
    core_reset(W.cores.socram_wrap, 0, 0, 0);
    /* RAM size from the SOCRAM bank registers */
    u32 info = 0, size = 0;
    bp_read32(W.cores.socram + SOCRAM_COREINFO, &info);
    /* bank count: coreinfo bits 7:4, plus bit 8 from SOCRAM rev 23 (Linux
     * brcmf_chip_socram_ramsize, SRCI_SRNB_MASK_EXT) */
    u32 banks = (info >> 4) & (W.cores.socram_rev >= 23 ? 0x1F : 0xF);
    for (u32 b = 0; b < banks; b++) {
        u32 bi = 0;
        bp_write32(W.cores.socram + SOCRAM_BANKIDX, b);
        bp_read32(W.cores.socram + SOCRAM_BANKINFO, &bi);
        size += ((bi & 0x7F) + 1) * 8192;
    }
    if (W.chipid == CYW_CHIP_43430 || W.chipid == CYW_CHIP_43439) {
        /* disable bank #3 remap (Linux brcmf_chip_cm3_set_passive does this
         * for 43430 and 43439) */
        bp_write32(W.cores.socram + SOCRAM_BANKIDX, 3);
        bp_write32(W.cores.socram + SOCRAM_BANKPDA, 0);
    }
    if (size < 128 * 1024 || size > 2 * 1024 * 1024) {
        CZ_LOGW(TAG, "odd RAM size %u (coreinfo %08x), assuming 512 KiB", size, info);
        size = 512 * 1024;
    }
    W.ramsize = size;
    CZ_LOGI(TAG, "SOCRAM %u KiB (%u banks)", size / 1024, banks);
    return 0;
}

/* ======================= firmware download ============================== */
static bool file_exists(const char *path)
{
    cz_file_t *f;
    if (!cz_open || cz_open(path, CZ_O_RDONLY, &f) < 0)
        return false;
    cz_close(f);
    return true;
}

/* Pick firmware + NVRAM (+ CLM) for the chip.  Settings:
 *   wifi.fw_name  base name: <base>.bin + <base>.txt (+ <base>.clm_blob) tried first
 *   wifi.nvram    NVRAM file name in wifi.fw_dir, overrides every candidate's NVRAM
 *                 (e.g. brcmfmac43436s-sdio.txt on a board WITH an external LPO) */
static int find_firmware(void)
{
    /* wifi.fw_dir when set; otherwise the image's layout (/sd/firmware/brcm)
     * and then /sd/firmware, where cards set up by hand keep the blobs (the
     * Bluetooth patch is looked up the same way) */
    const char *set_dir = cz_setting_get("wifi.fw_dir", "");
    const char *dirs[2] = { "/sd/firmware/brcm", "/sd/firmware" };
    int ndirs = 2;
    if (set_dir && *set_dir) {
        dirs[0] = set_dir;
        ndirs = 1;
    }
    const char *forced = cz_setting_get("wifi.fw_name", "");
    const char *nv_over = cz_setting_get("wifi.nvram", "");
    static char ffw[48], fnv[48], fclm[56];
    cyw_fwset_t cand[6];
    int n = 0;
    if (forced && *forced) {
        snprintf(ffw, sizeof(ffw), "%s.bin", forced);
        snprintf(fnv, sizeof(fnv), "%s.txt", forced);
        snprintf(fclm, sizeof(fclm), "%s.clm_blob", forced);
        cand[n++] = (cyw_fwset_t){ ffw, fnv, fclm, "wifi.fw_name" };
    }
    n += cyw_fw_candidates(W.chipid, W.chiprev, cand + n, (int)CZ_ARRAY_SIZE(cand) - n);
    if (!n) {
        CZ_LOGE(TAG, "chip %u rev %u: no known firmware (set wifi.fw_name)", W.chipid, W.chiprev);
        return -CZ_ENOENT;
    }
    for (int d = 0; d < ndirs; d++)
    for (int i = 0; i < n; i++) {
        const char *dir = dirs[d];
        const char *nv = (nv_over && *nv_over) ? nv_over : cand[i].nvram;
        snprintf(W.fw_path, sizeof(W.fw_path), "%s/%s", dir, cand[i].fw);
        if (!file_exists(W.fw_path)) {
            DBG(1, "no %s", W.fw_path);
            continue;
        }
        snprintf(W.nv_path, sizeof(W.nv_path), "%s/%s", dir, nv);
        if (!file_exists(W.nv_path)) {
            CZ_LOGW(TAG, "%s present but no NVRAM %s, skipped", cand[i].fw, nv);
            continue;
        }
        W.clm_path[0] = 0;
        if (cand[i].clm)
            snprintf(W.clm_path, sizeof(W.clm_path), "%s/%s", dir, cand[i].clm);
        strncpy(W.fwname, cand[i].fw, sizeof(W.fwname) - 1);
        strncpy(W.nvname, nv, sizeof(W.nvname) - 1);
        CZ_LOGI(TAG, "chip %u rev %u: %s + %s (%s)", W.chipid, W.chiprev, cand[i].fw, nv, cand[i].what);
        return 0;
    }
    CZ_LOGE(TAG, "no firmware for chip %u rev %u in %s%s (want %s + %s)", W.chipid, W.chiprev,
            dirs[0], ndirs > 1 ? " or /sd/firmware" : "", cand[0].fw, cand[0].nvram);
    return -CZ_ENOENT;
}

/* Read exactly n bytes unless EOF (FAT reads may return short counts). */
static ssize_t read_full(cz_file_t *f, u8 *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = cz_read(f, buf + got, n - got);
        if (r < 0)
            return r;
        if (r == 0)
            break;
        got += (size_t)r;
    }
    return (ssize_t)got;
}

static int download_fw(const char *path)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r < 0) {
        CZ_LOGE(TAG, "open %s: %d", path, r);
        return r;
    }
    const size_t chunk = 4096;
    u8 *buf = cz_malloc(chunk), *cmp = W.debug >= 2 ? cz_malloc(chunk) : NULL;
    u32 off = 0;
    u64 t0 = cz_time_ms();
    r = buf ? 0 : -CZ_ENOMEM;
    while (!r) {
        ssize_t n = read_full(f, buf, chunk);
        if (n < 0) { r = (int)n; break; }
        if (n == 0) break;
        while (n & 3)
            buf[n++] = 0;
        r = bp_mem(true, off, buf, (size_t)n);
        if (!r && cmp) {
            r = bp_mem(false, off, cmp, (size_t)n);
            if (!r && memcmp(buf, cmp, (size_t)n)) {
                CZ_LOGE(TAG, "firmware verify mismatch at %u", off);
                r = -CZ_EIO;
            }
        }
        off += (u32)n;
        if (off > W.ramsize) { r = -CZ_ENOSPC; break; }
        cz_yield();
    }
    cz_close(f);
    cz_free(buf);
    cz_free(cmp);
    if (!r)
        CZ_LOGI(TAG, "firmware %s: %u bytes in %llu ms", path, off, (unsigned long long)(cz_time_ms() - t0));
    return r;
}

static int download_nvram(const char *path)
{
    char *txt = NULL;
    size_t len = 0;
    int r = cz_read_file ? cz_read_file(path, &txt, &len) : -CZ_ENOSYS;
    if (r < 0)
        return r;
    char *buf = cz_malloc(len + 8);         /* condense may add up to 5 bytes */
    if (!buf) {
        cz_free(txt);
        return -CZ_ENOMEM;
    }
    memcpy(buf, txt, len);
    cz_free(txt);
    len = cyw_nvram_condense(buf, len);
    u32 addr = W.ramsize - 4 - (u32)len;
    r = bp_mem(true, addr, (u8 *)buf, len);
    if (!r)
        r = bp_write32(W.ramsize - 4, cyw_nvram_token(len));
    cz_free(buf);
    DBG(1, "NVRAM %u bytes at %08x", (unsigned)len, addr);
    return r;
}

/* ---- firmware diagnostics ------------------------------------------------
 * Once running, the firmware replaces the NVRAM length token in the last RAM
 * word with the address of its sdpcm_shared block (Linux brcmfmac sdio.c:
 * struct sdpcm_shared_le {flags, trap_addr, assert_exp_addr, assert_file_addr,
 * assert_line, console_addr, ...}; console = struct rte_console {vcons_in,
 * vcons_out, log {buf, buf_size, idx}}).  Dump trap/assert state and the tail
 * of the firmware console: on real hardware that tells "never started"
 * (token still there: no LPO, wrong NVRAM/firmware) from "started and crashed".
 * Bus lock held. */
static bool shared_ptr_ok(u32 sh)
{
    return sh && ((~sh >> 16) & 0xFFFF) != (sh & 0xFFFF) && sh < W.ramsize - 64 && !(sh & 3);
}

static void fw_diag(const char *why)
{
    u32 sh = 0, last = 0;
    if (!W.ramsize || bp_read32(W.ramsize - 4, &last))
        return;
    sh = last;
    /* Save/restore capable chips (43430, 43439: 64 KiB SR area at the top of
     * RAM, Linux brcmf_sdio_readshared "shaddr -= srsize") put the pointer
     * below that area; the NVRAM token at the very top stays. */
    if (!shared_ptr_ok(sh) && (W.chipid == CYW_CHIP_43430 || W.chipid == CYW_CHIP_43439) &&
        W.ramsize > 0x10000)
        bp_read32(W.ramsize - 0x10000 - 4, &sh);
    if (!shared_ptr_ok(sh)) {
        CZ_LOGW(TAG, "%s: firmware never started (last RAM word %08x = %s)", why, last,
                last == 0 ? "cleared" : "NVRAM token");
        return;
    }
    u8 s[24] CZ_ALIGNED(4);
    if (bp_mem(false, sh, s, sizeof(s)))
        return;
    u32 flags = cyw_get32(s), trap = cyw_get32(s + 4), line = cyw_get32(s + 16), cons = cyw_get32(s + 20);
    CZ_LOGW(TAG, "%s: fw shared @%05x flags %04x%s%s, assert line %u, console @%05x", why, sh, flags,
            (flags & 0x400) ? " TRAP" : "", (flags & 0x200) ? " ASSERT" : "", line, cons);
    if ((flags & 0x400) && trap && !(trap & 3) && trap < W.ramsize - 80) {
        u8 t[80] CZ_ALIGNED(4);                       /* brcmf_trap_info */
        if (!bp_mem(false, trap, t, sizeof(t)))
            CZ_LOGW(TAG, "fw trap type %x epc %08x lr %08x pc %08x sp %08x", cyw_get32(t), cyw_get32(t + 4),
                    cyw_get32(t + 72), cyw_get32(t + 76), cyw_get32(t + 68));
    }
    u8 lg[12] CZ_ALIGNED(4);
    if (!cons || (cons & 3) || cons >= W.ramsize - 32 || bp_mem(false, cons + 8, lg, sizeof(lg)))
        return;
    u32 buf = cyw_get32(lg), size = cyw_get32(lg + 4), idx = cyw_get32(lg + 8);
    if (!buf || (buf & 3) || size < 16 || size > 8192 || (size & 3) || idx > size || buf + size > W.ramsize)
        return;
    char *c = cz_malloc(size);
    if (!c)
        return;
    if (!bp_mem(false, buf, (u8 *)c, size)) {
        u32 show = CZ_MIN(size, 1024u);
        char line_buf[100];
        size_t ln = 0;
        for (u32 k = size - show; k <= size; k++) {  /* oldest -> newest of the ring tail */
            char ch = k < size ? c[(idx + k) % size] : '\n';
            bool eol = ch == '\n' || ch == 0;
            if (eol || ln == sizeof(line_buf) - 1) {
                line_buf[ln] = 0;
                if (ln)
                    CZ_LOGW(TAG, "fw: %s", line_buf);
                ln = 0;
            }
            if (!eol && ch != '\r')
                line_buf[ln++] = (ch >= 0x20 && ch < 0x7F) ? ch : '.';
        }
    }
    cz_free(c);
}

static int start_firmware(void)
{
    u8 v = 0;
    /* clear all SDIO core interrupts, then release the CM3 (Linux
     * brcmf_sdio_buscore_activate + brcmf_chip_cm3_set_active) */
    bp_write32(W.cores.sdio + SD_INTSTATUS, 0xFFFFFFFFu);
    core_reset(W.cores.arm_wrap, 0, 0, 0);            /* CM3 starts running */
    W.fw_started = true;
    /* wait for the firmware to bring up the HT (backplane PLL) clock */
    f1_w8(F1_CHIPCLKCSR, 0);
    f1_w8(F1_CHIPCLKCSR, CLK_HT_REQ);
    for (int i = 0;; i++) {
        if (!f1_r8(F1_CHIPCLKCSR, &v) && (v & CLK_HT_AVAIL))
            break;
        if (i > 250) {
            CZ_LOGE(TAG, "HT clock did not come up (csr %02x): firmware not running", v);
            return -CZ_ETIMEDOUT;
        }
        cz_sleep_ms(10);
    }
    f1_w8(F1_CHIPCLKCSR, (u8)(v | CLK_FORCE_HT));
    /* SDPCM protocol version + host interrupt mask in the SDIO core */
    bp_write32(W.cores.sdio + SD_TOSBMBOXDATA, SDPCM_PROT_VERSION << 16);
    bp_write32(W.cores.sdio + SD_HOSTINTMASK, I_HMB_FC_STATE | I_HMB_FC_CHANGE | I_HMB_FRAME_IND | I_HMB_HOST_INT);
    f1_w8(F1_WATERMARK, 8);
    /* enable F2 (frames) */
    sdio_write8(SDIO_FN0, CCCR_IOEN, (1 << SDIO_FN1) | (1 << SDIO_FN2));
    for (int i = 0;; i++) {
        if (!sdio_read8(SDIO_FN0, CCCR_IORDY, &v) && (v & (1 << SDIO_FN2)))
            break;
        if (i > 300) {
            CZ_LOGE(TAG, "F2 not ready (ioready %02x)", v);
            return -CZ_ETIMEDOUT;
        }
        cz_sleep_ms(10);
    }
    sdio_write8(SDIO_FN0, CCCR_INTEN, 1 | (1 << SDIO_FN1) | (1 << SDIO_FN2));
    W.tx_seq = 0;
    W.tx_max = 1;               /* until the dongle advertises its window */
    W.fcmask = 0;
    W.rx_seq = 0;
    return 0;
}

/* ======================= frames ========================================== */
static void handle_event(const cyw_event_t *ev);
static int cyw_disconnect(void);
static void link_lost(const char *why);

static void terminate_rx_frame(void)
{
    u8 hi = 1, lo = 1;
    f1_w8(F1_FRAMECTRL, SFC_RF_TERM);
    for (int i = 0; i < 100 && (hi || lo); i++) {
        f1_r8(F1_RFRAMEBC_HI, &hi);
        f1_r8(F1_RFRAMEBC_LO, &lo);
    }
}

static void update_credit(const cyw_sdpcm_t *h)
{
    u8 max = h->window;
    if ((u8)(max - W.tx_seq) > 0x40)       /* bogus window: be conservative */
        max = (u8)(W.tx_seq + 2);
    if (h->fcmask & ~W.fcmask)
        W.fc_xoff++;
    if (W.fcmask & ~h->fcmask)
        W.fc_xon++;
    if (max != W.tx_max || h->fcmask != W.fcmask) {
        if (h->fcmask != W.fcmask)
            DBG(2, "flow control %02x -> %02x (seq %u max %u)", W.fcmask, h->fcmask, W.tx_seq, max);
        W.tx_max = max;
        W.fcmask = h->fcmask;
        cz_waitq_wake_all(&W.credit_wq);
    }
}

static bool can_send(void)
{
    return cyw_credit_ok(W.tx_seq, W.tx_max) && !(W.fcmask & (1 << 2));
}

static void dispatch(u8 *f, const cyw_sdpcm_t *h)
{
    switch (h->chan) {
    case CYW_CHAN_CTRL: {
        cyw_cdc_t c;
        if (h->len <= h->doffset || cyw_cdc_parse(f + h->doffset, h->len - h->doffset, &c))
            break;                              /* credit-only frame */
        if (W.wait_id && c.id == W.wait_id && !W.resp_ready) {
            size_t n = CZ_MIN(c.data_len, W.resp_cap);
            if (W.resp_buf && n)
                memcpy(W.resp_buf, c.data, n);
            W.resp_len = n;
            W.resp_status = c.status;
            W.resp_flags = c.flags;
            W.resp_ready = true;
            cz_waitq_wake_all(&W.ioctl_wq);
        } else {
            DBG(2, "stale ioctl response id %u (want %u)", c.id, W.wait_id);
        }
        break;
    }
    case CYW_CHAN_EVENT:
    case CYW_CHAN_DATA: {
        int off = cyw_bdc_payload(f, h);
        if (off < 0)
            break;
        const u8 *eth = f + off;
        size_t len = h->len - (size_t)off;
        if (cyw_is_event(eth, len)) {
            cyw_event_t ev;
            if (!cyw_event_parse(eth, len, &ev)) {
                W.rx_events++;
                handle_event(&ev);
            }
        } else if (h->chan == CYW_CHAN_DATA) {
            W.rx_data++;
            if (W.link && cz_netdev_rx)
                cz_netdev_rx(&W.nd, eth, len);
        }
        break;
    }
    default:
        DBG(1, "dropping frame on channel %u (%u bytes)", h->chan, h->len);
        break;
    }
}

/* Read and dispatch one frame. Returns 1 if a frame was read, 0 if none. */
static int read_frame(void)
{
    u8 *f = W.rx_frame;
    if (sdio_rw_ext(false, SDIO_FN2, SB_ACCESS_32, false, f, CYW_SDPCM_HDR_LEN, 512)) {
        W.rx_errors++;
        sdio_write8(SDIO_FN0, CCCR_IOABORT, SDIO_FN2);
        return 0;
    }
    cyw_sdpcm_t h;
    int r = cyw_sdpcm_parse(f, &h);
    if (r == 1)
        return 0;
    if (r < 0) {
        W.rx_errors++;
        W.bad_hdrs++;
        W.bad_hdr = cyw_get32(f);
        DBG(1, "bad SDPCM header %02x %02x %02x %02x", f[0], f[1], f[2], f[3]);
        terminate_rx_frame();
        return 0;
    }
    if (h.len > CYW_SDPCM_HDR_LEN) {
        size_t rest = CZ_ALIGN_UP((size_t)h.len - CYW_SDPCM_HDR_LEN, 4);
        if (sdio_rw_ext(false, SDIO_FN2, SB_ACCESS_32, false, f + CYW_SDPCM_HDR_LEN, rest, 512)) {
            W.rx_errors++;
            terminate_rx_frame();
            return 0;
        }
    }
    W.rx_frames++;
    W.rx_last_ms = cz_time_ms();
    if (h.seq != W.rx_seq)
        DBG(2, "rx seq %u, expected %u", h.seq, W.rx_seq);
    W.rx_seq = (u8)(h.seq + 1);
    update_credit(&h);
    if (W.debug >= 3)
        CZ_LOGI(TAG, "rx chan %u len %u seq %u win %u fc %02x", h.chan, h.len, h.seq, h.window, h.fcmask);
    dispatch(f, &h);
    return 1;
}

/* Send a prepared frame (bus lock held, credit checked). Patches the seq. */
static int send_frame(u8 *f, size_t len)
{
    f[4] = W.tx_seq;
    size_t xfer = CZ_ALIGN_UP(len, 4);
    for (size_t i = len; i < xfer; i++)
        f[i] = 0;
    int r = sdio_rw_ext(true, SDIO_FN2, SB_ACCESS_32, false, f, xfer, 512);
    if (r) {
        f1_w8(F1_FRAMECTRL, SFC_WF_TERM);
        sdio_write8(SDIO_FN0, CCCR_IOABORT, SDIO_FN2);
        return r;
    }
    W.tx_seq++;
    W.tx_frames++;
    W.tx_last_ms = cz_time_ms();
    return 0;
}

/* Interrupt status + mailbox (bus lock held).  Returns the status read. */
static u32 service_irq(void)
{
    u32 st = 0;
    if (bp_read32(W.cores.sdio + SD_INTSTATUS, &st) || st == 0xFFFFFFFFu)
        return 0;
    if (st)
        bp_write32(W.cores.sdio + SD_INTSTATUS, st);
    if (st & I_HMB_HOST_INT) {
        u32 mb = 0;
        bp_read32(W.cores.sdio + SD_TOHOSTMBOXDATA, &mb);
        bp_write32(W.cores.sdio + SD_TOSBMBOX, SMB_INT_ACK);
        if (mb & HMB_DATA_FC) {                  /* brcmf_sdio_hostmail */
            W.fc_mbox++;
            W.mbox_fc = (u8)(mb >> 24);
        }
        if ((mb & HMB_DATA_FWHALT) && mb != 0xFFFFFFFFu)
            W.fw_halted = true;
        if (mb & HMB_DATA_FWREADY)
            DBG(1, "firmware ready (mailbox %08x)", mb);
        else
            DBG(2, "mailbox %08x", mb);
    }
    if (st & I_HMB_FC_CHANGE)
        W.fc_bus++;
    return st;
}

/* A card interrupt that left nothing to do: who is asserting it?  Logged at
 * the 1st, 100th, 10000th ... occurrence (bus lock held). */
static void empty_wake_diag(void)
{
    u32 n = ++W.empty_wakes;
    if (n != 1 && n != 100 && n != 10000 && n != 1000000)
        return;
    u8 pend = 0xEE, en = 0xEE;
    sdio_read8(SDIO_FN0, CCCR_INTPEND, &pend);
    sdio_read8(SDIO_FN0, CCCR_INTEN, &en);
    u32 mask = 0, st = 0;
    bp_read32(W.cores.sdio + SD_HOSTINTMASK, &mask);
    bp_read32(W.cores.sdio + SD_INTSTATUS, &st);
    CZ_LOGW(TAG, "card interrupt #%u with nothing to do: CCCR pending %02x enable %02x, core intstatus %08x "
            "hostintmask %08x", n, pend, en, st, mask);
    sdio_host_dump();
}

/* The chip stopped working (bus lock held).  Log what it looks like, take
 * the link down and stop using the bus; the manager restarts the radio
 * (cz_wifi_notify_fault), which powers the chip off and on. */
static void stall(const char *why)
{
    if (W.wedged || W.io_stop)
        return;
    W.wedged = true;
    W.stalls++;
    snprintf(W.stall_why, sizeof(W.stall_why), "%s", why);
    u64 now = cz_time_ms();
    CZ_LOGE(TAG, "%s: the chip stopped (blocked %lld ms; last frame received %lld ms ago, sent %lld ms ago)", why,
            W.blocked_since ? (long long)(now - W.blocked_since) : -1LL,
            W.rx_last_ms ? (long long)(now - W.rx_last_ms) : -1LL,
            W.tx_last_ms ? (long long)(now - W.tx_last_ms) : -1LL);
    CZ_LOGW(TAG, "stall: tx seq %u max %u fc %02x, queued %u, ioctl %u waiting %d; rx %u (err %u, bad headers %u, "
            "last %08x) tx %u drops %u; flow control off %u on %u, mailbox %u (last %02x), bus %u; empty irqs %u",
            W.tx_seq, W.tx_max, W.fcmask, (unsigned)(W.txq_head - W.txq_tail), W.wait_id, W.ctl_waiting,
            W.rx_frames, W.rx_errors, W.bad_hdrs, W.bad_hdr, W.tx_frames, W.tx_drops, W.fc_xoff, W.fc_xon,
            W.fc_mbox, W.mbox_fc, W.fc_bus, W.empty_wakes);
    u8 ioen = 0xEE, iordy = 0xEE, inten = 0xEE, pend = 0xEE, csr = 0xEE, slp = 0xEE, bchi = 0xEE, bclo = 0xEE;
    sdio_read8(SDIO_FN0, CCCR_IOEN, &ioen);
    sdio_read8(SDIO_FN0, CCCR_IORDY, &iordy);
    sdio_read8(SDIO_FN0, CCCR_INTEN, &inten);
    sdio_read8(SDIO_FN0, CCCR_INTPEND, &pend);
    f1_r8(F1_CHIPCLKCSR, &csr);
    f1_r8(F1_SLEEPCSR, &slp);
    f1_r8(F1_RFRAMEBC_HI, &bchi);
    f1_r8(F1_RFRAMEBC_LO, &bclo);
    u32 st = 0xEEEEEEEEu, mask = 0xEEEEEEEEu, mb = 0xEEEEEEEEu;
    bp_read32(W.cores.sdio + SD_INTSTATUS, &st);
    bp_read32(W.cores.sdio + SD_HOSTINTMASK, &mask);
    bp_read32(W.cores.sdio + SD_TOHOSTMBOXDATA, &mb);
    CZ_LOGW(TAG, "stall: CCCR ioen %02x ready %02x inten %02x pending %02x, clock csr %02x sleepcsr %02x, "
            "rx frame bytes %02x%02x, intstatus %08x mask %08x mailbox %08x",
            ioen, iordy, inten, pend, csr, slp, bchi, bclo, st, mask, mb);
    sdio_host_dump();
    W.diag_done = true;
    fw_diag("stall");
    if (W.state == CZ_WIFI_CONNECTED) {
        link_lost(why);
    } else if (W.link) {
        W.link = false;
        if (cz_netdev_link)
            cz_netdev_link(&W.nd, false);
    }
    W.joining = W.scanning = false;
    cz_waitq_wake_all(&W.credit_wq);
    cz_waitq_wake_all(&W.ioctl_wq);
    cz_waitq_wake_all(&W.txq_wq);
    cz_waitq_wake_all(&W.join_wq);
    cz_waitq_wake_all(&W.scan_wq);
    if (cz_wifi_notify_fault)
        cz_wifi_notify_fault(why);
}

static void io_thread(void *arg)
{
    DBG(1, "I/O thread started");
    u32 irq0 = sdio_cardirq_count();
    bool warned = false, storm_said = false;
    u32 empty_run = 0;
    while (!W.io_stop) {
        if (W.wedged) {                 /* hands off the chip until teardown */
            cz_wait_event(&W.txq_wq, W.io_stop, -1);
            break;
        }
        bool active = W.joining || W.scanning || W.wait_id || W.txq_head != W.txq_tail;
        int to = W.poll_ms > 0 ? W.poll_ms : (active ? 20 : 5000);
        /* Associated but the SDIO card interrupt has never fired (IRQ not
         * routed / DAT1 sampling broken on this board): poll so the link
         * stays usable, and say so once. */
        if (W.link && W.poll_ms <= 0 && sdio_cardirq_count() == irq0) {
            to = 50;
            if (!warned) {
                warned = true;
                CZ_LOGW(TAG, "no SDIO card interrupt seen yet: polling every %d ms", to);
            }
        }
        /* Interrupt storm guard: a card interrupt that keeps firing with
         * nothing to do would pin the CPU; after a run of them, re-arm only
         * every 2 ms (frames still flow, at a bounded wake-up rate). */
        if (empty_run > 16) {
            if (!storm_said) {
                storm_said = true;
                CZ_LOGW(TAG, "card interrupt keeps firing with nothing to do: rate-limited to 500/s");
            }
            cz_sleep_ms(2);
        }
        sdio_cardirq_arm();
        bool fired = false;
        if (W.txq_head == W.txq_tail || !can_send()) {
            if (sdio_cardirq_wait(to) == 0) {
                W.irqs++;
                fired = true;
            } else {
                W.polls++;
            }
        }
        if (W.io_stop)
            break;
        cz_mutex_lock(&W.bus);
        u32 st = service_irq();
        int frames = 0, sent = 0;
        for (int i = 0; i < 64 && !W.io_stop; i++) {
            if (!read_frame())
                break;
            frames++;
        }
        while (W.txq_head != W.txq_tail && can_send() && !W.io_stop) {
            txslot_t *s = &W.txq[W.txq_tail % TXQ_SLOTS];
            if (send_frame(s->buf, s->len))
                W.tx_drops++;
            W.txq_tail++;
            sent++;
        }
        if (sent)
            cz_waitq_wake_all(&W.txq_wq);
        if (fired && !st && !frames && !sent) {
            empty_wake_diag();
            empty_run++;
        } else {
            empty_run = 0;
        }
        /* Stall watch: wanting to send and not allowed to, for STALL_MS. */
        bool blocked = !can_send() && (W.txq_head != W.txq_tail || W.ctl_waiting);
        u64 now = cz_time_ms();
        if (!blocked)
            W.blocked_since = 0;
        else if (!W.blocked_since)
            W.blocked_since = now;
        if (W.fw_halted)
            stall("firmware halted");
        else if (W.blocked_since && now - W.blocked_since >= STALL_MS)
            stall("no send credit");
        cz_mutex_unlock(&W.bus);
        cz_yield();
    }
    DBG(1, "I/O thread stopped");
}

/* ======================= ioctl / iovar ==================================== */
/* See wl_ioctl: a GET_VERSION (answer ignored) to get a stuck request answered.
 * wifi.nudge=0 turns it off.  Returns whether one was sent. */
static bool nudge_firmware(u32 cmd)
{
    (void)cmd;
    W.late++;
    if (!cz_setting_get_int("wifi.nudge", 1))
        return false;
    bool sent = false;
    cz_mutex_lock(&W.bus);
    if (can_send()) {
        u8 f[64];
        u16 id = ++W.reqid;
        if (!id)
            id = ++W.reqid;
        size_t n = cyw_ioctl_frame(f, sizeof(f), 0, id, WLC_GET_VERSION, false, NULL, 0, 4);
        sent = n && !send_frame(f, n);
    }
    cz_mutex_unlock(&W.bus);
    if (sent) {
        W.nudges++;
        sdio_cardirq_kick();
    }
    return sent;
}

static int wl_ioctl(u32 cmd, bool set, const void *data, size_t dlen, void *resp, size_t rlen, int timeout_ms)
{
    if (!W.up)
        return -CZ_ENODEV;
    if (W.wedged)
        return -CZ_EIO;
    cz_mutex_lock(&W.ioctl_lock);
    u16 id = ++W.reqid;
    if (!id)
        id = ++W.reqid;
    size_t len = cyw_ioctl_frame(W.ctl_frame, FRAME_BUF, 0, id, cmd, set, data, dlen, rlen);
    if (!len) {
        cz_mutex_unlock(&W.ioctl_lock);
        return -CZ_EINVAL;
    }
    W.resp_ready = false;
    W.resp_buf = resp;
    W.resp_cap = rlen;
    W.resp_len = 0;
    W.wait_id = id;
    W.ioctls++;
    u64 deadline = cz_time_ms() + (u64)timeout_ms;
    int r;
    W.ctl_waiting = true;
    for (;;) {                                   /* wait for credit, then send */
        if (W.wedged) {
            r = -CZ_EIO;
            break;
        }
        cz_mutex_lock(&W.bus);
        if (can_send()) {
            r = send_frame(W.ctl_frame, len);
            cz_mutex_unlock(&W.bus);
            break;
        }
        cz_mutex_unlock(&W.bus);
        if (cz_time_ms() >= deadline) {
            r = -CZ_EBUSY;
            break;
        }
        sdio_cardirq_kick();
        cz_waitq_wait(&W.credit_wq, 20);
    }
    W.ctl_waiting = false;
    if (!r) {
        sdio_cardirq_kick();
        int left = (int)(deadline > cz_time_ms() ? deadline - cz_time_ms() : 1);
        /* Answers come in 1-2 ms.  After a disassociation the 43439 firmware
         * (7.95.88, seen on HW) leaves some requests queued until the host
         * writes another frame, then answers both, in order: unnudged, the
         * join that follows timed out.  So when an answer is late, write a
         * harmless request of our own (its answer is dropped as stale) - at
         * 30 ms, 180 ms, then every 500 ms. */
        int slice = 30;
        for (;;) {
            r = cz_wait_event(&W.ioctl_wq, W.resp_ready || W.wedged, left > slice ? slice : left);
            if (!r && !W.resp_ready)
                r = -CZ_EIO;                    /* stalled meanwhile */
            if (r != -CZ_ETIMEDOUT || left <= slice)
                break;
            if (nudge_firmware(cmd) && W.debug >= 1)
                CZ_LOGI(TAG, "ioctl %u: no answer after %d ms, nudged the firmware", cmd, timeout_ms - left + slice);
            left = (int)(deadline > cz_time_ms() ? deadline - cz_time_ms() : 1);
            slice = slice < 150 ? 150 : 500;
        }
        if (!r && ((W.resp_flags & CYW_CDCF_ERROR) || W.resp_status))
            r = -CZ_EIO;
    }
    if (r) {
        W.ioctl_errs++;
        const char *name = (cmd == WLC_GET_VAR || cmd == WLC_SET_VAR) ? (const char *)data : "";
        if (W.debug >= 1 || r != -CZ_EIO)
            CZ_LOGW(TAG, "ioctl %u %s%s failed: %d (fw status %d)", cmd, set ? "set " : "get ", name, r,
                    (int)W.resp_status);
        if (r == -CZ_ETIMEDOUT && !W.diag_done) {   /* firmware trapped? say why, once */
            W.diag_done = true;
            cz_mutex_lock(&W.bus);
            fw_diag("ioctl timeout");
            cz_mutex_unlock(&W.bus);
        }
    } else {
        DBG(2, "ioctl %u %s ok (%u bytes)", cmd, set ? "set" : "get", (unsigned)W.resp_len);
    }
    if (r != -CZ_ETIMEDOUT)
        W.ioctl_timeouts = 0;
    else if (++W.ioctl_timeouts >= IOCTL_TIMEOUTS_MAX) {
        cz_mutex_lock(&W.bus);
        stall("ioctls unanswered");
        cz_mutex_unlock(&W.bus);
    }
    W.wait_id = 0;
    W.resp_buf = NULL;
    cz_mutex_unlock(&W.ioctl_lock);
    return r;
}

static int ioctl_set_u32(u32 cmd, u32 v)
{
    u8 b[4];
    cyw_put32(b, v);
    return wl_ioctl(cmd, true, b, 4, NULL, 0, 1000);
}

static int iovar_set(const char *name, const void *val, size_t vlen, int timeout_ms)
{
    u8 buf[CYW_MAX_FRAME - 64];
    size_t n = cyw_iovar_put(buf, sizeof(buf), name, val, vlen);
    if (!n)
        return -CZ_EINVAL;
    return wl_ioctl(WLC_SET_VAR, true, buf, n, NULL, 0, timeout_ms);
}

static int iovar_set_u32(const char *name, u32 v)
{
    u8 b[4];
    cyw_put32(b, v);
    return iovar_set(name, b, 4, 1000);
}

static int iovar_get(const char *name, void *out, size_t len)
{
    u8 req[64];
    size_t n = cyw_iovar_put(req, sizeof(req), name, NULL, 0);
    if (!n)
        return -CZ_EINVAL;
    return wl_ioctl(WLC_GET_VAR, false, req, n, out, len, 1000);
}

/* ======================= CLM blob ========================================= */
static int load_clm(const char *path)
{
    char *blob = NULL;
    size_t len = 0;
    if (!path || !*path || !cz_read_file || cz_read_file(path, &blob, &len) < 0) {
        DBG(1, "no CLM blob %s (using the firmware's built-in table)", path && *path ? path : "for this firmware");
        return 0;
    }
    enum { CHUNK = 1400, HDR = 12 };
    u8 *buf = cz_malloc(HDR + CHUNK);
    if (!buf) {
        cz_free(blob);
        return -CZ_ENOMEM;
    }
    u16 flag = (1u << 12) | 0x0002;             /* handler version 1, DL_BEGIN */
    int r = 0;
    for (size_t off = 0; off < len && !r; off += CHUNK) {
        size_t n = CZ_MIN((size_t)CHUNK, len - off);
        if (off + n >= len)
            flag |= 0x0004;                     /* DL_END */
        cyw_put16(buf, flag);
        cyw_put16(buf + 2, 2);                  /* DL_TYPE_CLM */
        cyw_put32(buf + 4, (u32)n);
        cyw_put32(buf + 8, 0);                  /* crc (unused) */
        memcpy(buf + HDR, blob + off, n);
        r = iovar_set("clmload", buf, HDR + n, 2000);
        flag &= (u16)~0x0002;
    }
    cz_free(buf);
    cz_free(blob);
    u32 st = 0;
    u8 sb[4] = {0};
    if (!iovar_get("clmload_status", sb, 4))
        st = cyw_get32(sb);
    if (r || st)
        CZ_LOGW(TAG, "CLM load %s: r=%d status=%u", path, r, st);
    else
        CZ_LOGI(TAG, "CLM blob loaded (%u bytes)", (unsigned)len);
    return r;
}

/* ======================= events ============================================ */
static void link_lost(const char *why)
{
    if (W.state != CZ_WIFI_CONNECTED)
        return;
    CZ_LOGW(TAG, "link lost (%s)", why);
    W.state = CZ_WIFI_IDLE;
    if (W.link) {
        W.link = false;
        if (cz_netdev_link)
            cz_netdev_link(&W.nd, false);
    }
    if (cz_wifi_notify_link)
        cz_wifi_notify_link(false);
}


/* wifi debug >= 2: the security elements of every scan result (RSN = 48,
 * RSNXE = 244, the BSS membership selectors in the rate sets), to see why the
 * firmware prunes an AP ("PRUNE reason 8": our RSN does not match theirs). */
static void escan_dump_security(const u8 *d, size_t len)
{
    if (len < 12)
        return;
    u16 count = cyw_get16(d + 10);
    size_t off = 12;
    for (u16 i = 0; i < count && off + 124 <= len; i++) {
        const u8 *b = d + off;
        u32 rec = cyw_get32(b + 4);
        if (rec < 124 || off + rec > len)
            return;
        u32 io = cyw_get16(b + 116), il = cyw_get32(b + 120);
        char line[200];
        int n = snprintf(line, sizeof(line), "scan '%.*s' cap %04x:", b[18] > 32 ? 32 : b[18], b + 19,
                         (unsigned)cyw_get16(b + 16));
        for (u32 p = io; il && p + 2 <= io + il && p + 2 <= rec; ) {
            u8 id = b[p], l = b[p + 1];
            if (p + 2 + l > rec)
                break;
            if (id == 48 || id == 244 || id == 1 || id == 50) {
                n += snprintf(line + n, sizeof(line) - (size_t)n, " [%u]", id);
                for (u8 k = 0; k < l && n < (int)sizeof(line) - 4; k++)
                    n += snprintf(line + n, sizeof(line) - (size_t)n, "%02x", b[p + 2 + k]);
            }
            p += 2u + l;
        }
        CZ_LOGI(TAG, "%s", line);
        off += rec;
    }
}

static void handle_event(const cyw_event_t *ev)
{
    if (W.debug >= 1 && ev->type != CYW_E_ESCAN_RESULT)
        CZ_LOGI(TAG, "event %s(%u) status %u reason %u flags %x", cyw_event_name(ev->type), ev->type,
                ev->status, ev->reason, ev->flags);
    if (W.joining) {
        if (cyw_join_event(&W.join, ev))
            cz_waitq_wake_all(&W.join_wq);
    }
    switch (ev->type) {
    case CYW_E_ESCAN_RESULT:
        if (!W.scanning)
            break;
        if (ev->status == CYW_E_STATUS_PARTIAL) {
            if (W.debug >= 2)
                escan_dump_security(ev->data, ev->data_len);
            cyw_escan_parse(ev->data, ev->data_len, W.scan_list, &W.scan_n, SCAN_MAX);
        } else {
            W.scan_status = ev->status;
            W.scan_done = true;
            cz_waitq_wake_all(&W.scan_wq);
        }
        break;
    case CYW_E_LINK:
        if (!(ev->flags & 1) && !W.joining)
            link_lost("link down");
        break;
    case CYW_E_DEAUTH_IND:
    case CYW_E_DISASSOC_IND:
        if (!W.joining)
            link_lost(ev->type == CYW_E_DEAUTH_IND ? "deauthenticated" : "disassociated");
        break;
    default:
        break;
    }
}

/* ======================= netdev ============================================ */
/* The firmware drops multicast frames of groups that are not on this list, so
 * only the groups in use (mDNS; IPv6: router advertisements and the neighbour
 * solicitations for our own addresses) wake the host. */
static int mcast_apply(void)
{
    int r = iovar_set("mcast_list", W.mcast, 4 + 6u * W.mcast[0], 1000);
    if (r)
        CZ_LOGW(TAG, "mcast_list refused: mDNS and IPv6 will not work");
    return r;
}

static int nd_set_mcast(cz_netdev_t *dev, const u8 (*macs)[6], int n)
{
    if (n > MCAST_MAX)
        n = MCAST_MAX;
    memset(W.mcast, 0, sizeof(W.mcast));
    W.mcast[0] = (u8)n;             /* u32, little endian */
    memcpy(W.mcast + 4, macs, 6u * (size_t)n);
    return W.up ? mcast_apply() : 0;        /* otherwise when the firmware runs */
}

static int nd_tx(cz_netdev_t *dev, const void *frame, size_t len)
{
    if (!W.up || !W.link || W.wedged)
        return -CZ_ENOTCONN;
    if (len > 1536 || len < 14)
        return -CZ_EINVAL;
    if (W.txq_head - W.txq_tail >= TXQ_SLOTS) {
        /* Full (no SDPCM credit, or the IO thread is behind): wait for room.
         * This runs in the net thread, which may block (net_core); a dropped
         * frame costs TCP a retransmission. */
        W.tx_waits++;
        sdio_cardirq_kick();
        cz_wait_event(&W.txq_wq, !W.up || !W.link || W.wedged || W.txq_head - W.txq_tail < TXQ_SLOTS, TXQ_WAIT_MS);
        if (!W.up || !W.link || W.wedged)
            return -CZ_ENOTCONN;
    }
    if (W.txq_head - W.txq_tail >= TXQ_SLOTS) {
        W.tx_drops++;
        return -CZ_EAGAIN;
    }
    txslot_t *s = &W.txq[W.txq_head % TXQ_SLOTS];
    s->len = (u16)cyw_data_frame(s->buf, sizeof(s->buf), 0, frame, len);
    if (!s->len)
        return -CZ_EINVAL;
    W.txq_head++;
    W.tx_eth_frames++;
    W.tx_eth_bytes += (u32)len;
    if (cyw_is_pure_tcp_ack(frame, len)) {
        W.tx_acks++;
        W.tx_ack_bytes += (u32)len;
    }
    sdio_cardirq_kick();
    return 0;
}

/* ======================= power ============================================= */
static void teardown(void)
{
    if (W.io) {
        W.io_stop = true;
        sdio_cardirq_kick();
        cz_waitq_wake_all(&W.txq_wq);           /* a stalled I/O thread waits there */
        cz_thread_join(W.io);
        W.io = NULL;
    }
    if (W.link) {
        W.link = false;
        if (cz_netdev_link)
            cz_netdev_link(&W.nd, false);
    }
    sdio_host_shutdown();
    wl_reg_on(false);
    W.up = false;
    W.joining = W.scanning = false;
    W.state = CZ_WIFI_OFF;
    W.txq_head = W.txq_tail = 0;
    cz_waitq_wake_all(&W.txq_wq);
}

static int fw_init(void)
{
    u8 buf[128];
    int r;
    /* MAC address */
    memset(buf, 0, sizeof(buf));
    if ((r = iovar_get("cur_etheraddr", buf, 6)))
        return r;
    memcpy(W.mac, buf, 6);
    /* Without a MAC in the chip's OTP the firmware uses the NVRAM's
     * "macaddr=" placeholder, identical on every board (00:90:4c:c5:12:38 in
     * the 43430/43436(s) files, 00:90:4c:2d:a0:05 in cyfmac43439-sdio.txt):
     * replace it with the board MAC from the GPU firmware (or a locally
     * administered one from the serial number). */
    static const u8 nv_placeholder[2][6] = { { 0x00, 0x90, 0x4C, 0xC5, 0x12, 0x38 },
                                             { 0x00, 0x90, 0x4C, 0x2D, 0xA0, 0x05 } };
    if (!memcmp(W.mac, nv_placeholder[0], 6) || !memcmp(W.mac, nv_placeholder[1], 6) ||
        !(W.mac[0] | W.mac[1] | W.mac[2] | W.mac[3] | W.mac[4] | W.mac[5])) {
        u8 m[6] = { 0 };
        u64 serial = 0;
        if (cz_mbox_get_mac(m) < 0 || (m[0] & 1) || !(m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) ||
            (m[0] & m[1] & m[2] & m[3] & m[4] & m[5]) == 0xFF) {
            cz_mbox_get_board_serial(&serial);
            m[0] = 0x02; m[1] = 0x43; m[2] = (u8)(serial >> 24); m[3] = (u8)(serial >> 16);
            m[4] = (u8)(serial >> 8); m[5] = (u8)serial;
        }
        if (!iovar_set("cur_etheraddr", m, 6, 1000))
            memcpy(W.mac, m, 6);
    }
    CZ_LOGI(TAG, "MAC %02x:%02x:%02x:%02x:%02x:%02x", W.mac[0], W.mac[1], W.mac[2], W.mac[3], W.mac[4], W.mac[5]);
    memset(buf, 0, sizeof(buf));
    if (!iovar_get("ver", buf, sizeof(buf) - 1)) {
        char *nl = strchr((char *)buf, '\n');
        if (nl) *nl = 0;
        strncpy(W.fwver, (char *)buf, sizeof(W.fwver) - 1);
        CZ_LOGI(TAG, "firmware: %s", W.fwver);
    }
    /* WPA/WPA2 joins use the firmware's own supplicant ("idsup"), as the Infineon WHD build of
     * the 43439 firmware has.  The Linux builds (RPi-Distro cyfmac43439-sdio.bin) leave it out
     * for wpa_supplicant: say so now rather than fail every secured join with "I/O error". */
    W.no_idsup = iovar_get("sup_wpa", buf, 4) != 0;
    if (W.no_idsup)
        CZ_LOGW(TAG, "firmware has no in-chip WPA supplicant (sup_wpa): only open networks; "
                "use the Infineon CYW43439 firmware (tools/fetch_firmware.py)");
    iovar_set_u32("bus:txglom", 0);
    iovar_set_u32("bus:rxglom", 0);
    u8 mask[16];
    cyw_event_mask(mask);
    if ((r = iovar_set("event_msgs", mask, sizeof(mask), 1000)))
        return r;
    if (W.mcast[0])                 /* the groups from before the restart */
        mcast_apply();
    const char *cc = cz_setting_get("wifi.country", "");
    if (cc && *cc) {
        u8 cp[CYW_COUNTRY_PARAM_LEN];
        if (cyw_country_param(cp, cc))
            iovar_set("country", cp, sizeof(cp), 1000);
        else
            CZ_LOGW(TAG, "bad wifi.country '%s'", cc);
    }
    ioctl_set_u32(WLC_SET_INFRA, 1);
    /* No A-MPDU on send (wifi.ampdu_tx=0).  With it, the firmware (7.95.88)
     * stops sending for good under a stream of small frames (thousands a
     * second, e.g. `hexdump` over SSH): it keeps every frame the host gave it
     * and never grants credit again; nothing the host does gets it going (HW
     * run 37).  Smaller aggregates or block-ack windows only made it rarer or
     * more frequent.  Without it, an SSH binary download went 1.1-1.37 instead
     * of 1.25-1.41 MiB/s, small frames lose most (`hexdump`: 170 instead of
     * 540 KiB/s); receiving keeps A-MPDU.  Set while the interface is down. */
    int ampdu_tx = cz_setting_get_int("wifi.ampdu_tx", 0);
    if (iovar_set_u32("ampdu_tx", ampdu_tx ? 1 : 0))
        CZ_LOGW(TAG, "ampdu_tx %d refused", ampdu_tx ? 1 : 0);
    /* Share the antenna with Bluetooth (wifi.btc_mode=1).  The 43439's NVRAM
     * says btc_mode=0, no arbitration: while WiFi is associated, A2DP then
     * drops, at times, to 23-71 % of real time; with 1 it always kept up (HW
     * run 39).  WiFi was no slower for it with Bluetooth off. */
    int btc = cz_setting_get_int("wifi.btc_mode", 1);
    if (iovar_set_u32("btc_mode", (u32)btc))
        CZ_LOGW(TAG, "btc_mode %d refused", btc);
    /* WLC_UP calibrates the radio: allow what Linux allows every ioctl (2 s)
     * plus margin */
    u8 one[4] = { 1, 0, 0, 0 };
    if ((r = wl_ioctl(WLC_UP, true, one, 4, NULL, 0, 3000)))
        return r;
    ioctl_set_u32(WLC_SET_PM, 0);
    iovar_set_u32("mpc", (u32)cz_setting_get_int("wifi.mpc", 1));   /* radio off when idle (not associated) */
    /* TCP ACK ratio off.  The firmware (7.95.88) starts with ack_ratio 2 and
     * then drops TCP frames it takes for redundant ACKs: a third of the pure
     * ACKs, but with traffic both ways also some frames that carry data
     * (seen on HW with `wifi counters`: the host handed over frames the
     * firmware never sent nor counted as failed).  lwIP recovers each loss
     * only by its retransmission timeout, so an echo moved 0.13 MiB/s each
     * way; with 0 it moves 1.65 MiB/s and nothing is lost.  A firmware
     * without the iovar answers an error, which is fine. */
    iovar_set_u32("ack_ratio", 0);
    return 0;
}

static int cyw_power_on(void)
{
    int r;
    if (!cz_open || !cz_gpio_fsel)
        return -CZ_ENOSYS;
    W.debug = cz_setting_get_int("wifi.debug", 0);
    W.poll_ms = cz_setting_get_int("wifi.poll_ms", 0);
    cz_wifi_sdio_debug = W.debug >= 2 ? W.debug - 1 : 0;
    if (!W.ctl_frame) {
        W.ctl_frame = cz_malloc(FRAME_BUF);
        W.rx_frame = cz_malloc(FRAME_BUF);
        W.txq = cz_calloc(TXQ_SLOTS, sizeof(txslot_t));
        if (!W.ctl_frame || !W.rx_frame || !W.txq)
            return -CZ_ENOMEM;
    }
    u64 t0 = cz_time_ms();
    cz_mutex_lock(&W.bus);
    W.sbwindow = 0xFFFFFFFFu;
    W.fw_started = W.diag_done = false;
    W.wedged = W.fw_halted = W.ctl_waiting = false;
    W.blocked_since = W.rx_last_ms = W.tx_last_ms = 0;
    W.ioctl_timeouts = 0;
    W.mfp = 0;                                  /* fresh firmware: PMF off */
    W.ramsize = 0;
    /* WL_REG_ON: the GPU firmware leaves GPIO41 high at boot (Linux never
     * drives it on the CM0 / Zero 2 W: no mmc-pwrseq in their DTs); a low
     * pulse is a full chip reset.  BT_REG_ON (GPIO42) is independent. */
    wl_reg_on(false);
    cz_sleep_ms(20);
    r = sdio_host_init(400000);
    if (!r) {
        wl_reg_on(true);
        cz_sleep_ms(150);                       /* regulator + POR; card_init retries CMD5 for ~1 s */
        r = card_init();
    }
    if (!r) r = alp_clock();
    if (!r) r = chip_attach();
    if (!r) kso_init();
    if (!r) r = find_firmware();
    if (!r) r = bp_write32(W.ramsize - 4, 0);
    if (!r) r = download_fw(W.fw_path);
    if (!r) r = download_nvram(W.nv_path);
    if (!r) r = start_firmware();
    if (r && W.fw_started) {
        W.diag_done = true;
        fw_diag("bring-up failed");
    }
    cz_mutex_unlock(&W.bus);
    if (r) {
        CZ_LOGE(TAG, "bring-up failed: %d", r);
        if (W.debug)
            sdio_host_dump();
        teardown();
        return r;
    }
    W.up = true;
    W.io_stop = false;
    W.state = CZ_WIFI_IDLE;
    W.io = cz_thread_create("wifi-io", io_thread, NULL, 16 * 1024, CZ_PRIO_NORMAL);
    if (!W.io) {
        teardown();
        return -CZ_ENOMEM;
    }
    load_clm(W.clm_path);
    r = fw_init();
    if (r) {
        CZ_LOGE(TAG, "firmware init failed: %d", r);
        if (!W.diag_done) {
            W.diag_done = true;
            cz_mutex_lock(&W.bus);
            fw_diag("firmware init failed");
            cz_mutex_unlock(&W.bus);
        }
        teardown();
        return r;
    }
    if (!W.nd_registered && cz_netdev_register) {
        W.nd.name = "wlan0";
        memcpy(W.nd.mac, W.mac, 6);
        W.nd.mtu = 1500;
        W.nd.tx = nd_tx;
        W.nd.set_mcast = nd_set_mcast;
        if (cz_netdev_register(&W.nd) == 0)
            W.nd_registered = true;
    }
    CZ_LOGI(TAG, "up in %llu ms (%s, SDIO %u MHz)", (unsigned long long)(cz_time_ms() - t0), W.fwname,
            sdio_host_clock() / 1000000);
    return 0;
}

static int cyw_power(bool on)
{
    if (on == W.up)
        return 0;
    if (on)
        return cyw_power_on();
    if (W.state == CZ_WIFI_CONNECTED)
        cyw_disconnect();
    ioctl_set_u32(WLC_DOWN, 1);
    teardown();
    CZ_LOGI(TAG, "powered off");
    return 0;
}

/* ======================= scan / join ======================================= */
static int cyw_scan(cz_wifi_ap_t *out, int max, int timeout_ms)
{
    if (!W.up)
        return -CZ_ENODEV;
    if (timeout_ms <= 0)
        timeout_ms = 10000;
    static u16 sync;
    u8 p[CYW_ESCAN_PARAMS_LEN];
    W.scan_n = 0;
    W.scan_done = false;
    W.scan_status = 0;
    W.scanning = true;
    int prev = W.state;
    if (W.state != CZ_WIFI_CONNECTED)
        W.state = CZ_WIFI_SCANNING;
    ioctl_set_u32(WLC_SET_PASSIVE_SCAN, 0);
    cyw_escan_params(p, sizeof(p), ++sync, false);
    int r = iovar_set("escan", p, sizeof(p), 2000);
    if (!r) {
        r = cz_wait_event(&W.scan_wq, W.scan_done || W.wedged, timeout_ms);
        if (r)
            CZ_LOGW(TAG, "scan timeout (%d results so far)", W.scan_n);
        r = W.wedged ? -CZ_EIO : 0;
    }
    W.scanning = false;
    if (W.state == CZ_WIFI_SCANNING)
        W.state = prev == CZ_WIFI_SCANNING ? CZ_WIFI_IDLE : prev;
    if (r)
        return r;
    memcpy(W.last_scan, W.scan_list, sizeof(cz_wifi_ap_t) * (size_t)W.scan_n);
    W.last_scan_n = W.scan_n;
    int n = CZ_MIN(W.scan_n, max);
    if (out && n > 0)
        memcpy(out, W.scan_list, sizeof(cz_wifi_ap_t) * (size_t)n);
    DBG(1, "scan done: %d networks (status %u)", W.scan_n, W.scan_status);
    return n;
}

static int lookup_security(const char *ssid)
{
    for (int i = 0; i < W.last_scan_n; i++)
        if (!strcmp(W.last_scan[i].ssid, ssid))
            return W.last_scan[i].security;
    return -1;
}

static int cyw_disconnect(void)
{
    if (!W.up)
        return 0;
    W.joining = false;
    W.state = CZ_WIFI_IDLE;                      /* before the LINK-down event arrives */
    W.ssid[0] = 0;
    W.rssi = 0;
    if (W.link) {
        W.link = false;
        if (cz_netdev_link)
            cz_netdev_link(&W.nd, false);
    }
    u8 scb[12] = {3};                            /* reason 3: leaving */
    return wl_ioctl(WLC_DISASSOC, true, scb, sizeof(scb), NULL, 0, 1000);
}

static void refresh_link_info(void)
{
    u8 b[12];
    memset(b, 0, sizeof(b));
    if (!wl_ioctl(WLC_GET_BSSID, false, NULL, 0, b, 6, 500))
        memcpy(W.bssid, b, 6);
    memset(b, 0, sizeof(b));
    if (!wl_ioctl(WLC_GET_CHANNEL, false, NULL, 0, b, 12, 500))
        W.channel = cyw_get32(b) ? (int)cyw_get32(b) : (int)cyw_get32(b + 4);   /* hw / target */
    memset(b, 0, sizeof(b));
    if (!wl_ioctl(WLC_GET_RSSI, false, b, sizeof(b), b, sizeof(b), 500))
        W.rssi = (int)(i32)cyw_get32(b);
    W.rssi_ms = cz_time_ms();
}

/* "mfp" (802.11w PMF) is refused with BCME_NOTDOWN (-5) while the firmware
 * is up: seen on HW at the first WPA3 join (after the AP was switched to
 * WPA3-only and the link was lost).  Leave the network and retry; if that is
 * not enough, set it with the interface down and bring it up again (WLC_UP
 * keeps the configuration; the radio recalibrates in ~20 ms). */
#define BCME_NOTDOWN (-5)
static int set_mfp(u32 v)
{
    int r = iovar_set_u32("mfp", v);
    const char *how = "";
    if (r == -CZ_EIO && W.resp_status == BCME_NOTDOWN) {
        u8 scb[12] = {3};
        wl_ioctl(WLC_DISASSOC, true, scb, sizeof(scb), NULL, 0, 1000);
        r = iovar_set_u32("mfp", v);
        how = " after leaving the network";
        if (r == -CZ_EIO && W.resp_status == BCME_NOTDOWN) {
            u8 one[4] = { 1, 0, 0, 0 };
            ioctl_set_u32(WLC_DOWN, 1);
            r = iovar_set_u32("mfp", v);
            int u = wl_ioctl(WLC_UP, true, one, 4, NULL, 0, 3000);
            if (!r)
                r = u;
            how = " with the interface down";
        }
    }
    if (r) {
        CZ_LOGW(TAG, "mfp %u%s: %d (fw status %d)", v, how, r, (int)W.resp_status);
    } else {
        W.mfp = v;
        if (*how)
            CZ_LOGI(TAG, "mfp %u set%s", v, how);
    }
    return r;
}

static int cyw_connect(const char *ssid, const char *pass, int timeout_ms)
{
    if (!W.up)
        return -CZ_ENODEV;
    if (!ssid || !*ssid || strlen(ssid) > 32)
        return -CZ_EINVAL;
    if (timeout_ms <= 0)
        timeout_ms = 20000;
    bool has_pass = pass && *pass;
    int sec = has_pass ? lookup_security(ssid) : CZ_WIFI_SEC_OPEN;
    if (has_pass && sec < 0) {
        cyw_scan(NULL, 0, 6000);                /* need the security type */
        sec = lookup_security(ssid);
        if (sec < 0) {
            DBG(1, "'%s' not seen in scan (hidden?), assuming WPA2", ssid);
            sec = CZ_WIFI_SEC_WPA2;
        }
    }
    if (sec != CZ_WIFI_SEC_OPEN && !has_pass)
        return -CZ_EINVAL;
    if (sec != CZ_WIFI_SEC_OPEN && W.no_idsup) {
        CZ_LOGW(TAG, "'%s': secured join needs the in-chip supplicant, which this firmware lacks", ssid);
        return -CZ_ENOSYS;
    }
    cyw_secparams_t sp;
    int r = cyw_sec_params(sec, &sp);
    if (r) {
        CZ_LOGW(TAG, "'%s': security type %d not supported", ssid, sec);
        return r;
    }
    u8 pmk[CYW_PMK_PARAM_LEN], saep[CYW_SAE_PARAM_LEN];
    if (sp.psk && !cyw_pmk_param(pmk, pass))
        return -CZ_EINVAL;                      /* passphrase must be 8..63 chars or 64 hex */
    if (sp.sae && !cyw_sae_password_param(saep, pass))
        return -CZ_EINVAL;
    if (W.state == CZ_WIFI_CONNECTED || W.link)
        cyw_disconnect();
    W.state = CZ_WIFI_CONNECTING;
    ioctl_set_u32(WLC_SET_PM, 0);
    ioctl_set_u32(WLC_SET_INFRA, 1);
    ioctl_set_u32(WLC_SET_AUTH, sp.auth);
    r = ioctl_set_u32(WLC_SET_WSEC, sp.wsec);
    if (!r) r = iovar_set_u32("sup_wpa", sp.sup ? 1 : 0);
    if (!r && sp.sup) {
        iovar_set_u32("sup_wpa2_eapver", 0xFFFFFFFFu);
        iovar_set_u32("sup_wpa_tmo", 2500);
        cz_sleep_ms(2);
        if (sp.psk)
            r = wl_ioctl(WLC_SET_WSEC_PMK, true, pmk, sizeof(pmk), NULL, 0, 1000);
    }
    if (!r && sp.sae) {                         /* WPA3: SAE (Dragonfly) runs in the chip */
        r = iovar_set("sae_password", saep, sizeof(saep), 1000);
        if (r == -CZ_EIO && W.resp_status == -23) {    /* BCME_UNSUPPORTED */
            CZ_LOGW(TAG, "'%s': WPA3 needs firmware with in-chip SAE, which this one lacks", ssid);
            r = -CZ_ENOSYS;
        }
    }
    /* PMF, in WHD's order: after wsec (which resets it in some firmware branches:
     * set before, the WPA3 join was pruned with "RSN mismatch" on HW) and auth,
     * before wpa_auth.  WPA3 requires it, always set; for WPA/WPA2 it is put back
     * to "none" only after a WPA3 join, so their (HW-verified) sequence stays. */
    if (!r && sp.sae)
        ioctl_set_u32(WLC_SET_AUTH, sp.auth);   /* SAE: again after wsec + keys, as WHD orders it */
    if (!r && (sp.mfp || W.mfp)) {
        int m = set_mfp(sp.mfp);
        if (m && sp.mfp == 2)
            r = m;                              /* WPA3 cannot join without PMF */
    }
    if (!r) r = ioctl_set_u32(WLC_SET_WPA_AUTH, sp.wpa_auth);
    if (r) {
        W.state = CZ_WIFI_FAILED;
        return r;
    }
    u8 sp_ssid[CYW_SSID_PARAM_LEN];
    cyw_ssid_param(sp_ssid, ssid);
    cyw_join_start(&W.join, sp.sup);
    W.join.sae = sp.sae;
    W.joining = true;
    r = wl_ioctl(WLC_SET_SSID, true, sp_ssid, sizeof(sp_ssid), NULL, 0, 1000);
    if (!r) {
        int w = cz_wait_event(&W.join_wq, W.join.result != 0 || W.wedged, timeout_ms);
        r = w ? -CZ_ETIMEDOUT : W.join.result == 1 ? 0 : W.join.result ? W.join.result : -CZ_EIO;
    }
    W.joining = false;
    if (r) {
        CZ_LOGW(TAG, "join '%s' failed: %d", ssid, r);
        u8 scb[12] = {3};
        wl_ioctl(WLC_DISASSOC, true, scb, sizeof(scb), NULL, 0, 500);
        W.state = CZ_WIFI_FAILED;
        return r;
    }
    strncpy(W.ssid, ssid, 32);
    W.ssid[32] = 0;
    refresh_link_info();
    if (W.powersave)
        ioctl_set_u32(WLC_SET_PM, 2);           /* PM2: sleep between beacons */
    W.state = CZ_WIFI_CONNECTED;
    W.link = true;
    if (cz_netdev_link)
        cz_netdev_link(&W.nd, true);            /* starts DHCP */
    CZ_LOGI(TAG, "joined '%s' ch %d rssi %d", W.ssid, W.channel, W.rssi);
    return 0;
}

static int cyw_status(cz_wifi_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->state = W.up ? W.state : CZ_WIFI_OFF;
    if (W.state == CZ_WIFI_CONNECTED) {
        if (cz_time_ms() - W.rssi_ms > 5000 && cz_thread_self() != W.io && !cz_in_irq()) {
            u8 b[12] = {0};
            if (!wl_ioctl(WLC_GET_RSSI, false, b, sizeof(b), b, sizeof(b), 300))
                W.rssi = (int)(i32)cyw_get32(b);
            W.rssi_ms = cz_time_ms();
        }
        strncpy(st->ssid, W.ssid, 32);
        st->rssi = (i8)CZ_CLAMP(W.rssi, -127, 0);
        st->channel = (u8)W.channel;
    }
    return 0;
}

static int cyw_set_powersave(bool on)
{
    W.powersave = on;
    if (W.up && W.state == CZ_WIFI_CONNECTED)
        return ioctl_set_u32(WLC_SET_PM, on ? 2 : 0);
    return 0;
}

static int cyw_info(char *buf, size_t len)
{
    u8 csr = 0xEE, slp = 0xEE;
    if (W.up && cz_thread_self() != W.io && !cz_in_irq()) {
        cz_mutex_lock(&W.bus);
        f1_r8(F1_CHIPCLKCSR, &csr);
        f1_r8(F1_SLEEPCSR, &slp);
        if (W.debug >= 2)
            fw_diag("info");                       /* firmware console tail to the log */
        cz_mutex_unlock(&W.bus);
    }
    return snprintf(buf, len,
        "driver: cyw43 (SDIO %u MHz), firmware %s + %s\n"
        "  %s%s\n"
        "chip %u rev %u, RAM %u KiB, MAC %02x:%02x:%02x:%02x:%02x:%02x\n"
        "state %d up %d link %d, tx seq %u max %u fc %02x\n"
        "rx %u (data %u events %u err %u)  tx %u (drops %u, waits %u)\n"
        "ioctls %u (errors %u)  card irqs %u (irq wakeups %u, poll wakeups %u, empty %u)\n"
        "clock csr %02x sleepcsr %02x; late answers %u (firmware nudged %u times)\n"
        "flow control: off %u on %u in headers, mailbox %u (last %02x), bus %u; bad headers %u\n"
        "stalls %u%s%s\n",
        sdio_host_clock() / 1000000, W.fwname[0] ? W.fwname : "-", W.nvname[0] ? W.nvname : "-",
        W.fwver[0] ? W.fwver : "-", W.no_idsup ? "\n  no in-chip WPA supplicant: open networks only" : "",
        W.chipid, W.chiprev, W.ramsize / 1024, W.mac[0], W.mac[1], W.mac[2], W.mac[3], W.mac[4], W.mac[5],
        W.state, W.up, W.link, W.tx_seq, W.tx_max, W.fcmask,
        W.rx_frames, W.rx_data, W.rx_events, W.rx_errors, W.tx_frames, W.tx_drops, W.tx_waits,
        W.ioctls, W.ioctl_errs, sdio_cardirq_count(), W.irqs, W.polls, W.empty_wakes,
        csr, slp, W.late, W.nudges, W.fc_xoff, W.fc_xon, W.fc_mbox, W.mbox_fc, W.fc_bus, W.bad_hdrs,
        W.stalls, W.stalls ? ", last: " : "", W.stall_why);
}

static void cyw_set_debug(int level)
{
    W.debug = level;
    cz_wifi_sdio_debug = level >= 2 ? level - 1 : 0;
}

static const cz_wifi_ops_t cyw_ops = {
    .name = "cyw43",
    .power = cyw_power,
    .scan = cyw_scan,
    .connect = cyw_connect,
    .disconnect = cyw_disconnect,
    .status = cyw_status,
    .set_powersave = cyw_set_powersave,
};

/* `wifi counters` (diagnosis).  WLC_GET_PKTCNTS answers {rx good, rx bad,
 * tx good, tx bad, rx other-cast}; tx bad = frames the MAC gave up on.  The
 * "counters" iovar answers {u16 version, u16 length} and then either a flat
 * block of u32 counters (versions below 30; 7.95.88 on the 43439 answers
 * version 10, wl_cnt_ver_ten_t, 211 words) or xtlv blocks {u16 id, u16 len,
 * data padded to 4}, where block 0x100 holds the WLC counters
 * (wl_cnt_ver_30_t).  The word offsets follow those structs in Infineon
 * WHD's whd_wlioctl.h.  Other blocks (MAC ucode counters) and other
 * versions are printed raw: "word=value" for nonzero words. */
#define CNT_REPLY_MAX 1900          /* the reply fits one F2 frame (CYW_MAX_FRAME) */
typedef struct { u16 idx; const char *name; } cnt_name_t;
static const cnt_name_t wlc_cnt10[] = {
    { 0, "txframe" },    { 1, "txbyte" },     { 2, "txretrans" }, { 3, "txerror" },    { 6, "txserr" },
    { 7, "txnobuf" },    { 8, "txnoassoc" },  { 12, "txuflo" },   { 13, "txphyerr" },  { 107, "txfail" },
    { 108, "txretry" },  { 109, "txretrie" }, { 113, "txnoack" }, { 131, "txchanrej" },{ 167, "txexptime" },
    { 15, "rxframe" },   { 16, "rxbyte" },    { 17, "rxerror" },  { 19, "rxnobuf" },   { 31, "rxoflo" },
    { 110, "rxdup" },    { 116, "rxcrc" },    { 186, "reinit" },
};
static const cnt_name_t wlc_cnt[] = {
    { 0, "txframe" },    { 2, "txretrans" },  { 3, "txerror" },   { 6, "txserr" },     { 7, "txnobuf" },
    { 8, "txnoassoc" },  { 12, "txuflo" },    { 13, "txphyerr" }, { 50, "txfail" },    { 51, "txretry" },
    { 52, "txretrie" },  { 56, "txnoack" },   { 74, "txchanrej" },{ 106, "txexptime" },{ 179, "txlost" },
    { 190, "txdropped" },{ 15, "rxframe" },   { 17, "rxerror" },  { 19, "rxnobuf" },   { 31, "rxoflo" },
    { 53, "rxdup" },     { 59, "rxcrc" },     { 192, "rxdropped" },{ 125, "reinit" },
};

static int cyw_counters(char *buf, size_t len)
{
    size_t n = 0;
#define CP(...)                                                                                   \
    do {                                                                                          \
        if (n < len) {                                                                            \
            int k_ = snprintf(buf + n, len - n, __VA_ARGS__);                                     \
            n = k_ > 0 ? CZ_MIN(n + (size_t)k_, len - 1) : n;                                     \
        }                                                                                         \
    } while (0)
    if (!W.up) {
        CP("WiFi is off\n");
        return (int)n;
    }
    CP("host: tx %u frames, %u bytes (pure TCP ACKs %u, %u bytes); the firmware counts 8 more bytes a frame\n",
       W.tx_eth_frames, W.tx_eth_bytes, W.tx_acks, W.tx_ack_bytes);
    u8 pc[20];
    memset(pc, 0, sizeof(pc));
    if (wl_ioctl(WLC_GET_PKTCNTS, false, NULL, 0, pc, sizeof(pc), 1000) == 0)
        CP("pktcnt: tx good %u bad %u, rx good %u bad %u, rx other %u\n", cyw_get32(pc + 8),
           cyw_get32(pc + 12), cyw_get32(pc), cyw_get32(pc + 4), cyw_get32(pc + 16));
    else
        CP("pktcnt: no answer\n");
    u8 *c = cz_calloc(1, CNT_REPLY_MAX);
    if (!c)
        return (int)n;
    if (iovar_get("counters", c, CNT_REPLY_MAX)) {
        CP("counters: no answer\n");
        cz_free(c);
        return (int)n;
    }
    u16 ver = cyw_get16(c), dlen = cyw_get16(c + 2);
    CP("counters: version %u, %u bytes\n", ver, dlen);
    size_t end = CZ_MIN((size_t)dlen, (size_t)CNT_REPLY_MAX);   /* flat: length counts the header */
    if (ver < 30) {
        size_t words = end > 4 ? (end - 4) / 4 : 0;
        const u8 *d = c + 4;
        if (ver == 10) {
            CP("wlc:");
            for (size_t i = 0; i < sizeof(wlc_cnt10) / sizeof(wlc_cnt10[0]); i++)
                if (wlc_cnt10[i].idx < words)
                    CP("%s%s=%u", (i % 6) ? " " : "\n  ", wlc_cnt10[i].name, cyw_get32(d + 4u * wlc_cnt10[i].idx));
            CP("\nall nonzero words:");
        }
        int k = 0;
        for (size_t i = 0; i < words; i++)
            if (cyw_get32(d + 4 * i))
                CP("%s%u=%u", (k++ % 8) ? " " : "\n  ", (unsigned)i, cyw_get32(d + 4 * i));
        CP("\n");
        cz_free(c);
        return (int)n;
    }
    end = CZ_MIN((size_t)dlen + 4u, (size_t)CNT_REPLY_MAX);     /* xtlv: datalen excludes it */
    for (size_t o = 4; o + 4 <= end;) {
        u16 id = cyw_get16(c + o), bl = cyw_get16(c + o + 2);
        const u8 *d = c + o + 4;
        size_t avail = end - (o + 4), words = CZ_MIN((size_t)bl, avail) / 4;
        if (id == 0x100) {
            CP("wlc (%u words):", (unsigned)words);
            for (size_t i = 0; i < sizeof(wlc_cnt) / sizeof(wlc_cnt[0]); i++)
                if (wlc_cnt[i].idx < words)
                    CP("%s%s=%u", (i % 6) ? " " : "\n  ", wlc_cnt[i].name, cyw_get32(d + 4u * wlc_cnt[i].idx));
            CP("\n");
        } else {
            CP("block 0x%03x (%u words):", id, (unsigned)words);
            int k = 0;
            for (size_t i = 0; i < words; i++)
                if (cyw_get32(d + 4 * i))
                    CP("%s%u=%u", (k++ % 8) ? " " : "\n  ", (unsigned)i, cyw_get32(d + 4 * i));
            CP("\n");
        }
        o += 4u + (((size_t)bl + 3u) & ~3u);
        if (!bl)
            break;
    }
#undef CP
    cz_free(c);
    return (int)n;
}

/* `wifi iovar <name> [value]` (diagnosis): read or write a u32 iovar. */
static int cyw_iovar(const char *name, bool set, u32 *val)
{
    if (!W.up)
        return -CZ_ENODEV;
    if (!name || strlen(name) > 40)
        return -CZ_EINVAL;
    if (set)
        return iovar_set_u32(name, *val);
    u8 b[4] = {0};
    int r = iovar_get(name, b, sizeof(b));
    if (!r)
        *val = cyw_get32(b);
    return r;
}

static const cz_wifi_ext_ops_t cyw_ext = {
    .info = cyw_info,
    .set_debug = cyw_set_debug,
    .counters = cyw_counters,
    .iovar = cyw_iovar,
};

/* Leave the network before reboot / power off.  An AP that still holds the old
 * association after a silent reboot stalled the first 4-way handshake of the
 * next boot on real hardware (join failed after the 2.5 s supplicant timeout,
 * the retry 5 s later worked). */
static void cyw_shutdown(int reason)
{
    (void)reason;
    if (!W.up || !W.link || cz_thread_self() == W.io)
        return;
    u8 scb[12] = {3};                            /* reason 3: leaving */
    wl_ioctl(WLC_DISASSOC, true, scb, sizeof(scb), NULL, 0, 150);
}

static int cyw43_init(void)
{
#ifndef CZ_WIFI_HW_ON_EMU      /* test build: probe QEMU's SDHCI (run without --sd) */
    if (cz_platform() != CZ_PLATFORM_HW)
        return 0;
#endif
    cz_mutex_init(&W.bus);
    cz_mutex_init(&W.ioctl_lock);
    cz_waitq_init(&W.credit_wq);
    cz_waitq_init(&W.txq_wq);
    cz_waitq_init(&W.ioctl_wq);
    cz_waitq_init(&W.join_wq);
    cz_waitq_init(&W.scan_wq);
    W.state = CZ_WIFI_OFF;
    W.powersave = true;
    cz_wifi_register_backend(&cyw_ops);
    cz_wifi_register_ext(&cyw_ext);
    if (cz_pm_add_shutdown_hook)
        cz_pm_add_shutdown_hook(cyw_shutdown);
    return 0;
}
CZ_INIT(cyw43_init, CZ_INIT_DRIVER);
