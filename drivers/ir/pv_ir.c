/* Paravirtual infrared (CZ_PLATFORM_EMU, CZPV_F_IR): the host is the remote
 * control in front of the receiver and the device that sees the LED. */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/pv_guest.h>
#include "ir_priv.h"

#define PV_IR ((volatile struct czpv_ir *)cz_pv(CZPV_OFF_IR))

static u32 seen;

static void poll(void)
{
    volatile struct czpv_ir *p = PV_IR;
    if (!p->rx_on || p->rx_seq == seen)
        return;
    seen = p->rx_seq;
    CZ_DMB();
    u32 n = CZ_MIN(p->rx_count, (u32)CZPV_IR_MAX);
    u64 total = 0, now = cz_time_us();
    for (u32 i = 0; i < n; i++)
        total += p->rx[i];
    if (!n || total > now)
        return;
    u64 t = now - total;                       /* the signal ended just now */
    cz_irqflags_t f = cz_irq_save();           /* as from the interrupt handler */
    for (u32 i = 0; i < n; i++) {
        ir_rx_edge(!(i & 1), t);
        t += p->rx[i];
    }
    if (n & 1)
        ir_rx_edge(false, t);                  /* the end of the last mark */
    cz_irq_restore(f);
}

static int pv_rx_start(void)
{
    seen = PV_IR->rx_seq;
    PV_IR->rx_on = 1;
    return 0;
}

static void pv_rx_stop(void) { PV_IR->rx_on = 0; }

static int pv_tx(const u32 *d, int n, u32 hz, int duty)
{
    volatile struct czpv_ir *p = PV_IR;
    u64 total = 0;
    if (n > (int)CZPV_IR_MAX)
        return -CZ_EINVAL;
    for (int i = 0; i < n; i++) {
        p->tx[i] = d[i];
        total += d[i];
    }
    p->tx_count = (u32)n;
    p->tx_hz = hz;
    p->tx_duty = (u32)duty;
    CZ_DMB();
    p->tx_seq++;
    cz_sleep_us(total);
    return 0;
}

static const cz_ir_backend_t pv_backend = { .name = "pv", .rx_start = pv_rx_start, .rx_stop = pv_rx_stop, .tx = pv_tx };

static int pv_ir_init(void)
{
    if (!cz_pv_present() || !(cz_pv_host_features() & CZPV_F_IR))
        return 0;
    cz_pv_set_feature(CZPV_F_IR);
    cz_pv_add_poller(poll);
    cz_ir_register_backend(&pv_backend);
    CZ_LOGI(IR_TAG, "pv infrared");
    return 0;
}
CZ_INIT(pv_ir_init, CZ_INIT_DRIVER);
