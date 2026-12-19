/* Paravirtual NIC for the emulator (CZ_PLATFORM_EMU): Ethernet frames over
 * the shared-memory rings of struct czpv_net (include/cz/pv.h). The host
 * bridge connects them to libslirp. The guest polls the rings from the
 * 10 ms PV poller (timer thread); link state follows czpv_net.link_up.   */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/net.h>
#include <cz/pv_guest.h>
#include "pv_netring.h"

#define RX_BUDGET 64   /* frames per 10 ms poll */

static int pv_tx(cz_netdev_t *dev, const void *frame, size_t len);

static cz_netdev_t pvdev = {
    .name = "pv0",
    .mtu = 1500,
    .tx = pv_tx,
};
static bool pv_link;

/* Called by the net thread outside of lwIP, so it may sleep: when the ring is
 * full, give the host a little time instead of dropping the frame at once
 * (a dropped TCP segment costs a retransmission timeout). */
static int pv_tx(cz_netdev_t *dev, const void *frame, size_t len)
{
    volatile struct czpv_net *n = CZ_PV_NET;
    int r;
    for (int tries = 0;; tries++) {
        r = pvr_put(&n->tx, (volatile u8 *)cz_pv(CZPV_OFF_NET_TX), frame, len);
        if (r != -1 || tries >= 20 || cz_in_irq())
            break;
        cz_sleep_ms(1);
    }
    if (r < 0) {
        n->tx_dropped++;
        return r == -2 ? -CZ_EINVAL : -CZ_EAGAIN;
    }
    return 0;
}

static void pv_net_poll(void)
{
    volatile struct czpv_net *n = CZ_PV_NET;
    bool up = n->link_up != 0;
    if (up != pv_link) {
        pv_link = up;
        cz_netdev_link(&pvdev, up);
    }
    volatile u8 *rxdata = (volatile u8 *)cz_pv(CZPV_OFF_NET_RX);
    for (int i = 0; i < RX_BUDGET; i++) {
        size_t len;
        const volatile u8 *f = pvr_peek(&n->rx, rxdata, &len);
        if (!f)
            break;
        if (len)
            cz_netdev_rx(&pvdev, (const void *)f, len);   /* copies into a pbuf */
        pvr_pop(&n->rx);
    }
}

static int pv_net_init(void)
{
    if (cz_platform() != CZ_PLATFORM_EMU || !(CZ_PV_HDR->host_features & CZPV_F_NET))
        return 0;
    volatile struct czpv_net *n = CZ_PV_NET;
    /* ring geometry: the host normally fills it in; default to the ABI values */
    if (!n->tx.slots)
        n->tx.slots = CZPV_NET_SLOTS;
    if (!n->tx.slot_size)
        n->tx.slot_size = CZPV_NET_SLOT_SIZE;
    if (!n->rx.slots)
        n->rx.slots = CZPV_NET_SLOTS;
    if (!n->rx.slot_size)
        n->rx.slot_size = CZPV_NET_SLOT_SIZE;
    for (int i = 0; i < 6; i++)
        pvdev.mac[i] = n->mac[i];
    if (!(pvdev.mac[0] | pvdev.mac[1] | pvdev.mac[2] | pvdev.mac[3] | pvdev.mac[4] | pvdev.mac[5])) {
        static const u8 def[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };   /* slirp default */
        for (int i = 0; i < 6; i++)
            pvdev.mac[i] = def[i];
    }
    int r = cz_netdev_register(&pvdev);
    if (r < 0) {
        CZ_LOGE("pvnet", "register failed: %d", r);
        return r;
    }
    cz_pv_set_feature(CZPV_F_NET);
    cz_pv_add_poller(pv_net_poll);
    pv_net_poll();
    return 0;
}
CZ_INIT(pv_net_init, CZ_INIT_NET);
