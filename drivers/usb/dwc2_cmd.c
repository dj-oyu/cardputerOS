/* `dwc2` shell command: controller state, statistics, register dump, and a
 * minimal built-in test gadget for hardware bring-up without services/usb.
 *
 *   dwc2                 state + statistics
 *   dwc2 regs            register dump (controller started)
 *   dwc2 probe           power on, read GSNPSID / GHWCFG2-4, power off
 *   dwc2 start [fs]      start the test gadget (vendor class, VID 1209 PID 0001,
 *                        bulk 0x81 = endless source, bulk 0x01 = sink)
 *   dwc2 stop            stop the test gadget
 *   dwc2 bvalid on|off   B-session-valid override (no VBUS sensing)
 *
 * The test gadget drives the driver ops directly (dwc2_driver()), so it and
 * the mass storage gadget (services/usb) exclude each other: whoever starts
 * the controller first owns it, the other gets -CZ_EBUSY.               */
#include <string.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include "dwc2_priv.h"

#define TG_BUF   16384u
#define TG_NREQ  2

static struct {
    bool on;
    int  speed;
    u8   config;
    u8  *mem;
    cz_usb_req_t ep0;
    u8   ep0buf[256];
    cz_usb_req_t in[TG_NREQ], out[TG_NREQ];
    u64  sunk, sourced;
} tg;

static const cz_udc_driver_t *drv(void) { return dwc2_driver(); }

static void put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

static int tg_desc(u8 type, u8 index, int speed, u8 *b)
{
    switch (type) {
    case 1:                                         /* device */
        memset(b, 0, 18);
        b[0] = 18; b[1] = 1; put16(b + 2, 0x0200);
        b[4] = 0xFF;                                /* vendor specific */
        b[7] = 64;
        put16(b + 8, 0x1209); put16(b + 10, 0x0001); put16(b + 12, 0x0001);
        b[14] = 1; b[15] = 2; b[16] = 0; b[17] = 1;
        return 18;
    case 6:                                         /* device qualifier */
        memset(b, 0, 10);
        b[0] = 10; b[1] = 6; put16(b + 2, 0x0200); b[4] = 0xFF; b[7] = 64; b[8] = 1;
        return 10;
    case 2:                                         /* configuration */
    case 7: {                                       /* other speed config */
        u16 mps = (speed == CZ_USB_SPEED_HIGH) == (type == 2) ? 512 : 64;
        u8 *p = b;
        *p++ = 9; *p++ = type; put16(p, 32); p += 2; *p++ = 1; *p++ = 1; *p++ = 0;
        *p++ = 0xC0; *p++ = 50;
        *p++ = 9; *p++ = 4; *p++ = 0; *p++ = 0; *p++ = 2; *p++ = 0xFF; *p++ = 0; *p++ = 0; *p++ = 0;
        *p++ = 7; *p++ = 5; *p++ = 0x81; *p++ = 2; put16(p, mps); p += 2; *p++ = 0;
        *p++ = 7; *p++ = 5; *p++ = 0x01; *p++ = 2; put16(p, mps); p += 2; *p++ = 0;
        return 32;
    }
    case 3: {                                       /* strings */
        static const char *const s[] = { NULL, "CardputerOS", "dwc2 test gadget" };
        if (index == 0) {
            b[0] = 4; b[1] = 3; put16(b + 2, 0x0409);
            return 4;
        }
        if (index >= CZ_ARRAY_SIZE(s))
            return -1;
        int n = 2;
        for (const char *c = s[index]; *c; c++) {
            b[n++] = (u8)*c;
            b[n++] = 0;
        }
        b[0] = (u8)n; b[1] = 3;
        return n;
    }
    default:
        return -1;
    }
}

static void tg_ep0_done(cz_usb_req_t *r) { (void)r; }

static int tg_reply(u32 len, u16 wlen)
{
    memset(&tg.ep0, 0, sizeof(tg.ep0));
    tg.ep0.buf = tg.ep0buf;
    tg.ep0.length = CZ_MIN(len, (u32)wlen);
    tg.ep0.complete = tg_ep0_done;
    return drv()->ep_queue(0x00, &tg.ep0);
}

static void tg_in_done(cz_usb_req_t *r)
{
    if (r->status)
        return;                                     /* shutdown / cancelled */
    tg.sourced += r->actual;
    drv()->ep_queue(0x81, r);
}

static void tg_out_done(cz_usb_req_t *r)
{
    if (r->status)
        return;
    tg.sunk += r->actual;
    r->length = TG_BUF;
    drv()->ep_queue(0x01, r);
}

static void tg_eps(bool on)
{
    drv()->ep_disable(0x81);
    drv()->ep_disable(0x01);
    if (!on)
        return;
    u16 mps = tg.speed == CZ_USB_SPEED_HIGH ? 512 : 64;
    if (drv()->ep_enable(0x81, CZ_USB_EP_BULK, mps) || drv()->ep_enable(0x01, CZ_USB_EP_BULK, mps))
        return;
    for (int i = 0; i < TG_NREQ; i++) {
        cz_usb_req_t *r = &tg.in[i];
        memset(r, 0, sizeof(*r));
        r->buf = tg.mem + (u32)i * TG_BUF;
        r->length = TG_BUF;
        r->complete = tg_in_done;
        drv()->ep_queue(0x81, r);
        r = &tg.out[i];
        memset(r, 0, sizeof(*r));
        r->buf = tg.mem + (u32)(TG_NREQ + i) * TG_BUF;
        r->length = TG_BUF;
        r->complete = tg_out_done;
        drv()->ep_queue(0x01, r);
    }
}

static int tg_setup(void *ctx, const cz_usb_setup_t *s)
{
    (void)ctx;
    if ((s->bmRequestType & 0x60) != 0)
        return -1;                                  /* standard requests only */
    u8 *b = tg.ep0buf;
    switch (s->bRequest) {
    case 6: {                                       /* GET_DESCRIPTOR */
        int n = tg_desc((u8)(s->wValue >> 8), (u8)s->wValue, tg.speed, b);
        return n < 0 ? -1 : tg_reply((u32)n, s->wLength);
    }
    case 9:                                         /* SET_CONFIGURATION */
        if (s->wValue > 1)
            return -1;
        tg.config = (u8)s->wValue;
        tg_eps(tg.config != 0);
        drv()->set_configured(tg.config != 0);
        return 0;
    case 8:                                         /* GET_CONFIGURATION */
        b[0] = tg.config;
        return tg_reply(1, s->wLength);
    case 0:                                         /* GET_STATUS */
        b[0] = b[1] = 0;
        if ((s->bmRequestType & 0x1F) == 2)
            b[0] = drv()->ep_is_halted((u8)s->wIndex) ? 1 : 0;
        else if ((s->bmRequestType & 0x1F) == 0)
            b[0] = 1;                               /* self powered */
        return tg_reply(2, s->wLength);
    case 1:                                         /* CLEAR_FEATURE */
    case 3:                                         /* SET_FEATURE */
        if ((s->bmRequestType & 0x1F) != 2 || s->wValue != 0)
            return -1;
        if ((s->wIndex & 0x7F) == 0)
            return 0;
        return drv()->ep_set_halt((u8)s->wIndex, s->bRequest == 3) ? -1 : 0;
    case 10:                                        /* GET_INTERFACE */
        b[0] = 0;
        return tg_reply(1, s->wLength);
    case 11:                                        /* SET_INTERFACE */
        if (s->wValue)
            return -1;
        tg_eps(tg.config != 0);
        return 0;
    default:
        return -1;
    }
}

static void tg_reset(void *ctx, int speed) { (void)ctx; tg.speed = speed; tg.config = 0; }
static void tg_disconnect(void *ctx) { (void)ctx; tg.config = 0; }

static const cz_usb_gadget_ops_t tg_ops = {
    .reset = tg_reset,
    .disconnect = tg_disconnect,
    .setup = tg_setup,
};

static const char *speed_str(int s)
{
    return s == CZ_USB_SPEED_HIGH ? "high" : s == CZ_USB_SPEED_FULL ? "full" :
           s == CZ_USB_SPEED_LOW ? "low" : "-";
}

static void show_ids(cz_tty_t *t, const dwc2_status_t *st)
{
    cz_tty_printf(t, "GSNPSID %08x  GHWCFG2 %08x  GHWCFG3 %08x  GHWCFG4 %08x\n", st->snpsid,
                  st->hwcfg2, st->hwcfg3, st->hwcfg4);
    if ((st->snpsid & GSNPSID_ID_MASK) != GSNPSID_ID) {
        cz_tty_printf(t, "  no DWC_otg core answers at 0x%08lx\n", (unsigned long)DWC2_BASE);
        return;
    }
    cz_tty_printf(t, "  core %x.%03x, arch %s, %u device EPs, %u TX FIFOs%s, FIFO RAM %u words\n",
                  (st->snpsid >> 12) & 0xFu, st->snpsid & 0xFFFu,
                  (const char *[]){ "slave", "ext-DMA", "int-DMA", "?" }[GHWCFG2_ARCH(st->hwcfg2)],
                  GHWCFG2_NUM_DEV_EP(st->hwcfg2) + 1, GHWCFG4_NUM_IN_EPS(st->hwcfg4),
                  (st->hwcfg4 & GHWCFG4_DED_FIFO_EN) ? " (dedicated)" : " (shared!)",
                  GHWCFG3_DFIFO_DEPTH(st->hwcfg3));
}

static void show_status(cz_tty_t *t)
{
    dwc2_status_t st;
    dwc2_get_status(&st);
    cz_tty_printf(t, "dwc2: %s%s%s%s%s, speed %s, address %u\n", st.started ? "started" : "stopped",
                  st.connected ? ", connected" : "", st.configured ? ", configured" : "",
                  st.suspended ? ", suspended" : "", tg.on ? " (test gadget)" : "",
                  speed_str(st.speed), st.address);
    cz_tty_printf(t, "  B-session %s%s, force full speed %s\n",
                  st.started ? (st.bvalid ? "valid" : "not valid") : "-",
                  st.bvalid_override ? " (override on)" : "", st.force_fs ? "on" : "off");
    if (st.last_start_error)
        cz_tty_printf(t, "  last start failed at '%s': %d\n",
                      st.last_start_step ? st.last_start_step : "?", st.last_start_error);
    if (st.snpsid)
        show_ids(t, &st);
    if (st.fifo.rx)
        cz_tty_printf(t, "  FIFO words: rx %u, ep0 tx %u, tx1 %u, tx2.. %u (x%u), end %u\n",
                      st.fifo.rx, st.fifo.tx_depth[0], st.fifo.tx_depth[1], st.fifo.tx_depth[2],
                      st.fifo.n_tx, st.fifo.end);
    cz_tty_printf(t, "  irqs %u, worker rounds %u, resets %u, setups %u, stalls %u, suspends %u, "
                  "disconnects %u, sessions %u\n", st.irqs, st.worker_rounds, st.resets, st.setups,
                  st.stalls, st.suspends, st.disconnects, st.sessions);
    cz_tty_printf(t, "  errors %u, timeouts %u, rx dropped %u, ep0 aborts %u\n", st.errors,
                  st.timeouts, st.rx_dropped, st.ep0_aborts);
    cz_tty_printf(t, "  bytes in %llu, out %llu", (unsigned long long)st.in_bytes,
                  (unsigned long long)st.out_bytes);
    if (tg.on)
        cz_tty_printf(t, "  (test gadget: sourced %llu, sunk %llu)", (unsigned long long)tg.sourced,
                      (unsigned long long)tg.sunk);
    cz_tty_printf(t, "\n");
}

static int cmd_dwc2(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";
    if (!*sub || !strcmp(sub, "status")) {
        show_status(t);
        return 0;
    }
    if (!strcmp(sub, "regs")) {
        dwc2_dump_regs(t);
        return 0;
    }
    if (!strcmp(sub, "probe")) {
        dwc2_status_t st;
        memset(&st, 0, sizeof(st));
        int r = dwc2_probe_ids(&st);
        if (r == -CZ_EBUSY) {
            cz_tty_printf(t, "controller in use, IDs:\n");
            dwc2_get_status(&st);
        } else if (r) {
            cz_tty_printf(t, "USB power domain: error %d\n", r);
            return 1;
        }
        show_ids(t, &st);
        return 0;
    }
    if (!strcmp(sub, "start")) {
        if (tg.on) {
            cz_tty_printf(t, "test gadget already running\n");
            return 0;
        }
        if (!tg.mem && !(tg.mem = cz_memalign(64, 2u * TG_NREQ * TG_BUF))) {
            cz_tty_printf(t, "out of memory\n");
            return 1;
        }
        dwc2_set_force_fs(argc > 2 && !strcmp(argv[2], "fs"));
        tg.sunk = tg.sourced = 0;
        tg.config = 0;
        tg.speed = CZ_USB_SPEED_UNKNOWN;
        int r = drv()->start(&tg_ops, NULL);
        dwc2_set_force_fs(false);
        if (r) {
            dwc2_status_t st;
            dwc2_get_status(&st);
            cz_tty_printf(t, "start failed: %d (%s) at step '%s'\n", r,
                          r == -CZ_EBUSY ? "controller in use" :
                          r == -CZ_ETIMEDOUT ? "core timeout" : "no device-mode controller",
                          st.last_start_step ? st.last_start_step : "?");
            cz_free(tg.mem);
            tg.mem = NULL;
            return 1;
        }
        tg.on = true;
        cz_tty_printf(t, "test gadget up (1209:0001, bulk 0x81 source / 0x01 sink); "
                      "connect the USB-C port in Slave mode\n");
        return 0;
    }
    if (!strcmp(sub, "stop")) {
        if (!tg.on) {
            cz_tty_printf(t, "test gadget not running\n");
            return 0;
        }
        drv()->stop();
        tg.on = false;
        cz_free(tg.mem);
        tg.mem = NULL;
        cz_tty_printf(t, "stopped (sourced %llu B, sunk %llu B)\n", (unsigned long long)tg.sourced,
                      (unsigned long long)tg.sunk);
        return 0;
    }
    if (!strcmp(sub, "bvalid") && argc > 2) {
        dwc2_set_bvalid_override(!strcmp(argv[2], "on"));
        cz_tty_printf(t, "B-valid override %s\n", !strcmp(argv[2], "on") ? "on" : "off");
        return 0;
    }
    cz_tty_printf(t, "usage: dwc2 [status|regs|probe|start [fs]|stop|bvalid on|off]\n");
    return 1;
}
CZ_SHELL_CMD(dwc2, "USB device controller (DWC2): status, regs, probe, start/stop test gadget",
             cmd_dwc2);

#ifdef CZ_DWC2_HOST_TEST
int dwc2_shell_cmd(cz_tty_t *t, int argc, char **argv) { return cmd_dwc2(t, argc, argv); }
#endif
