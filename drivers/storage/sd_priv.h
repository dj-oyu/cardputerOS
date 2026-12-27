/* Internal interface between the SD card protocol layer (sd_card.c) and the
 * two host controller drivers (sdhost.c = BCM2835 SDHOST, sdhci.c = Arasan
 * SDHCI "EMMC"), plus the shared DMA / clock / GPIO helpers (sd_util.c).
 * (owner: drivers/storage)                                                  */
#pragma once
#include <cz/types.h>
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/soc.h>

/* ---- commands --------------------------------------------------------------- */
enum {
    SD_RSP_NONE = 0,
    SD_RSP_R1,      /* 48 bit, CRC + index checked (also R6, R7)            */
    SD_RSP_R1B,     /* R1 + busy signalling on DAT0                         */
    SD_RSP_R2,      /* 136 bit (CID / CSD)                                  */
    SD_RSP_R3,      /* 48 bit, no CRC / index (OCR of ACMD41)               */
};
enum { SD_DATA_NONE = 0, SD_DATA_READ = 1, SD_DATA_WRITE = 2 };

typedef struct sd_cmd {
    u8    idx;
    u8    rsp;          /* SD_RSP_*                                          */
    u8    data;         /* SD_DATA_*                                         */
    bool  stop;         /* multi-block: host must issue CMD12 after the data */
    u32   arg;
    /* Response.  R1/R3/R6/R7: resp[0].  R2: the full 128 bit register with
     * resp[0] = bits 31..0 (CRC7 + end bit in bits 7..0), resp[3] = 127..96. */
    u32   resp[4];
    void *buf;
    u32   blksz;
    u32   blocks;
    int   timeout_ms;   /* data / busy timeout, 0 = default                  */
} sd_cmd_t;

/* ---- host controller -------------------------------------------------------------- */
typedef struct sd_host sd_host_t;
typedef struct sd_host_ops {
    const char *name;
    int  (*init)(sd_host_t *h);             /* pins, reset, power, 400 kHz, 1 bit */
    void (*shutdown)(sd_host_t *h);         /* power down (card removed / switch) */
    int  (*cmd)(sd_host_t *h, sd_cmd_t *c); /* 0, -CZ_ETIMEDOUT, -CZ_EIO           */
    u32  (*set_clock)(sd_host_t *h, u32 hz);/* returns the real clock (0 unknown) */
    void (*set_bus_width)(sd_host_t *h, int bits);
    void (*set_high_speed)(sd_host_t *h, bool on);
    void (*gate)(sd_host_t *h, bool on);    /* battery: clock off between requests */
    void (*reset_lines)(sd_host_t *h);      /* error recovery                     */
} sd_host_ops_t;

struct sd_host {
    const sd_host_ops_t *ops;
    int  id;              /* CZ_SD_CTRL_*                                      */
    u32  base_clk;        /* controller input clock (Hz)                       */
    u32  clock;           /* current card clock (Hz)                           */
    int  width;
    bool fw_clock;        /* SDHOST: the firmware programs the divider          */
    bool gated;
    bool use_dma;         /* DMA engine available + enabled                    */
    u32  cdiv;            /* SDHOST: divider for the requested clock            */
    u32  hcfg;            /* SDHOST: SDHCFG shadow                              */
    u32  clkctl;          /* SDHCI: CONTROL1 clock bits shadow                  */
    /* card geometry, set by sd_card.c once known (0 = unknown) */
    u64  card_blocks;     /* capacity in 512-byte sectors                      */
    bool byte_addr;       /* SDSC: data command arguments are byte addresses    */
    /* SDHOST "hazardous sector" quirk state (see sdhost.c) */
    u64  stop_us;         /* when the last CMD12 of a hazardous read completed  */
    u32  stop_delay_us;   /* minimum gap between that CMD12 and the next data cmd */
};

extern const sd_host_ops_t cz_sdhost_ops;
extern const sd_host_ops_t cz_sdhci_ops;

/* ---- shared helpers (sd_util.c) ---------------------------------------------------- */
/* Max blocks per request the card layer issues (DMA CB chain covers this).  */
#define SD_MAX_BLOCKS   256
#define SD_DMA_CB_BYTES (32 * 1024)

/* Wait helpers: short busy-spin first, then sleep in small steps (battery).
 * cond is re-evaluated; returns true when it became true before timeout.   */
typedef bool (*sd_cond_fn)(void *arg);
bool sd_wait(sd_cond_fn cond, void *arg, u32 timeout_us);

/* Wait statistics (`sdinfo`): per wait site, how many waits outlasted the
 * initial spin (slept), the timer sleeps they took, and for interrupt-driven
 * waits how often the controller interrupt (not the fallback timer) ended
 * the wait.  The CPU wakes once per sleep / interrupt: this is what costs
 * battery while the card is busy.                                           */
enum { SDW_CMD, SDW_BUSY, SDW_XFER, SDW_PIO, SDW_READY, SDW_NSITES };
typedef struct { u32 waits, slept, sleeps, irq_waits, irq_wakes, max_us; } sd_wstat_t;
extern sd_wstat_t sd_wstats[SDW_NSITES];
extern const char *const sd_wsite_names[SDW_NSITES];
/* sd_wait() that counts into sd_wstats[site] (site < 0: not counted). */
bool sd_wait_at(int site, sd_cond_fn cond, void *arg, u32 timeout_us);
/* Interrupt-driven wait: spin through the usual latency, then block on wq
 * (woken by the host's ISR) re-checking cond at least every slice_ms in case
 * an interrupt never comes.  Thread context with IRQs enabled only.        */
bool sd_wait_irq(int site, sd_cond_fn cond, void *arg, u32 timeout_us, cz_waitq_t *wq, int slice_ms);
void sd_wstat_note(int site, u64 t0_us, bool slept);   /* for hand-written waits */

/* Host interrupt state for `sdinfo` (SDHOST; zero for hosts without one). */
typedef struct { int irq; bool registered, enabled, use, block; u32 count, empty, storms; } sd_irq_info_t;
void sd_host_irq_info(sd_irq_info_t *o);
void sd_host_irq_use(int mode);   /* `sdinfo irq`: 0 off (poll), 1 busy only, 2 busy + block end */

/* DMA engine (BCM2835 DMA via drivers/soc, optional).  dreq = 11 (EMMC) or
 * 13 (SDHOST), fifo_bus = bus address of the data register.               */
bool sd_dma_available(void);
int  sd_dma_xfer(int dreq, u32 fifo_bus, void *buf, size_t len, bool read, u32 timeout_us);
void sd_dma_disable(void);       /* fall back to PIO after an engine failure */
void sd_dma_restore(void);       /* trust it again (the failure was a pulled card) */

/* VideoCore mailbox helpers (via drivers/soc if present, else the kernel's
 * early polled mailbox).  Return 0 on success.                             */
int  sd_mbox_get_clock(u32 clk_id, u32 *hz);
int  sd_mbox_call(u32 tag, u32 *vals, int nvals);   /* generic one-tag call  */

/* GPIO function select / pulls for pins 48..53 (direct MMIO fallback). */
void sd_gpio_fsel(unsigned pin, unsigned fn);
void sd_gpio_pull(unsigned pin, unsigned pull);

/* Partitions / sector cache (blk.c) */
/* Registers the disk and its partitions.  *changed: other partitions than before. */
int  sd_blk_publish(cz_blockdev_t *disk, bool *changed);
void sd_blk_hide(void);                             /* the card is gone: drop them  */
bool sd_blk_inside(u64 lba, u32 count);             /* within one partition         */
