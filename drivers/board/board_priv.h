/* drivers/board private definitions. */
#pragma once
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>

/* The SoC drivers (drivers/soc) are developed in parallel: reference their
 * functions weakly so this module degrades gracefully (instead of jumping to
 * address 0) while a symbol is missing.  Once drivers/soc provides them these
 * are ordinary calls. */
#define CZ_WEAK_REF __attribute__((weak))
extern int  cz_i2c_write(u8 addr, const u8 *data, size_t len) CZ_WEAK_REF;
extern int  cz_i2c_write_read(u8 addr, const u8 *wdata, size_t wlen, u8 *rdata, size_t rlen) CZ_WEAK_REF;
extern int  cz_i2c_probe(u8 addr) CZ_WEAK_REF;
extern void cz_gpio_pull(unsigned pin, unsigned pull) CZ_WEAK_REF;
extern void cz_gpio_fsel(unsigned pin, unsigned fn) CZ_WEAK_REF;
extern bool cz_gpio_read(unsigned pin) CZ_WEAK_REF;
extern int  cz_gpio_irq(unsigned pin, unsigned edge, cz_gpio_cb_t cb, void *arg) CZ_WEAK_REF;

#define CZ_HAVE(fn) ((fn) != NULL)

#define BOARD_I2C_RETRIES 5

/* I2C helpers with retries (the m5ioe1 MCU may NAK while waking up). */
bool board_i2c_available(void);
int  board_i2c_wr(u8 addr, const u8 *buf, size_t len);
int  board_i2c_wr8(u8 addr, u8 reg, u8 val);
int  board_i2c_rd(u8 addr, u8 reg, u8 *buf, size_t len);
