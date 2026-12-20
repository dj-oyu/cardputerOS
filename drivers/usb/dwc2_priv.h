/* drivers/usb private definitions (DWC2 device-mode driver).
 *
 * Register accesses go through dwc2_rd()/dwc2_wr() so the driver can be
 * compiled on the host against a register-level model of the controller
 * (tests/host/usb_dwc2, built with -DCZ_DWC2_HOST_TEST).                   */
#pragma once
#include <cz/types.h>
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/usb_udc.h>
#include "dwc2_regs.h"

#define DWC2_BASE       ((uintptr_t)CZ_PERIPH_BASE + 0x980000u)   /* bus 0x7E980000 */
#define DWC2_MAX_EPS    16          /* register file limit (EP0..15)            */

#ifdef CZ_DWC2_HOST_TEST
u32  dwc2_rd(u32 off);
void dwc2_wr(u32 off, u32 val);
/* host objects are Mach-O/ELF without the kernel's linker sections */
#undef CZ_INIT
#define CZ_INIT(fn, level) \
    __attribute__((used)) static const cz_initcall_fn __cz_init_##fn = fn
#undef CZ_SHELL_CMD
#define CZ_SHELL_CMD(cmdname, helptext, func) \
    __attribute__((used)) static const cz_shell_cmd_t __cz_cmd_##func = { #cmdname, helptext, func }
#else
#include <cz/mmio.h>
static inline u32 dwc2_rd(u32 off) { return mmio_read32(DWC2_BASE + off); }
static inline void dwc2_wr(u32 off, u32 val) { mmio_write32(DWC2_BASE + off, val); }
#endif

/* services/usb (the UDC dispatcher) is written in parallel: weak reference so
 * the kernel links (and this driver simply stays unregistered) without it.  */
#define DWC2_WEAK_REF __attribute__((weak))

/* ---- FIFO RAM layout (dwc2.c, unit tested) ---------------------------------- */
typedef struct {
    u16 rx;                 /* RX FIFO depth (words) at address 0             */
    u16 tx_start[DWC2_MAX_EPS], tx_depth[DWC2_MAX_EPS];   /* [0] = EP0 FIFO    */
    u8  n_tx;               /* usable dedicated TX FIFOs 1..n_tx               */
    u16 end;                /* first unused word (GDFIFOCFG EPInfoBase)        */
} dwc2_fifo_layout_t;
/* total: GHWCFG3 depth; caps: power-on depths of GRXFSIZ / GNPTXFSIZ /
 * DIEPTXFn (0 = unknown, no cap); n_fifos: GHWCFG4 IN EPs.  0 or -CZ_ENOSPC. */
int  dwc2_fifo_layout(u32 total, u32 cap_rx, u32 cap_ep0, const u16 *cap_tx, unsigned n_fifos,
                      dwc2_fifo_layout_t *out);

/* ---- status for the shell command (dwc2_cmd.c) -------------------------------- */
typedef struct {
    bool started, connected, configured, suspended, bvalid, bvalid_override, force_fs;
    int  speed;
    u8   address;
    u32  snpsid, hwcfg2, hwcfg3, hwcfg4, n_eps, n_fifos;
    dwc2_fifo_layout_t fifo;
    u32  irqs, resets, setups, errors, stalls, timeouts, suspends, disconnects, sessions;
    u32  rx_dropped, ep0_aborts, worker_rounds;
    u64  in_bytes, out_bytes;
    int  last_start_error;
    const char *last_start_step;
} dwc2_status_t;
void dwc2_get_status(dwc2_status_t *st);
const cz_udc_driver_t *dwc2_driver(void);
void dwc2_set_bvalid_override(bool on);   /* applies now and at the next start  */
void dwc2_set_force_fs(bool on);          /* next start: full speed only        */
/* Power the controller on just long enough to read its ID / HW config.
 * -CZ_EBUSY while started.  Fills snpsid/hwcfg* in st.                        */
int  dwc2_probe_ids(dwc2_status_t *st);
/* Register dump (controller must be started). */
void dwc2_dump_regs(cz_tty_t *t);
/* Where does the board's Host/Slave switch point?  (dwc2_host.c)  The ID pin
 * (GOTGCTL.ConIDSts) is not reliable on the Cardputer Zero (it reads high,
 * low and high again in the first 150 ms on Slave), so the answer is the
 * hub: in host mode with port power, the always-powered GL852G shows up as
 * a connection within milliseconds on Host; on Slave a PC (also a host)
 * never does.  Call with the core powered and reset; leaves it reset with
 * the force-mode bits clear.  1 = Host, 0 = Slave, <0 error.               */
int  dwc2_switch_probe(void);

#ifdef CZ_DWC2_HOST_TEST
void      dwc2_test_worker_step(void);   /* one wake-up of the worker thread */
cz_sem_t *dwc2_test_worker_sem(void);
int       dwc2_test_initcall(void);
void      dwc2_test_reset_state(void);   /* forget cached FIFO caps etc.     */
int       dwc2_shell_cmd(cz_tty_t *t, int argc, char **argv);
#endif
