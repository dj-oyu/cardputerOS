/* Paravirtual window core (guest side).  See include/cz/pv.h for the ABI.
 *
 *  - attaches to the bridge (guest_magic, state BOOT -> RUNNING),
 *  - runs the 10 ms poll timer: heartbeat, wall clock sync, registered
 *    pollers (PV input, net, bt ... drivers), PV console input,
 *  - publishes the idle ratio (czpv_power.idle_permille) once a second,
 *  - SPSC byte ring helpers shared by the PV drivers.
 * Everything is a no-op unless cz_pv_present() (on hardware the window's
 * address range is ordinary heap memory!).
 */
#include <cz/kernel.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include "../../kernel/arch/arch.h"

#define MAX_POLLERS 16
static cz_pv_poll_fn pollers[MAX_POLLERS];
static int npollers;
static cz_timer_t poll_timer;

void cz_pv_add_poller(cz_pv_poll_fn fn)
{
    if (!fn)
        return;
    cz_irqflags_t f = cz_irq_save();
    for (int i = 0; i < npollers; i++) {
        if (pollers[i] == fn) {
            cz_irq_restore(f);
            return;
        }
    }
    if (npollers < MAX_POLLERS)
        pollers[npollers++] = fn;
    else
        CZ_LOGE("pv", "too many pollers");
    cz_irq_restore(f);
}

void cz_pv_set_feature(u32 f)
{
    if (cz_pv_present())
        CZ_PV_HDR->guest_features |= f;
}

void cz_pv_set_state(u32 s)
{
    if (cz_pv_present())
        CZ_PV_HDR->guest_state = s;
}

static void poll_cb(cz_timer_t *t, void *arg)
{
    volatile struct czpv_header *h = CZ_PV_HDR;
    h->guest_heartbeat++;
    static u32 n;
    if ((++n % 100) == 0) {
        if (h->host_unix_time > 1600000000ULL) {
            i64 host = (i64)h->host_unix_time;
            i64 diff = host - cz_wallclock();
            if (diff > 1 || diff < -1)
                cz_wallclock_set(host);
        }
        CZ_PV_POWER->idle_permille = (u32)(1000 - cz_cpu_load());
    }
    cz_console_pv_poll();
    for (int i = 0; i < npollers; i++)
        pollers[i]();
}

void cz_pv_early_init(void)
{
    if (!cz_pv_present())
        return;
    volatile struct czpv_header *h = CZ_PV_HDR;
    h->guest_magic = CZPV_GUEST_MAGIC;
    h->guest_state = CZPV_STATE_BOOT;
    if (h->host_unix_time > 1600000000ULL)
        cz_wallclock_set((i64)h->host_unix_time);
    cz_console_pv_init();
    cz_timer_start(&poll_timer, 10, 10, poll_cb, NULL);
    CZ_LOGI("pv", "emulator bridge detected (features %x)", h->host_features);
}

/* ---- SPSC byte rings ------------------------------------------------------------ */
size_t cz_pv_ring_avail(volatile struct czpv_byte_ring *r)
{
    u32 used = r->head - r->tail;
    return used <= r->size ? used : 0;
}

size_t cz_pv_ring_write(volatile struct czpv_byte_ring *r, u32 data_off, const void *buf, size_t n)
{
    u32 size = r->size;
    if (!size || size > CZPV_SIZE - data_off)
        return 0;
    u32 head = r->head;
    u32 used = head - r->tail;
    if (used > size)
        return 0;                  /* corrupted indices: refuse */
    size_t space = size - used;
    if (n > space)
        n = space;
    volatile u8 *d = (volatile u8 *)cz_pv(data_off);
    const u8 *s = buf;
    u32 pos = head % size;
    for (size_t i = 0; i < n; i++) {
        d[pos] = s[i];
        if (++pos == size)
            pos = 0;
    }
    CZ_DMB();
    r->head = head + (u32)n;
    return n;
}

size_t cz_pv_ring_read(volatile struct czpv_byte_ring *r, u32 data_off, void *buf, size_t n)
{
    u32 size = r->size;
    if (!size || size > CZPV_SIZE - data_off)
        return 0;
    u32 tail = r->tail;
    u32 avail = r->head - tail;
    if (avail > size)
        return 0;
    if (n > avail)
        n = avail;
    CZ_DMB();
    volatile u8 *d = (volatile u8 *)cz_pv(data_off);
    u8 *o = buf;
    u32 pos = tail % size;
    for (size_t i = 0; i < n; i++) {
        o[i] = d[pos];
        if (++pos == size)
            pos = 0;
    }
    CZ_DMB();
    r->tail = tail + (u32)n;
    return n;
}

static int pv_running(void)
{
    cz_pv_set_state(CZPV_STATE_RUNNING);
    return 0;
}
CZ_INIT(pv_running, CZ_INIT_APP);
