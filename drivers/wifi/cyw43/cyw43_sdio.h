/* SDIO host on the BCM2837 Arasan "EMMC" controller (0x3F300000), routed to
 * the CYW43436 on GPIO34-39 (ALT3).  Hardware only (CZ_PLATFORM_HW).
 * Internal header of drivers/wifi/cyw43. */
#pragma once
#include <cz/types.h>

/* SDIO function numbers */
#define SDIO_FN0 0
#define SDIO_FN1 1
#define SDIO_FN2 2

/* Reset the controller, route the pins, start the clock at init_hz. */
int  sdio_host_init(u32 init_hz);
/* Stop clocks, release pins (pull-down) and the IRQ: lowest power. */
void sdio_host_shutdown(void);
void sdio_host_set_clock(u32 hz);
u32  sdio_host_clock(void);
void sdio_host_set_bus_width4(bool on);
void sdio_host_set_highspeed(bool on);

/* Plain command with R1/R4/R5/R6 response (resp may be NULL). */
int  sdio_cmd(u32 idx, u32 arg, u32 *resp);
/* CMD52: one byte read/write. */
int  sdio_read8(int fn, u32 addr, u8 *val);
int  sdio_write8(int fn, u32 addr, u8 val);
/* CMD53: len bytes. Uses block mode (blksz-sized blocks) for the bulk and a
 * byte-mode transfer for the tail. incr = incrementing address. */
int  sdio_rw_ext(bool write, int fn, u32 addr, bool incr, void *buf, size_t len, u32 blksz);

/* Card (DAT1) interrupt: arm the IRQ; the waitq is woken when it fires. */
void sdio_cardirq_arm(void);
bool sdio_cardirq_pending(void);     /* fired since last arm */
int  sdio_cardirq_wait(int timeout_ms);  /* 0 fired, -CZ_ETIMEDOUT */
void sdio_cardirq_kick(void);        /* wake a waiter (e.g. TX queued) */
u32  sdio_cardirq_count(void);       /* card interrupts seen by the ISR so far */

/* Diagnostics */
extern int cz_wifi_sdio_debug;
void sdio_host_dump(void);
