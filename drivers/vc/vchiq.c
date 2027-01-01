/* VCHIQ transport driver: the BCM2837 ARM slave side of the VideoCore IV
 * firmware channel (Cardputer Zero, CM0 / BCM2710A1).
 *
 * The wire format mirrors the Broadcom interface as used by both sides of the
 * current Raspberry Pi stack (BSD-licensed reference port studied under
 * build/; this file is our own original implementation - docs/modules/vc.md
 * records the facts and the open questions).  The transport handles:
 *   - slot-zero bring-up + VCHIQ_INIT through the property mailbox tag,
 *   - the ARM doorbell interrupt and remote events,
 *   - VCHIQ_MSG_CONNECT exchange, service OPEN / OPEN_ACK / CLOSE round trips,
 *     small DATA messages both ways, PAUSE answered with RESUME,
 *   - bulk transfers over contiguous ARM memory.
 * While idle the receive thread sleeps on a wait queue that
 * only the doorbell IRQ wakes - no timers, no polling.
 *
 * We are the SLAVE; the firmware owns the master shared state.  Slot memory
 * comes from the non-cacheable DMA pool (phys == virt) and is handed to the
 * firmware as a bus address (bit 30 = L2-uncached alias, the dma-ranges of
 * bcm2837.dtsi).                                                             */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/vchiq.h>
#include <string.h>
#ifndef CZ_VC_HOST_TEST
#include <cz/mmio.h>
#include <cz/soc.h>
#endif
#include "vc_priv.h"

#define VC_TAG          "vchiq"

enum { SVC_FREE = 0, SVC_OPENING, SVC_OPEN, SVC_CLOSESENT, SVC_CLOSED };

enum { VC_BULK_TX = 0, VC_BULK_RX = 1 };   /* direction from OUR viewpoint */

/* One outstanding transfer, completed strictly FIFO by the peer. */
struct vc_bulk_slot {
    volatile int phase;      /* 0 free, 1 waiting for DONE, 2 DONE arrived  */
    volatile int actual;     /* bytes moved, -1 when the peer aborted       */
    cz_waitq_t wq;
};

struct vc_svc {
    volatile int inuse;
    volatile int st;
    u32 fourcc;
    volatile short peer_ver;
    volatile unsigned remoteport;
    cz_waitq_t wq;
    /* Bulk FIFOs (four per direction, like VCHIQ_NUM_SERVICE_BULKS).  A
     * timeout or an abort leaves that direction unsynchronised, so we refuse
     * further transfers on it instead of guessing which DONE is whose.     */
    struct vc_bulk_slot bulk[2][VC_BULK_MAX_INFLIGHT];
    volatile int bulk_ins[2];            /* queued / completed cursors      */
    volatile int bulk_fin[2];
    volatile int bulk_stuck[2];
    cz_mutex_t bulk_mx;                  /* one issuer per direction: the   */
    cz_waitq_t bulk_space_wq;            /* room in a full FIFO             */
    /* rx ring: filled by the receive path, taken by cz_vchiq_recv */
    volatile int head, tail;
    struct {
        volatile unsigned len;
        volatile u32 msgid;
        u8 b[VC_SVC_MSG_MAX];
    } m[VC_RX_RING];
};

static struct {
    volatile int state;                  /* cz_vchiq_state_t                  */
    volatile int last_error;
    cz_mutex_t lock;                     /* transport + handshake + open/close*/
    cz_mutex_t tx_lock;                  /* one writer into the slave stream  */
    cz_mutex_t recycle_lock;             /* consumer pushes onto peer recycle */
    void *mem;                           /* slot-zero page + 64 data slots    */
    u32 bus;
    size_t bytes;                        /* slots + bulk fragment pool        */
    cz_vc_slot_zero_t *sz;
    /* private producer cursors; the shared tx_pos is written at publish only */
    u32 tx_pos;
    char *tx_slot;
    int slot_queue_available;            /* queue positions the peer made good */
    /* private consumer cursors */
    u32 rx_pos;
    const char *rx_slot;
    cz_vc_slot_info_t *rx_info;
    bool connect_sent;
    volatile bool peer_connected;
    volatile short peer_version;
    volatile bool rx_alive;
    cz_thread_t *rx_thread;
    cz_waitq_t rx_wq, connect_wq, tx_avail_wq;
    volatile unsigned doorbells_gpu, doorbells_basic;
    bool mbox_ok;                      /* VCHIQ_INIT accepted by the firmware */
    struct vc_svc svc[VC_NUM_SVC];
} vst;

/* Zero-initialised cz_mutex_t / cz_waitq_t are valid (include/cz/kernel.h),
 * so this whole static needs no sync bootstrap.                            */

static cz_vc_slot_zero_t *sz(void) { return vst.sz; }

static const char *svc_payload(const cz_vc_header_t *h)
{
    return (const char *)h + sizeof(cz_vc_header_t);
}

/* ---- remote events ----------------------------------------------------------
 * Upstream semantics kept exactly: a waiter sets armed before sleeping and
 * clears it afterwards (with barriers); the signalling side fires and rings
 * the doorbell only while armed; the doorbell handler re-fires every
 * fired+armed pair so a lost doorbell can never strand a waiter.          */

static void vc_signal_remote(cz_vc_remote_event_t *ev)
{
    VC_WMB();
    ev->fired = 1;                          /* the field lives in the PEER's state */
    VC_DSB();
    /* Ring even when the peer has not armed: start_x firmware's VCHIQ stub
     * fires our trigger without ever arming its own, so an ARM that only
     * rang on armed would never get its messages consumed (verified on the
     * CM0).  Upstream keeps the armed test; we observed it deadlocks here. */
    vc_hw_wr(VC_BELL2, 0);                  /* interrupt the VPU slot handler      */
}

static void vc_poll_local_events(void)      /* [IRQ] */
{
    const cz_vc_shared_state_t *l = &vst.sz->slave;
    if ((l->trigger.fired && l->trigger.armed) ||
        (l->recycle.fired && l->recycle.armed))
        cz_waitq_wake_all(&vst.rx_wq);
}

void vc_doorbell_irq(int irq, void *arg)    /* [IRQ]; host tests call it too */
{
    (void)arg;
    u32 st = vc_hw_rd(VC_BELL0);            /* reading acknowledges the bell */
    if (irq == VC_IRQ_BASIC_BIT2)
        vst.doorbells_basic++;
    else
        vst.doorbells_gpu++;
    if (st & VC_ARM_DS_ACTIVE)
        vc_poll_local_events();
}

/* ---- transport ------------------------------------------------------------ */

#ifndef CZ_VC_HOST_TEST
int vc_hw_mbox_vchiq_init(u32 bus)      /* kernel glue; host tests use mock_vpu */
{
    u32 v = bus;
    int r = cz_mbox_call_tag(VC_MBOX_TAG_VCHIQ_INIT, &v, 4, 4);
    if (r < 0)
        return r;
    /* Linux demands the firmware zero the value; this firmware echoes the
     * base back unchanged when it accepts it - accept either form and keep
     * the echo for diagnostics.                                       */
    CZ_LOGD(VC_TAG, "VCHIQ_INIT answered (value 0x%08x, %d bytes)", v, r);
    return 0;
}

/* Bring-up probe: ask the firmware what it does with ALLOCATE_MEMORY /
 * LOCK_MEMORY for a buffer of `bytes`.  Answers land in out[0..3].      */
int vc_hw_fw_probe(u32 bytes, u32 align, u32 out[4])
{
    u32 buf[2];
    memset(out, 0, 16);
    buf[0] = align;
    buf[1] = bytes;
    int r = cz_mbox_call_tag(VC_MBOX_TAG_ALLOCATE, buf, 8, 8);
    out[0] = buf[0];
    out[1] = buf[1];
    if (r < 0)
        return r;
    buf[0] = out[0]; /* handle from ALLOCATE_MEMORY */
    buf[1] = 0;
    r = cz_mbox_call_tag(VC_MBOX_TAG_LOCK, buf, 8, 8);
    out[2] = buf[0];
    out[3] = buf[1];
    return r;
}

void vc_hw_irq_attach(void (*h)(int, void *))
{
    /* Only the BCM2835 basic-block bit 2 doorbell is attached - in our IRQ
     * numbering (kernel/core/irq.c) that is 64 + 2 = 66, matching the
     * Raspberry Pi device tree binding of the VCHIQ doorbell.  Measured on
     * the CM0 with the fixed ABI: every real peer message woke us here.
     * The speculative bank-1 line 2 attach of earlier runs only produced a
     * stuck-pending storm (~200 re-dispatches/s while idle, docs/modules/
     * vc.md), so it is gone; pending noise on a disabled line is inert. */
    int r = cz_irq_register(VC_IRQ_BASIC_BIT2, h, NULL);
    if (r < 0)
        CZ_LOGW(VC_TAG, "doorbell IRQ attach failed (%d)", r);
}
#endif

static void vc_init_slots(void *mem, size_t bytes, u32 mem_bus)
{
    /* Exact layout math of the BCM283x interface: slot-zero lives in slot
     * index 0 (1288 B <= one slot); the 64 data slots that follow split
     * evenly between master (VPU) and slave (us), with one sync slot each. */
    cz_vc_slot_zero_t *s = (cz_vc_slot_zero_t *)mem;
    memset(mem, 0, bytes);
    s->magic = (int)VC_MAGIC;
    s->version = VC_VERSION;
    s->version_min = VC_VERSION_MIN;
    s->slot_zero_size = (int)sizeof(cz_vc_slot_zero_t);
    s->slot_size = (int)VC_SLOT_SIZE;
    s->max_slots = VC_MAX_SLOTS;
    s->max_slots_per_side = VC_MAX_SLOTS_PER_SIDE;

    const int half = VC_NUM_DATA_SLOTS / 2;              /* 32 per side     */
    s->master.slot_sync = 1;
    s->master.slot_first = 2;
    s->master.slot_last = s->master.slot_sync + half - 1;   /* 2..32       */
    s->slave.slot_sync = 1 + half;                          /* 33          */
    s->slave.slot_first = s->slave.slot_sync + 1;           /* 34..64      */
    s->slave.slot_last = s->slave.slot_sync + half - 1;

    /* The bulk fragment pool sits right after the slots and is published
     * exactly like upstream.  Control traffic never touches it; the chain of
     * fragment bus addresses is the firmware's free list for bulk writes
     * into ARM memory (M2).                                           */
    char *frags = VC_SLOT_DATA(mem, VC_TOTAL_SLOTS);
    u32 frags_bus = mem_bus + VC_TOTAL_SLOTS * VC_SLOT_SIZE;
    s->platform_data[0] = (int)frags_bus;
    s->platform_data[1] = VC_MAX_FRAGMENTS;
    for (int i = 0; i < VC_MAX_FRAGMENTS - 1; i++)
        *(volatile u32 *)(frags + (size_t)i * VC_FRAG_BYTES) =
            frags_bus + (u32)((i + 1) * VC_FRAG_BYTES);
    *(volatile u32 *)(frags + (size_t)(VC_MAX_FRAGMENTS - 1) * VC_FRAG_BYTES) = 0;
}

/* ---- bulk support (M3): page lists and the zero-length scratch -------------
 * Both live inside the one transport allocation, after the fragment pool the
 * firmware owns.  Nothing here is ever dereferenced by us from a VideoCore
 * address: our own memory only, published as CZ_PHYS_TO_BUS().            */
#define VC_PL_POOL_BYTES ((size_t)VC_NUM_SVC * 2 * VC_BULK_MAX_INFLIGHT * VC_PL_BLOCK_BYTES)
#define VC_NULL_BULK_BYTES VC_PL_BLOCK_BYTES

static size_t pl_pool_off(void)
{
    return (size_t)VC_TOTAL_SLOTS * VC_SLOT_SIZE + (size_t)VC_MAX_FRAGMENTS * VC_FRAG_BYTES;
}
static char *pl_pool(void) { return (char *)vst.mem + pl_pool_off(); }
static char *null_bulk(void) { return pl_pool() + VC_PL_POOL_BYTES; }

static vc_pagelist_t *vc_pl_at(struct vc_svc *s, int dir, unsigned slot)
{
    size_t idx = (size_t)(s - vst.svc) * 2u + (size_t)dir;
    return (vc_pagelist_t *)(pl_pool() + (idx * VC_BULK_MAX_INFLIGHT + slot) * VC_PL_BLOCK_BYTES);
}

static u32 vc_pl_bus_at(struct vc_svc *s, int dir, unsigned slot)
{
    size_t idx = (size_t)(s - vst.svc) * 2u + (size_t)dir;
    return vst.bus + (u32)(pl_pool_off() +
                           (idx * VC_BULK_MAX_INFLIGHT + slot) * VC_PL_BLOCK_BYTES);
}

static u32 vc_null_bulk_bus(void) { return vst.bus + (u32)(pl_pool_off() + VC_PL_POOL_BYTES); }

/* A fresh service starts with clean bulk FIFOs (the rings are static). */
static void svc_bulk_reset(struct vc_svc *s)
{
    for (int dir = 0; dir < 2; dir++) {
        for (int i = 0; i < VC_BULK_MAX_INFLIGHT; i++) {
            s->bulk[dir][i].phase = 0;
            s->bulk[dir][i].actual = 0;
        }
        s->bulk_ins[dir] = s->bulk_fin[dir] = 0;
        s->bulk_stuck[dir] = 0;
    }
}

/* Fill one page list for a contiguous range: the reference driver's 32-bit
 * block form, where each entry is the page address with page_count-1 packed
 * into its low byte.  Runs are capped at VC_PL_PAGES_PER_BLOCK pages and at
 * the four entries the struct holds, so an impossible size is refused rather
 * than silently truncated.                                                */
static unsigned vc_pl_fill(vc_pagelist_t *pl, u32 bus, u32 len, int dir)
{
    u32 off = bus & VC_PAGE_MASK;
    u32 pages = (off + len + VC_PAGE_SIZE - 1u) >> VC_PAGE_SHIFT;
    if (!pages || pages > VC_PL_PAGES_PER_BLOCK * 4u)
        return 0;
    pl->length = len;
    pl->type = (u16)(dir == VC_BULK_TX ? VC_PAGELIST_WRITE : VC_PAGELIST_READ);
    pl->offset = (u16)off;
    u32 base = bus & ~VC_PAGE_MASK;
    unsigned n = 0;
    while (pages) {
        u32 take = pages > VC_PL_PAGES_PER_BLOCK ? VC_PL_PAGES_PER_BLOCK : pages;
        pl->addrs[n++] = (base & ~VC_PAGE_MASK) | (take - 1u);
        base += take << VC_PAGE_SHIFT;
        pages -= take;
    }
    return n;
}

/* Seed our published slot queue with the whole slave data-slot range so the
 * first messages need no recycle round trip (upstream does the same when it
 * initialises its state), and line up the peer's recycle cursor with ours. */
static void vc_seed_tx(void)
{
    int n = 0;
    for (int i = sz()->slave.slot_first; i <= sz()->slave.slot_last; i++) {
        sz()->slave.slot_queue[n & VC_SLOT_QUEUE_MASK] = i;
        n++;
    }
    vst.slot_queue_available = n;                       /* 31             */
    sz()->slave.slot_queue_recycle = n;
    vst.tx_pos = 0;
    vst.tx_slot = NULL;
    vst.rx_pos = 0;
    vst.rx_slot = NULL;
    vst.rx_info = NULL;
    /* Each side marks its OWN state initialised, like upstream does before
     * the VCHIQ_INIT mailbox call; the firmware waits for ours as it marks
     * master.initialised in return.                                   */
    sz()->slave.initialised = 1;
    /* Some firmware revisions do not seed their own master slot queue before
     * they start the slot handler; they just signal our trigger and wait.
     * Seed the master range too (indices 2..32, cursor 31) - identical to
     * what the firmware writes when it does seed itself, so both sides stay
     * byte-consistent.                                                */
    for (int i = sz()->master.slot_first; i <= sz()->master.slot_last; i++)
        sz()->master.slot_queue[(i - sz()->master.slot_first) & VC_SLOT_QUEUE_MASK] = i;
    sz()->master.slot_queue_recycle =
        sz()->master.slot_last - sz()->master.slot_first + 1;
    /* Sync-mode plumbing the firmware expects at start-of-day: the sync slot
     * begins empty (a PADDING header) and our sync_release event is already
     * signalled locally.  We do not answer sync queries in M1.         */
    {
        volatile cz_vc_header_t *sh =
            (volatile cz_vc_header_t *)VC_SLOT_DATA(vst.mem, sz()->slave.slot_sync);
        sh->msgid = 0;                      /* VC_MSGID_PADDING is literal 0 */
        sh->size = 0;
        sz()->slave.sync_release.fired = 1;
    }
    sz()->slave.debug[0] = VC_DEBUG_MAX;      /* DEBUG_ENTRIES entry, upstream */
    VC_WMB();
}

int vc_transport_init(void)
{
    if (vst.mem && vst.mbox_ok)
        return 0;
    if (cz_platform() != CZ_PLATFORM_HW) {
        vst.state = CZ_VCHIQ_EMULATED;
        vst.last_error = -CZ_ENODEV;
        return -CZ_ENODEV;
    }
    if (!vst.mem) {
        size_t slotb = (size_t)VC_TOTAL_SLOTS * VC_SLOT_SIZE;
        size_t fragb = (size_t)VC_MAX_FRAGMENTS * VC_FRAG_BYTES;
        size_t bulkb = VC_PL_POOL_BYTES + VC_NULL_BULK_BYTES;    /* M3 bulk  */
        void *mem = cz_dma_alloc(slotb + fragb + bulkb, VC_SLOT_SIZE);  /* page aligned */
        if (!mem)
            return -CZ_ENOMEM;
        vst.mem = mem;
        vst.bytes = slotb + fragb + bulkb;
        vst.bus = VC_BUS(mem);
        vst.sz = (cz_vc_slot_zero_t *)mem;
        vc_init_slots(mem, vst.bytes, vst.bus);
        vc_seed_tx();
        VC_DSB();                            /* slot zero visible to the VPU */
    }

    /* Retryable: a failed mailbox call leaves the allocation in place so
     * `vchiq init` only has to redo the handshake with the firmware.     */
    int r = vc_hw_mbox_vchiq_init(vst.bus);
    if (r < 0) {
        CZ_LOGE(VC_TAG, "VCHIQ_INIT mailbox failed (%d)", r);
        vst.last_error = r;
        return r;
    }
    vst.mbox_ok = true;
    vc_hw_irq_attach(vc_doorbell_irq);
    vst.state = CZ_VCHIQ_TRANSPORT;
    vst.last_error = 0;
    CZ_LOGI(VC_TAG, "transport up: slots bus 0x%08x (%u KiB)",
            (unsigned)vst.bus, (unsigned)(vst.bytes >> 10));
    return 0;
}

int vc_wait_peer_initialised(int timeout_ms)
{
    /* The firmware marks master.initialised once it has accepted VCHIQ_INIT.
     * This bounded retry runs only while a connect is in flight - never an
     * idle timer. */
    const int step = 5;
    int waited = 0;
    while (!sz()->master.initialised) {
        if (timeout_ms >= 0 && waited >= timeout_ms)
            return -CZ_ETIMEDOUT;
        cz_sleep_ms(step);
        waited += step;
    }
    return 0;
}

/* ---- transmit -------------------------------------------------------------
 * Mirrors reserve_space + queue_message of the BCM283x interface: a private
 * byte cursor; a PADDING header that exactly fills the slot when a message
 * would cross its end; flush-and-signal when the next queue position has no
 * recycled slot yet; publish the shared tx_pos last, then fire the peer's
 * trigger event.                                                        */

static char *vc_reserve(unsigned stride, int timeout_ms)
{
    u32 pos = vst.tx_pos;
    unsigned space = VC_SLOT_SIZE - (pos & VC_SLOT_MASK);
    if (stride > space) {
        /* Would straddle the slot end: write a padding message that consumes
         * exactly what is left and continue on the next slot.           */
        cz_vc_header_t *pad = (cz_vc_header_t *)(vst.tx_slot + (pos & VC_SLOT_MASK));
        pad->msgid = (int)VC_MSGID_PADDING;
        pad->size = space - sizeof(cz_vc_header_t);
        pos += space;
    }
    if ((pos & VC_SLOT_MASK) == 0) {
        /* Fresh slot needed for queue position q: valid while the peer has
         * made that entry good (init seeding or a recycle push).       */
        int q = (int)(pos / VC_SLOT_SIZE);
        while (q >= vst.slot_queue_available) {
            sz()->slave.tx_pos = (int)pos;       /* flush: nothing new here */
            VC_WMB();
            vc_signal_remote(&sz()->master.trigger);
            if (cz_wait_event(&vst.tx_avail_wq, vst.slot_queue_available > q, timeout_ms) < 0)
                return NULL;                       /* would block / timeout */
        }
        int idx = sz()->slave.slot_queue[q & VC_SLOT_QUEUE_MASK];
        vst.tx_slot = VC_SLOT_DATA(vst.mem, idx);
    }
    vst.tx_pos = pos + stride;                    /* private until published */
    return vst.tx_slot + (pos & VC_SLOT_MASK);
}

int vc_queue_message(unsigned msgid, const void *payload, unsigned size, int timeout_ms)
{
    if (size > VC_SLOT_SIZE - sizeof(cz_vc_header_t))
        return -CZ_EINVAL;
    if (size && !payload)
        return -CZ_EINVAL;
    unsigned stride = vc_calc_stride(size);
    cz_mutex_lock(&vst.tx_lock);
    char *where = vc_reserve(stride, timeout_ms);
    if (!where) {
        cz_mutex_unlock(&vst.tx_lock);
        return -CZ_EAGAIN;
    }
    if (size)
        memcpy(where + sizeof(cz_vc_header_t), payload, size);
    cz_vc_header_t *h = (cz_vc_header_t *)where;
    h->msgid = (int)msgid;
    h->size = size;
    VC_WMB();                                    /* content before the cursor */
    sz()->slave.tx_pos = (int)vst.tx_pos;       /* publish last              */
    VC_WMB();
    cz_mutex_unlock(&vst.tx_lock);
    vc_signal_remote(&sz()->master.trigger);
    return 0;
}

/* ---- receive --------------------------------------------------------------
 * parse_rx_slots mirror: follow master.tx_pos; pick slots through the peer's
 * slot_queue; one base reference per slot (slots[].use_count); dispatch;
 * release when a slot is fully consumed.  Recycle mirror of
 * process_free_queue: recycled TX slot indexes arrive on OUR queue.     */

static void vc_release_rx(cz_vc_slot_info_t *info)
{
    unsigned idx = (unsigned)(info - vst.sz->slots);
    cz_mutex_lock(&vst.recycle_lock);
    info->release_count++;
    if (info->release_count == info->use_count) {
        VC_RMB();                               /* nothing read after reuse  */
        int pos = sz()->master.slot_queue_recycle;
        sz()->master.slot_queue[pos & VC_SLOT_QUEUE_MASK] = (int)idx;
        sz()->master.slot_queue_recycle = pos + 1;
        vc_signal_remote(&sz()->master.recycle);
    }
    cz_mutex_unlock(&vst.recycle_lock);
}

static void vc_svc_put_msg(struct vc_svc *s, u32 msgid, const char *data, unsigned len)
{
    int next = (s->head + 1) % VC_RX_RING;
    if (next == s->tail) {                      /* ring full: drop loudly    */
        CZ_LOGW(VC_TAG, "svc %u rx ring full (msgid 0x%08x)",
               (unsigned)(s - vst.svc), msgid);
        return;
    }
    unsigned n = len > VC_SVC_MSG_MAX ? VC_SVC_MSG_MAX : len;
    memcpy(s->m[s->head].b, data, n);           /* copy from the uncached pool */
    s->m[s->head].msgid = msgid;
    s->m[s->head].len = n;                      /* publish the entry         */
    VC_WMB();
    s->head = next;
    cz_waitq_wake_all(&s->wq);
}

/* ---- dispatch handlers ----------------------------------------------------
 * One small handler per message type; vc_dispatch just unpacks the msgid
 * and drives a plain switch.  Every wire side effect is unchanged.   */

static struct vc_svc *svc_at_port(unsigned dst)
{
    return dst < VC_NUM_SVC ? &vst.svc[dst] : NULL;
}

static void hdl_connect(void)
{
    /* version_common: the slot-zero version word as it stands when the
     * peer's CONNECT lands (the firmware republishes its own version). */
    vst.peer_version = (short)sz()->version;
    vst.peer_connected = true;
    if (vst.state == CZ_VCHIQ_CONNECTING || vst.state == CZ_VCHIQ_TRANSPORT)
        vst.state = CZ_VCHIQ_CONNECTED;
    cz_waitq_wake_all(&vst.connect_wq);
    CZ_LOGI(VC_TAG, "peer CONNECT (version %d)", (int)vst.peer_version);
}

static void hdl_openack(unsigned dst, unsigned src, const char *data,
                        unsigned size)
{
    struct vc_svc *s = svc_at_port(dst);
    if (!s || !s->inuse || s->st != SVC_OPENING ||
        size < sizeof(cz_vc_openack_payload_t)) {
        CZ_LOGW(VC_TAG, "OPEN_ACK for unknown port %u", dst);
        return;
    }
    short pv;
    memcpy(&pv, data, sizeof(pv));
    s->peer_ver = pv;
    s->remoteport = src;
    s->st = SVC_OPEN;
    cz_waitq_wake_all(&s->wq);
}

/* Our own CLOSE came back: the peer acknowledged it. */
static void hdl_close_acked(struct vc_svc *s)
{
    s->st = SVC_CLOSED;
    cz_waitq_wake_all(&s->wq);
}

/* Unsolicited close of an open service: drop the entry right away, then
 * echo CLOSE back.  The wire protocol has no dedicated close acknowledge -
 * the reply is a second CLOSE travelling the other way.  The echo goes out
 * AFTER the entry is freed (that order matters).                        */
static void hdl_close_unsolicited(struct vc_svc *s, unsigned dst, unsigned src)
{
    unsigned myport = dst, peerport = src;
    s->st = SVC_FREE;
    s->inuse = 0;
    cz_waitq_wake_all(&s->wq);
    int r = vc_queue_message(VC_MAKE_MSG(VC_MSG_CLOSE, myport, peerport), NULL, 0, 100);
    if (r < 0)
        CZ_LOGW(VC_TAG, "close echo failed (%d)", r);
}

static void hdl_close(unsigned dst, unsigned src)
{
    struct vc_svc *s = svc_at_port(dst);
    if (!s || !s->inuse)
        return;                              /* nothing of ours there      */
    if (s->st == SVC_CLOSESENT)              /* our close acknowledged      */
        hdl_close_acked(s);
    else
        hdl_close_unsolicited(s, dst, src);
}

static void hdl_data(unsigned dst, u32 msgid, const char *data, unsigned size)
{
    struct vc_svc *s = svc_at_port(dst);
    if (!s || !s->inuse || s->st != SVC_OPEN) {
        CZ_LOGW(VC_TAG, "DATA for port %u not open", dst);
        return;
    }
    vc_svc_put_msg(s, msgid, data, size);
}

static void hdl_pause(void)
{
    /* Never let the VPU wait on us: answer RESUME right away. */
    if (vc_queue_message(VC_MAKE_MSG(VC_MSG_RESUME, 0, 0), NULL, 0, 100) < 0)
        CZ_LOGW(VC_TAG, "PAUSE answered late");
}

/* A bulk DONE has no id: the peer completes each direction strictly FIFO, so
 * the oldest waiting slot is the one that just finished (upstream advances
 * remote_insert and takes queue->bulks[remote_insert & 3] the same way).  */
static void hdl_bulk_done(unsigned dst, unsigned type, const char *data, unsigned size)
{
    struct vc_svc *s = svc_at_port(dst);
    int dir = type == VC_MSG_BULK_RX_DONE ? VC_BULK_RX : VC_BULK_TX;
    if (!s || !s->inuse) {
        CZ_LOGW(VC_TAG, "bulk %s-done for unknown port %u",
                dir == VC_BULK_RX ? "rx" : "tx", dst);
        return;
    }
    if (s->bulk_fin[dir] == s->bulk_ins[dir]) {
        CZ_LOGW(VC_TAG, "unexpected bulk %s-done on port %u (nothing waiting)",
                dir == VC_BULK_RX ? "rx" : "tx", dst);
        return;
    }
    if (size < VC_BULK_DONE_BYTES) {
        CZ_LOGW(VC_TAG, "short bulk-done payload %u on port %u", size, dst);
        return;
    }
    int actual;
    memcpy(&actual, data, sizeof(actual));
    struct vc_bulk_slot *e = &s->bulk[dir][s->bulk_fin[dir] & (VC_BULK_MAX_INFLIGHT - 1)];
    if (e->phase != 1) {
        /* A DONE that arrives after we gave up on this slot is not ours; the
         * direction is already marked stuck, so drop it instead of writing a
         * slot somebody else just borrowed.                               */
        CZ_LOGW(VC_TAG, "late bulk-done on port %u dir %d (slot phase %d)",
                dst, dir, e->phase);
        return;
    }
    e->actual = actual;
    VC_WMB();
    e->phase = 2;                       /* publish before the cursor moves   */
    s->bulk_fin[dir]++;
    cz_waitq_wake_all(&e->wq);
    cz_waitq_wake_all(&s->bulk_space_wq);   /* room for a pipelined sender   */
}

static void vc_dispatch(cz_vc_header_t *h, unsigned size)
{
    unsigned msgid = (unsigned)h->msgid;
    unsigned type = VC_MSG_TYPE(msgid);
    unsigned src = VC_MSG_SRCPORT(msgid);
    unsigned dst = VC_MSG_DSTPORT(msgid);
    const char *data = svc_payload(h);

    switch (type) {
    case VC_MSG_CONNECT:
        hdl_connect();
        break;
    case VC_MSG_OPENACK:
        hdl_openack(dst, src, data, size);
        break;
    case VC_MSG_CLOSE:
        hdl_close(dst, src);
        break;
    case VC_MSG_DATA:
        hdl_data(dst, msgid, data, size);
        break;
    case VC_MSG_PAUSE:
        hdl_pause();
        break;
    case VC_MSG_BULK_TX_DONE:
    case VC_MSG_BULK_RX_DONE:
        hdl_bulk_done(dst, type, data, size);
        break;
    case VC_MSG_PADDING:
        break;
    default:
        CZ_LOGD(VC_TAG, "msg type %u ignored (msgid 0x%08x)", type, msgid);
        break;
    }
}

static void vc_rx_drain(void)
{
    cz_vc_shared_state_t *peer = &sz()->master;
    for (;;) {
        u32 tx = (u32)peer->tx_pos;                 /* snapshot per pass     */
        while (vst.rx_pos != tx) {
            if (!vst.rx_slot) {                     /* slot boundary reached */
                u32 q = vst.rx_pos / VC_SLOT_SIZE;
                unsigned idx = (unsigned)peer->slot_queue[q & VC_SLOT_QUEUE_MASK];
                vst.rx_slot = VC_SLOT_DATA(vst.mem, idx);
                vst.rx_info = &sz()->slots[idx];
                vst.rx_info->use_count = 1;         /* one reference per slot */
                vst.rx_info->release_count = 0;
            }
            cz_vc_header_t *h =
                (cz_vc_header_t *)(vst.rx_slot + (vst.rx_pos & VC_SLOT_MASK));
            unsigned size = h->size;
            if ((int)size < 0 || size > VC_SLOT_SIZE - sizeof(cz_vc_header_t)) {
                CZ_LOGE(VC_TAG, "bad message size %u at rx_pos 0x%x - stopping",
                        size, (unsigned)vst.rx_pos);
                vst.state = CZ_VCHIQ_FAILED;
                vst.last_error = -CZ_EIO;
                return;
            }
            vc_dispatch(h, size);
            vst.rx_pos += vc_calc_stride(size);
            if ((vst.rx_pos & VC_SLOT_MASK) == 0) { /* the slot is fully read */
                vc_release_rx(vst.rx_info);
                vst.rx_slot = NULL;
                vst.rx_info = NULL;
            }
        }
        if ((u32)peer->tx_pos == tx)
            break;                                  /* caught up             */
    }
}

static void vc_recycle_drain(void)
{
    /* The peer writes recycled slave-slot indexes into OUR slot_queue and
     * advances our slot_queue_recycle field.                          */
    while (vst.slot_queue_available != sz()->slave.slot_queue_recycle) {
        int idx = sz()->slave.slot_queue[vst.slot_queue_available & VC_SLOT_QUEUE_MASK];
        vst.slot_queue_available++;
        VC_RMB();                                   /* index before any reuse */
        (void)idx;              /* no quota bookkeeping in M1 (see vc.md)     */
        cz_waitq_wake_all(&vst.tx_avail_wq);       /* unblock senders         */
    }
}

void vc_pump_rx(void)
{
    for (;;) {
        bool fired_t = sz()->slave.trigger.fired != 0;
        bool fired_r = sz()->slave.recycle.fired != 0;
        if (!fired_t && !fired_r)
            break;
        sz()->slave.trigger.fired = 0;            /* consume, then drain     */
        sz()->slave.recycle.fired = 0;
        VC_RMB();
        vc_rx_drain();
        vc_recycle_drain();
    }
}

#ifndef CZ_VC_HOST_TEST
static void vc_rx_thread(void *arg)
{
    (void)arg;
    while (vst.rx_alive) {
        /* remote_event_wait merged for trigger + recycle: arm first (the
         * doorbell only interrupts while armed), re-check, then block.  */
        sz()->slave.trigger.armed = 1;
        sz()->slave.recycle.armed = 1;
        VC_DSB();
        cz_wait_event(&vst.rx_wq,
                      sz()->slave.trigger.fired || sz()->slave.recycle.fired || !vst.rx_alive,
                      -1);
        sz()->slave.trigger.armed = 0;
        sz()->slave.recycle.armed = 0;
        VC_WMB();                              /* peer must see no waiter    */
        vc_pump_rx();
    }
    vst.rx_alive = false;
}
#endif

int vc_send_connect(int timeout_ms)
{
    if (!vst.mem)
        return -CZ_EINVAL;
    if (vst.connect_sent)
        return vst.peer_connected ? 0 : -CZ_EAGAIN;
    int r = vc_queue_message(VC_MAKE_MSG(VC_MSG_CONNECT, 0, 0), NULL, 0, timeout_ms);
    if (r == 0)
        vst.connect_sent = true;
    return r;
}

int vc_handshake(int timeout_ms)
{
    int r = vc_send_connect(timeout_ms);
    if (r < 0 && r != -CZ_EAGAIN && r != -CZ_ETIMEDOUT)
        return r;
    if (vst.peer_connected) {
        vst.state = CZ_VCHIQ_CONNECTED;
        return 0;
    }
    if (cz_wait_event(&vst.connect_wq, vst.peer_connected, timeout_ms) == 0 ||
        vst.peer_connected) {
        vst.state = CZ_VCHIQ_CONNECTED;
        vst.last_error = 0;
        return 0;
    }
    if (vst.state != CZ_VCHIQ_FAILED)
        vst.state = CZ_VCHIQ_CONNECTING;
    return -CZ_ETIMEDOUT;
}

/* ---- public API ----------------------------------------------------------- */

const char *cz_vchiq_state_str(cz_vchiq_state_t st)
{
    switch (st) {
    case CZ_VCHIQ_IDLE:      return "idle (not started)";
    case CZ_VCHIQ_EMULATED:  return "unavailable (emulated)";
    case CZ_VCHIQ_TRANSPORT: return "transport ready (handshake not run)";
    case CZ_VCHIQ_CONNECTING:return "connecting (CONNECT sent, waiting for the VPU)";
    case CZ_VCHIQ_CONNECTED: return "connected";
    default:                 return "failed (retry with vchiq init)";
    }
}

void cz_vchiq_get_status(cz_vchiq_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->state = (cz_vchiq_state_t)vst.state;
    out->platform = (int)cz_platform();
    out->last_error = vst.last_error;
    if (!vst.mem)
        return;
    out->slot_zero_bus = vst.bus;
    out->slot_mem_bytes = (u32)vst.bytes;
    out->local_version = VC_VERSION;
    out->version_min = VC_VERSION_MIN;
    out->peer_version = vst.peer_connected ? vst.peer_version : 0;
    out->tx_pos = (u32)sz()->slave.tx_pos;
    out->rx_pos = vst.rx_pos;
    out->doorbell_gpu = vst.doorbells_gpu;
    out->doorbell_basic = vst.doorbells_basic;
    int open = 0;
    for (int i = 0; i < VC_NUM_SVC; i++)
        if (vst.svc[i].inuse && vst.svc[i].st == SVC_OPEN)
            open++;
    out->services_open = open;
}

bool cz_vchiq_connected(void) { return vst.state == CZ_VCHIQ_CONNECTED; }

void *vc_slot_base(void) { return vst.mem; }        /* host tests / debug  */
u32  vc_slot_bus(void) { return vst.bus; }

int cz_vchiq_connect(void)
{
    if (cz_platform() != CZ_PLATFORM_HW) {
        vst.state = CZ_VCHIQ_EMULATED;
        vst.last_error = -CZ_ENODEV;
        return -CZ_ENODEV;
    }
    cz_mutex_lock(&vst.lock);
    if (vst.state == CZ_VCHIQ_CONNECTED) {
        cz_mutex_unlock(&vst.lock);
        return 0;
    }
    int r = vc_transport_init();
    if (r < 0) {
        vst.state = CZ_VCHIQ_FAILED;
        cz_mutex_unlock(&vst.lock);
        return r;
    }
    /* master.initialised is advisory: upstream never waits for it before
     * sending - the firmware marks its own state whenever it feels like it,
     * sometimes only after our first traffic.  Log softly, proceed.      */
    if (vc_wait_peer_initialised(1500) < 0)
        CZ_LOGD(VC_TAG, "VPU has not marked master.initialised yet - continuing");
#ifndef CZ_VC_HOST_TEST
    if (!vst.rx_alive) {
        vst.rx_alive = true;                   /* the thread clears it on exit */
        vst.rx_thread = cz_thread_create("vchiq", vc_rx_thread, NULL, 8 * 1024,
                                         CZ_PRIO_NORMAL);
        if (!vst.rx_thread) {
            vst.rx_alive = false;
            vst.state = CZ_VCHIQ_FAILED;
            vst.last_error = -CZ_ENOMEM;
            cz_mutex_unlock(&vst.lock);
            return -CZ_ENOMEM;
        }
    }
#endif
    vst.state = CZ_VCHIQ_CONNECTING;
    r = vc_handshake(5000);
    vst.last_error = r;
    if (r < 0)
        CZ_LOGW(VC_TAG, "handshake: no peer CONNECT yet (%d)", r);
    cz_mutex_unlock(&vst.lock);
    return r;
}

/* ---- service primitives --------------------------------------------------- */

static struct vc_svc *svc_by_handle(unsigned handle)
{
    if (handle == 0 || handle > VC_NUM_SVC)
        return NULL;
    struct vc_svc *s = &vst.svc[handle - 1];
    return s->inuse ? s : NULL;
}

int cz_vchiq_open(u32 fourcc, short version, short version_min,
                  unsigned *handle, short *peer_version, int timeout_ms)
{
    if (!handle)
        return -CZ_EINVAL;
    cz_mutex_lock(&vst.lock);
    /* Retry support: an OPEN already in flight for this fourcc is only
     * waited on again - it never double-sends.                     */
    struct vc_svc *reuse = NULL;
    int free_idx = -1;
    for (int i = 0; i < VC_NUM_SVC; i++) {
        if (vst.svc[i].inuse && vst.svc[i].st == SVC_OPENING &&
            vst.svc[i].fourcc == fourcc) {
            reuse = &vst.svc[i];
            break;
        }
        if (!vst.svc[i].inuse && free_idx < 0)
            free_idx = i;
    }
    if (!cz_vchiq_connected()) {
        cz_mutex_unlock(&vst.lock);
        return -CZ_EINVAL;
    }
    struct vc_svc *s;
    unsigned idx;
    if (reuse) {
        s = reuse;
    } else {
        if (free_idx < 0) {
            cz_mutex_unlock(&vst.lock);
            return -CZ_EBUSY;
        }
        s = &vst.svc[free_idx];
        s->fourcc = fourcc;
        s->inuse = 1;
        s->head = s->tail = 0;
        s->peer_ver = 0;
        s->remoteport = 0;
        svc_bulk_reset(s);
        s->st = SVC_OPENING;                  /* mark before sending          */
        cz_vc_open_payload_t p;
        p.fourcc = (int)fourcc;
        p.client_id = 0;
        p.version = version ? version : VC_VERSION;
        p.version_min = version_min ? version_min : VC_VERSION_MIN;
        int r = vc_queue_message(VC_MAKE_MSG(VC_MSG_OPEN, (unsigned)free_idx, 0),
                                 &p, sizeof(p), timeout_ms);
        if (r < 0) {
            s->st = SVC_FREE;
            s->inuse = 0;
            cz_mutex_unlock(&vst.lock);
            return r;
        }
    }
    idx = (unsigned)(s - vst.svc);
    cz_mutex_unlock(&vst.lock);

    int r = cz_wait_event(&s->wq, s->st == SVC_OPEN || !s->inuse, timeout_ms);
    if (s->st == SVC_OPEN) {
        *handle = idx + 1;
        if (peer_version)
            *peer_version = s->peer_ver;
        CZ_LOGI(VC_TAG, "service %08x open (port %u -> %u, peer version %d)",
                fourcc, idx, s->remoteport, (int)s->peer_ver);
        return 0;
    }
    if (!s->inuse)
        return -CZ_ECONNRESET;          /* the peer closed it during OPEN   */
    /* Still in flight: leave the entry OPENING so a retry waits on it
     * instead of sending a second OPEN - and log softly, this is the
     * normal no-ACK-yet case.                                          */
    CZ_LOGD(VC_TAG, "open fourcc %08x: waiting for OPEN_ACK (%d)", fourcc, r);
    return -CZ_ETIMEDOUT;
}

/* Close is retryable: the first call sends CLOSE and waits for the peer's
 * second CLOSE travelling back; retries only wait (never re-send); when the
 * acknowledge lands, our slot frees.  An entry nobody closes stays
 * CLOSESENT - it leaks one port of eight, which M1 documents.          */
int cz_vchiq_close(unsigned handle, int timeout_ms)
{
    struct vc_svc *s = svc_by_handle(handle);
    if (!s)
        return -CZ_EINVAL;
    unsigned port = handle - 1;
    cz_mutex_lock(&vst.lock);
    if (s->st == SVC_OPEN) {
        int r = vc_queue_message(VC_MAKE_MSG(VC_MSG_CLOSE, port, s->remoteport), NULL, 0,
                                 timeout_ms);
        if (r < 0) {
            cz_mutex_unlock(&vst.lock);
            return r;
        }
        s->st = SVC_CLOSESENT;
    }
    cz_mutex_unlock(&vst.lock);
    int r = cz_wait_event(&s->wq, s->st == SVC_CLOSED || !s->inuse, timeout_ms);
    if (r < 0)
        return -CZ_ETIMEDOUT;              /* retry this call until acked    */
    if (s->st == SVC_CLOSED) {
        s->st = SVC_FREE;
        s->inuse = 0;
        s->remoteport = 0;
        s->peer_ver = 0;
        s->head = s->tail = 0;
        svc_bulk_reset(s);              /* the rings are static, so clean them */
    }
    return 0;
}

/* ---- bulk transfers -------------------------------------------------------
 * The message names a page list we filled in coherent memory just before the
 * peer is told anything, and carries the byte count; the DONE back says how
 * many bytes really moved.  Nothing on this path is ever read from a VideoCore
 * address. The pool holds page lists even for cacheable receive buffers. */
static bool vc_cached_rx(void *dma, int dir)
{
    if (!dma || dir != VC_BULK_RX) return false;
#ifdef CZ_VC_HOST_TEST
    extern bool shim_dma_pointer(void *p);
    return !shim_dma_pointer(dma);
#else
    uintptr_t a = (uintptr_t)dma;
    return a < CZ_DMA_BASE || a >= CZ_DMA_BASE + CZ_DMA_SIZE;
#endif
}

/* The checks a bulk request must pass before anything is claimed.         */
static int vc_bulk_precheck(struct vc_svc *s, void *dma, u32 bytes, int dir)
{
    if (!s || s->st != SVC_OPEN)
        return -CZ_EINVAL;
    if (!bytes)
        return -CZ_EINVAL;
    if (s->bulk_stuck[dir])
        return -CZ_ESHUTDOWN;      /* FIFO unsynchronised until the close    */
    if ((uintptr_t)dma & 3u)
        return -CZ_EINVAL;         /* publishable alignment                  */
    if (!dma && bytes > VC_NULL_BULK_BYTES)
        return -CZ_EINVAL;         /* ordering stubs stay inside the scratch  */
    /* A receive whose start is not a whole firmware cache line makes the peer
     * stage the head line in its fragment pool, which we never read: refuse
     * it instead of silently losing those bytes.                          */
    if (dir == VC_BULK_RX && dma && (VC_BUS(dma) & (VC_BULK_CACHE_LINE - 1u)) != 0)
        return -CZ_EINVAL;
    return 0;
}

/* Claim a slot and issue the message under one lock: upstream fills the page
 * list and sends it without releasing, because a direction completes strictly
 * FIFO and two issuers must not interleave.  The lock always comes back off. */
static int vc_bulk_claim_send(struct vc_svc *s, unsigned handle, void *dma, u32 bytes,
                              int dir, bool cached, int timeout_ms, struct vc_bulk_slot **out_e)
{
    cz_mutex_lock(&s->bulk_mx);
    while (s->bulk_ins[dir] - s->bulk_fin[dir] >= VC_BULK_MAX_INFLIGHT) {
        if (cz_wait_event(&s->bulk_space_wq,
                          s->bulk_ins[dir] - s->bulk_fin[dir] < VC_BULK_MAX_INFLIGHT,
                          timeout_ms) < 0) {
            cz_mutex_unlock(&s->bulk_mx);
            return -CZ_ETIMEDOUT;
        }
    }

    unsigned slot = (unsigned)(s->bulk_ins[dir] & (VC_BULK_MAX_INFLIGHT - 1));
    vc_pagelist_t *pl = vc_pl_at(s, dir, slot);
    u32 pl_bus = vc_pl_bus_at(s, dir, slot);
    u32 data_bus = dma ? VC_BUS(dma) : vc_null_bulk_bus();
    if (!dma && dir == VC_BULK_TX)
        memset(null_bulk(), 0, bytes);   /* a dummy carries defined bytes     */
    if (!vc_pl_fill(pl, data_bus, bytes, dir)) {
        cz_mutex_unlock(&s->bulk_mx);
        return -CZ_EINVAL;              /* does not fit our page-list shape   */
    }
    /* The CPU relinquishes all intersecting A53 lines before the peer
     * sees this request. The firmware's final 32-byte line may cover
     * only half an ARM line, so the caller also owns its padding. */
    if (cached)
        cz_dcache_clean_invalidate(dma, bytes);
    VC_WMB();                          /* page list visible before the peer  */

    struct vc_bulk_slot *e = &s->bulk[dir][slot];
    e->actual = 0;
    e->phase = 1;
    s->bulk_ins[dir]++;               /* claim first: DONE may land mid-send */

    u32 payload[2] = { pl_bus, bytes };
    unsigned type = dir == VC_BULK_TX ? VC_MSG_BULK_TX : VC_MSG_BULK_RX;
    int r = vc_queue_message(VC_MAKE_MSG(type, handle - 1, s->remoteport),
                             payload, sizeof(payload), timeout_ms);
    cz_mutex_unlock(&s->bulk_mx);
    if (r < 0) {
        s->bulk_ins[dir]--;
        e->phase = 0;
        return r;
    }
    *out_e = e;
    return 0;
}

/* Wait for the DONE back from the peer.  A stuck FIFO or an abort poisons the
 * direction until the service closes, exactly like upstream's bookkeeping.  */
static int vc_bulk_await(struct vc_svc *s, unsigned handle, struct vc_bulk_slot *e,
                         int dir, u32 bytes, int timeout_ms)
{
    const char *which = dir == VC_BULK_RX ? "rx" : "tx";
    if (cz_wait_event(&e->wq, e->phase == 2, timeout_ms) < 0) {
        s->bulk_stuck[dir] = 1;
        CZ_LOGW(VC_TAG, "bulk %s timeout on port %u (%u bytes)", which,
                handle - 1, bytes);
        return -CZ_ETIMEDOUT;
    }
    int actual = e->actual;
    e->phase = 0;
    if (actual == VC_BULK_ACTUAL_ABORTED) {
        s->bulk_stuck[dir] = 1;
        CZ_LOGW(VC_TAG, "bulk %s aborted by the peer on port %u", which,
                handle - 1);
        return -CZ_EIO;
    }
    return actual;
}

static int vc_bulk_transfer(unsigned handle, void *dma, u32 bytes, int dir, int timeout_ms)
{
    struct vc_svc *s = svc_by_handle(handle);
    int r = vc_bulk_precheck(s, dma, bytes, dir);
    if (r < 0)
        return r;
    bool cached = vc_cached_rx(dma, dir);
    if (cached && ((uintptr_t)dma & 63u))
        return -CZ_EINVAL;
    struct vc_bulk_slot *e = NULL;
    r = vc_bulk_claim_send(s, handle, dma, bytes, dir, cached, timeout_ms, &e);
    if (r < 0)
        return r;
    r = vc_bulk_await(s, handle, e, dir, bytes, timeout_ms);
    if (cached && r >= 0)
        cz_dcache_invalidate(dma, bytes);  /* discard speculative reads after DONE */
    return r;
}

int cz_vchiq_bulk_write(unsigned handle, const void *dma, u32 bytes, int timeout_ms)
{
    return vc_bulk_transfer(handle, (void *)(uintptr_t)dma, bytes, VC_BULK_TX, timeout_ms);
}

int cz_vchiq_bulk_read(unsigned handle, void *dma, u32 bytes, int timeout_ms)
{
    return vc_bulk_transfer(handle, dma, bytes, VC_BULK_RX, timeout_ms);
}

/* A receive that is not a whole firmware cache line makes the VPU stage the
 * head/tail lines in its fragment pool instead of writing them straight into
 * our memory.  We never consume fragments, so round up within the caller's
 * allocation: the extra bytes are harmless padding in our own buffer.     */
u32 cz_vchiq_bulk_rx_aligned(u32 bytes, u32 alloc_limit)
{
    u32 want = (bytes + VC_BULK_CACHE_LINE - 1u) & ~(VC_BULK_CACHE_LINE - 1u);
    if (alloc_limit < VC_BULK_CACHE_LINE)
        return 0;
    u32 limit = alloc_limit & ~(VC_BULK_CACHE_LINE - 1u);
    return want <= limit ? want : limit;
}

int cz_vchiq_send(unsigned handle, const void *data, size_t size, int timeout_ms)
{
    struct vc_svc *s = svc_by_handle(handle);
    if (!s || s->st != SVC_OPEN || size > VC_SLOT_SIZE - sizeof(cz_vc_header_t))
        return -CZ_EINVAL;
    unsigned port = handle - 1;
    return vc_queue_message(VC_MAKE_MSG(VC_MSG_DATA, port, s->remoteport),
                            data, (unsigned)size, timeout_ms);
}

int cz_vchiq_recv(unsigned handle, void *buf, size_t cap, u32 *msgid, int timeout_ms)
{
    struct vc_svc *s = svc_by_handle(handle);
    if (!s)
        return -CZ_EINVAL;
    int r = cz_wait_event(&s->wq, s->tail != s->head, timeout_ms);
    s = svc_by_handle(handle);                 /* may have closed meanwhile */
    if (!s)
        return -CZ_EINVAL;
    if (s->tail == s->head)
        return r < 0 ? r : -CZ_EAGAIN;
    VC_RMB();                                  /* entry visible after head  */
    unsigned n = s->m[s->tail].len;
    if (n > cap)
        n = (unsigned)cap;                     /* caller truncates           */
    if (buf && n)
        memcpy(buf, s->m[s->tail].b, n);
    if (msgid)
        *msgid = s->m[s->tail].msgid;
    s->tail = (s->tail + 1) % VC_RX_RING;
    return (int)n;
}
