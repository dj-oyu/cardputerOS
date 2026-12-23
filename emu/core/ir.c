/* Simulated infrared (launch mode): the PV device CZPV_F_IR of include/cz/pv.h.
 *
 * There is no remote control to press in front of the emulator, so a demo
 * remote does it: while the guest listens it "presses" a key every 1.5 s, a
 * different NEC code each time.  What the guest sends is only logged.
 * czrun's scripts have their own (tools/emu/czir.py). */
#include <string.h>
#include "internal.h"

#define PRESS_MS 1500
#define NCODES   8

/* NEC, address 0x04, as a receiver module shows it. */
static uint32_t nec_frame(volatile uint32_t *d, unsigned cmd)
{
    uint32_t v = 0x04u | 0xFBu << 8 | cmd << 16 | (~cmd & 0xFFu) << 24, n = 0;
    d[n++] = 9060;
    d[n++] = 4440;
    for (int i = 0; i < 32; i++) {
        d[n++] = 620;
        d[n++] = v >> i & 1 ? 1630 : 500;
    }
    d[n++] = 620;
    return n;
}

int czemu_ir_poll(czemu_ir_t *ir, volatile uint8_t *pv, uint64_t now_ms)
{
    volatile struct czpv_ir *p = (volatile struct czpv_ir *)(pv + CZPV_OFF_IR);
    if (!RD32(&p->rx_on)) {
        ir->next_ms = 0;
    } else if (!ir->next_ms) {
        ir->next_ms = now_ms + PRESS_MS;
    } else if (now_ms >= ir->next_ms) {
        uint32_t n = nec_frame(p->rx, 0x08u + (unsigned)ir->next);
        ir->next = (ir->next + 1) % NCODES;
        ir->next_ms = now_ms + PRESS_MS;
        WR32(&p->rx_count, n);
        CZEMU_BARRIER();
        WR32(&p->rx_seq, RD32(&p->rx_seq) + 1);
    }
    uint32_t seq = RD32(&p->tx_seq);
    int sent = seq != ir->tx_seq && seq != 0;
    ir->tx_seq = seq;
    return sent;
}
