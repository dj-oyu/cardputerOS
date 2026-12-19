/* Paravirtual HCI transport (CZ_PLATFORM_EMU): H4 byte streams in the PV
 * window (cz/pv.h struct czpv_bt).  The emulator bridge runs the controller
 * simulator (emu/sim/bt) on the other side of the rings.
 *
 * Protocol (see emu/sim/bt/README.md):
 *   guest sets powered=1 -> bridge resets its controller, then pumps
 *   g2h -> bt_sim_input() and bt_sim_output() -> h2g.  powered=0 stops it. */
#include <string.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include "bt_internal.h"

static bt_h4_rx_t rx;
static cz_waitq_t wq = CZ_WAITQ_INIT(wq);
static volatile bool is_open;

static void pv_bt_poll(void)        /* timer thread, every 10 ms */
{
    if (is_open && cz_pv_ring_avail(&CZ_PV_BT->h2g))
        cz_waitq_wake_all(&wq);
}

static int pv_open(void)
{
    volatile struct czpv_bt *bt = CZ_PV_BT;
    if (!(CZ_PV_HDR->host_features & CZPV_F_BT)) {
        CZ_LOGW(BT_TAG, "emulator bridge has no Bluetooth controller");
        return -CZ_ENODEV;
    }
    if (!bt->h2g.size)
        bt->h2g.size = CZPV_BT_RING_BYTES;
    if (!bt->g2h.size)
        bt->g2h.size = CZPV_BT_RING_BYTES;
    bt->h2g.tail = bt->h2g.head;   /* drop stale controller output */
    bt_h4_reset(&rx);
    CZ_DMB();
    bt->powered = 1;
    cz_pv_set_feature(CZPV_F_BT);
    is_open = true;
    cz_sleep_ms(30);               /* bridge notices the power edge, resets its controller */
    return 0;
}

static void pv_close(void)
{
    is_open = false;
    CZ_PV_BT->powered = 0;
    CZ_DMB();
    cz_waitq_wake_all(&wq);
}

static int pv_send(const u8 *pkt, size_t len)
{
    size_t off = 0;
    u64 t0 = cz_time_ms();
    while (off < len) {
        off += cz_pv_ring_write(&CZ_PV_BT->g2h, CZPV_OFF_BT_G2H, pkt + off, len - off);
        if (off < len) {
            if (!is_open || cz_time_ms() - t0 > 2000)
                return -CZ_ETIMEDOUT;
            cz_sleep_ms(10);
        }
    }
    return (int)len;
}

static int pv_recv(u8 *buf, size_t max, int timeout_ms)
{
    volatile struct czpv_byte_ring *r = &CZ_PV_BT->h2g;
    u64 dl = cz_time_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        while (cz_pv_ring_avail(r)) {
            u8 tmp[256];
            size_t want = bt_h4_want(&rx);
            size_t n = cz_pv_ring_read(r, CZPV_OFF_BT_H2G, tmp, want < sizeof(tmp) ? want : sizeof(tmp));
            size_t used = 0;
            int pl = bt_h4_put(&rx, tmp, n, &used);
            if (pl > 0) {
                if ((size_t)pl > max)
                    continue;               /* cannot happen: max >= BT_H4_MAX */
                memcpy(buf, rx.buf, (size_t)pl);
                return pl;
            }
        }
        if (!is_open)
            return -CZ_ENODEV;
        u64 now = cz_time_ms();
        if (now >= dl)
            return 0;
        cz_waitq_wait(&wq, (int)(dl - now));
    }
}

static const cz_hci_transport_t pv_transport = {
    .name = "pv-h4",
    .open = pv_open,
    .close = pv_close,
    .send = pv_send,
    .recv = pv_recv,
};

void bt_pv_register(void)
{
    if (!cz_pv_present())
        return;
    cz_pv_add_poller(pv_bt_poll);
    cz_bt_register_transport(&pv_transport);
}
