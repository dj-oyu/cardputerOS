/* drivers/vc private definitions: the VCHIQ wire format + host-switchable
 * hardware hooks.
 *
 * The wire layout mirrors the Broadcom BCM283x VPU interface as used by the
 * current Raspberry Pi kernel port (BSD-licensed reference; facts restated in
 * our own naming - no upstream code is vendored).  Both sides must compute
 * byte-identical structures: keep DEBUG_MAX at 11 and the field order below.
 *
 * All register + mailbox + doorbell access goes through the vc_hw_* hooks so
 * tests/host/vc can compile vchiq.c against a mock VPU peer
 * (-DCZ_VC_HOST_TEST), like the -DCZ_SOC_HOST_TEST pattern in soc_priv.h.   */
#pragma once
#include <cz/types.h>
#include <cz/vchiq.h>

/* ---- wire constants ----------------------------------------------------------- */
#define VC_SLOT_SIZE          4096u
#define VC_SLOT_MASK          (VC_SLOT_SIZE - 1u)
#define VC_MAX_SLOTS          128
#define VC_MAX_SLOTS_PER_SIDE 64
#define VC_SLOT_QUEUE_MASK    (VC_MAX_SLOTS_PER_SIDE - 1)
#define VC_MAGIC              CZ_VCHIQ_FOURCC('V', 'C', 'H', 'I')
#define VC_VERSION            8
#define VC_VERSION_MIN        3
#define VC_DEBUG_MAX          11      /* DEBUG_MAX in vchiq_core.h with VCHIQ_ENABLE_DEBUG=1:
                                         DEBUG_ENTRIES + 10 conditional entries = 11 */

/* Message types on the wire (msgid bits 24-31).  NOTE: the ARM<->VPU wire
 * numbering is NOT the old in-kernel userspace enum; CONNECT really is type 1
 * (BCM283x interface, unchanged since the Pi-1 era - rpi kernel 4.19 and 6.1
 * agree, see build/ref notes in docs/modules/vc.md).                         */
enum {
    VC_MSG_PADDING = 0,       /* -                                             */
    VC_MSG_CONNECT = 1,       /* -                                             */
    VC_MSG_OPEN = 2,          /* + (srcport, -): fourcc, client_id, versions  */
    VC_MSG_OPENACK = 3,       /* + (srcport, dstport): short peer version     */
    VC_MSG_CLOSE = 4,         /* + (srcport, dstport); close = a second CLOSE */
    VC_MSG_DATA = 5,          /* + (srcport, dstport), data                   */
    VC_MSG_BULK_RX = 6,
    VC_MSG_BULK_TX = 7,
    VC_MSG_BULK_RX_DONE = 8,
    VC_MSG_BULK_TX_DONE = 9,
    VC_MSG_PAUSE = 10,
    VC_MSG_RESUME = 11,
    VC_MSG_REMOTE_USE = 12,
    VC_MSG_REMOTE_RELEASE = 13,
    VC_MSG_REMOTE_USE_ACTIVE = 14,
};

#define VC_MAKE_MSG(type, srcport, dstport) \
    ((((u32)(type)) << 24) | (((u32)(srcport) & 0xFFFu) << 12) | ((u32)(dstport) & 0xFFFu))
#define VC_MSG_TYPE(msgid)   ((msgid) >> 24)
#define VC_MSG_SRCPORT(msgid) (((msgid) >> 12) & 0xFFFu)
#define VC_MSG_DSTPORT(msgid) ((msgid) & 0xFFFu)
#define VC_MSGID_PADDING     VC_MAKE_MSG(VC_MSG_PADDING, 0, 0)

/* Slot allocation shared through slot zero (identical math on both sides):
 * TOTAL_SLOTS data slots after the slot-zero page; half to the VPU (master),
 * half to us (slave).  first_data_slot = VCHIQ_SLOT_ZERO_SLOTS = 1.         */
#define VC_TOTAL_SLOTS       (1 + 2 * 32)          /* slot-zero page + 64 data */
#define VC_NUM_DATA_SLOTS    (VC_TOTAL_SLOTS - 1)  /* 64                       */

/* Bulk fragment pool the firmware uses to stage bulk writes into ARM memory.
 * The reference driver sizes a fragment as TWO firmware cache lines, and modern
 * VPU firmware falls back to a compatibility cache line of 32 bytes (the DT
 * property was rejected upstream - see vchiq_arm.c g_cache_line_size / 2 *
 * g_fragments_size).  We publish the same numbers so the peer's index maths
 * cannot scribble outside what we reserved; our own receives are aligned so a
 * fragment is never requested (docs/modules/vc.md).                       */
#define VC_FRAG_BYTES        (2 * VC_BULK_CACHE_LINE)
#define VC_MAX_FRAGMENTS     64

/* ---- bulk transfers (M3) ----------------------------------------------------
 * Upstream BCM283x semantics, restated in our naming: a BULK_TX / BULK_RX
 * message carries two u32 - the BUS address of a pagelist that lives in
 * coherent (non-cacheable) memory and the byte count the peer should move.
 * The peer answers BULK_TX_DONE / BULK_RX_DONE with one int: the actual
 * number of bytes (-1 means aborted).  There is no bulk id on this wire: the
 * peer completes each direction strictly FIFO, so we keep four slots per
 * service and direction, exactly the upstream VCHIQ_NUM_SERVICE_BULKS.    */
#define VC_BULK_MSG_BYTES    8                       /* {bus, size}        */
#define VC_BULK_DONE_BYTES   4                       /* actual             */
#define VC_BULK_MAX_INFLIGHT 4
#define VC_BULK_ACTUAL_ABORTED (-1)

/* The page list the firmware reads.  Field order and the block encoding come
 * from the Linux reference driver (tools/cache/ref/vchiq/vchiq_arm.c):
 * length, type, offset inside the first page, then one entry per contiguous
 * run whose low byte holds page_count-1 (the 32-bit form; the CM0 uses a
 * 32-bit DMA mask like the reference driver).  PAGELIST_WRITE / _READ are the
 * legacy BCM2835 numbers - the header itself is not vendored here, so the
 * values were confirmed by hardware behaviour instead (docs/modules/vc.md). */
#define VC_PAGE_SHIFT        12u
#define VC_PAGE_SIZE         (1u << VC_PAGE_SHIFT)
#define VC_PAGE_MASK         (VC_PAGE_SIZE - 1u)
#define VC_PL_PAGES_PER_BLOCK 256u                   /* low byte of an entry */
enum {
    VC_PAGELIST_WRITE = 0,
    VC_PAGELIST_READ  = 1,
    VC_PAGELIST_READ_WITH_FRAGMENTS = 2,  /* index encoded in the value     */
};
/* The cache-line size modern VPU firmware falls back to for pagelist
 * alignment (the DT property was rejected upstream, see vchiq_arm.c).      */
#define VC_BULK_CACHE_LINE   32u

typedef struct {
    u32 length;                 /* payload bytes                        */
    u16 type;                   /* one of the enum above                */
    u16 offset;                 /* byte offset inside the first page    */
    u32 addrs[4];               /* contiguous runs, page_count - 1 packed */
} vc_pagelist_t;
_Static_assert(sizeof(vc_pagelist_t) == 24, "pagelist header + 4 blocks");
_Static_assert(offsetof(vc_pagelist_t, addrs) == 8, "pagelist addrs");

/* One pagelist block lives in the DMA pool: enough room for four blocks and
 * still cache-line aligned.                                                 */
#define VC_PL_BLOCK_BYTES    64u

/* ---- wire structures (byte-exact, all shared fields volatile) --------------- */
typedef struct {
    volatile int armed;   /* waiter sets; firmware rings only when armed      */
    volatile int fired;   /* setter raises; consumer clears                   */
    u32 pad;              /* kernel port keeps a local offset here; unused    */
} cz_vc_remote_event_t;

typedef struct {
    volatile short use_count;      /* maintained by the CONSUMER of the slot   */
    volatile short release_count;
} cz_vc_slot_info_t;

typedef struct {
    volatile int initialised;      /* non-zero: this side's state is valid     */
    volatile int slot_first, slot_last;   /* data slots owned by the owner     */
    volatile int slot_sync;             /* synchronous-message slot           */
    cz_vc_remote_event_t trigger;       /* wake the owner's slot handler      */
    volatile int tx_pos;              /* byte stream position of next write   */
    cz_vc_remote_event_t recycle;       /* wake the owner's recycle path      */
    volatile int slot_queue_recycle;  /* where the next recycled index lands  */
    cz_vc_remote_event_t sync_trigger, sync_release; /* sync mode (unused)    */
    volatile int slot_queue[VC_MAX_SLOTS_PER_SIDE];  /* circular slot indexes */
    volatile int debug[VC_DEBUG_MAX];                /* peer debug scratch    */
} cz_vc_shared_state_t;

typedef struct {
    volatile int magic;
    volatile short version, version_min;
    volatile int slot_zero_size;
    volatile int slot_size;
    volatile int max_slots;
    volatile int max_slots_per_side;
    volatile int platform_data[2]; /* [0] fragment bus addr, [1] count        */
    cz_vc_shared_state_t master;   /* the VPU side (we are the slave)         */
    cz_vc_shared_state_t slave;    /* our side                                */
    cz_vc_slot_info_t slots[VC_MAX_SLOTS];
} cz_vc_slot_zero_t;

/* On-wire message header inside a slot (payload follows at data[]).          */
typedef struct {
    volatile int msgid;
    volatile unsigned int size;    /* payload bytes, header excluded          */
} cz_vc_header_t;

typedef struct {
    int fourcc;
    int client_id;
    short version, version_min;
} cz_vc_open_payload_t;

typedef struct {
    short version;
} cz_vc_openack_payload_t;

_Static_assert(sizeof(cz_vc_remote_event_t) == 12, "remote_event layout");
_Static_assert(sizeof(cz_vc_slot_info_t) == 4, "slot_info layout");
_Static_assert(sizeof(cz_vc_header_t) == 8, "vchiq header layout");
_Static_assert(sizeof(cz_vc_open_payload_t) == 12, "open payload layout");
_Static_assert(sizeof(cz_vc_openack_payload_t) == 2, "openack payload layout");
/* Firmware-accepted ABI (tools/cache/ref/vchiq, modern start_x firmware):
 * shared state 372 B (slot_queue 64 + debug 11 ints), slot zero 1288 B
 * (magic..platform_data 32 + master 372 + slave 372 + slots[128] 512).
 * A wrong size here makes the firmware reject VCHIQ_INIT with 0xffffffff. */
_Static_assert(sizeof(cz_vc_shared_state_t) == 372, "shared state layout");
_Static_assert(sizeof(cz_vc_slot_zero_t) == 1288, "slot zero layout");
_Static_assert(VC_SLOT_SIZE % sizeof(cz_vc_header_t) == 0, "header pow2");

#define VC_SLOT_DATA(base, i)   ((char *)(base) + (size_t)(i) * VC_SLOT_SIZE)
#define VC_QUEUE_POS(pos)       (((unsigned)(pos) / VC_SLOT_SIZE) & VC_SLOT_QUEUE_MASK)
/* Bytes one message occupies in the stream: header + payload rounded to 8.  */
static inline unsigned vc_calc_stride(unsigned size)
{
    return (size + sizeof(cz_vc_header_t) + 7u) & ~7u;
}

/* ---- platform glue ---------------------------------------------------------- */
#define VC_DOORBELL_BASE   (CZ_PERIPH_BASE + 0xB840) /* ARM doorbell 0 pair   */
#define VC_BELL0           0x00u   /* read: acknowledge + status (bit 2 = rung) */
#define VC_BELL2           0x08u   /* write 0: interrupt the VPU slot handler   */
#define VC_ARM_DS_ACTIVE   (1u << 2)
/* The VCHIQ_INIT mailbox tag: hands the firmware our slot-zero bus address;
 * the firmware zeroes the value when it accepts (raspberrypi-firmware.h).   */
#define VC_MBOX_TAG_VCHIQ_INIT 0x00048010u
#define VC_MBOX_TAG_ALLOCATE   0x0003000Cu
#define VC_MBOX_TAG_LOCK       0x0003000Du
/* The attached doorbell line is the BCM2835 basic-block bit 2 - our
 * irq.c numbers basic bits as 64+n, matching the Raspberry Pi device-tree
 * binding of the VCHIQ doorbell (Linux "<0 2>").  VC_IRQ_GPU_LINE2 stays
 * only as a diagnostic counter: attaching bank-1 line 2 on the CM0 produced
 * a stuck-pending storm (docs/modules/vc.md), so it is NOT registered.    */
#define VC_IRQ_GPU_LINE2   2       /* legacy diagnostic counter, unattached */
#define VC_IRQ_BASIC_BIT2  66      /* 64 + 2: the real doorbell we attach   */

#ifdef CZ_VC_HOST_TEST
/* Host model (tests/host/vc/mock_vpu.c): fake registers, mailbox, IRQ attach. */
u32  vc_hw_rd(u32 off);
void vc_hw_wr(u32 off, u32 val);
int  vc_hw_mbox_vchiq_init(u32 bus);      /* records the call; mock peer follows */
void vc_hw_irq_attach(void (*h)(int, void *));  /* both lines use one handler    */
#define VC_BUS(p)        ((u32)(uintptr_t)(p))
#define VC_WMB()         __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define VC_RMB()         __atomic_thread_fence(__ATOMIC_ACQUIRE)
#define VC_DSB()         __atomic_thread_fence(__ATOMIC_SEQ_CST)
#else
#include <cz/board.h>
#include <cz/mmio.h>
static inline u32 vc_hw_rd(u32 off) { return mmio_read32(VC_DOORBELL_BASE + off); }
static inline void vc_hw_wr(u32 off, u32 val) { mmio_write32(VC_DOORBELL_BASE + off, val); }
int  vc_hw_mbox_vchiq_init(u32 bus);      /* drivers/vc/vchiq.c (property tag)  */
void vc_hw_irq_attach(void (*h)(int, void *));
#define VC_BUS(p)        CZ_PHYS_TO_BUS(p)
#define VC_WMB()         CZ_DMB()
#define VC_RMB()         CZ_DMB()
#define VC_DSB()         CZ_DSB()
#endif

/* ---- internals exposed to tests/host/vc + the shell command -----------------
 * vchiq.c owns one global state; these steps let a mock peer drive the same
 * code paths without a kernel scheduler.                                     */

/* Service bookkeeping (also used by the host tests)                        */
#define VC_NUM_SVC      8        /* our local port namespace                   */
#define VC_RX_RING      16       /* messages per service: a disabled MMAL port returns all at once */
#define VC_SVC_MSG_MAX  768      /* buffer cap per received message            */

/* One-time transport bring-up: DMA allocation + slot-zero fields + mailbox
 * VCHIQ_INIT + IRQ attach + receive path armed.  0 / <0 (idempotent once up). */
int  vc_transport_init(void);
/* Gate before the first message: wait until the VPU marked its shared state
 * initialised (bounded).  0 / -CZ_ETIMEDOUT.                                */
int  vc_wait_peer_initialised(int timeout_ms);
/* Send VCHIQ_MSG_CONNECT once (idempotent while not connected).            */
int  vc_send_connect(int timeout_ms);
/* Producer: append one message (reserve -> write -> publish + signal),
 * stalling at slot-queue exhaustion until the peer recycles.  0 / EAGAIN /
 * ETIMEDOUT / EINVAL.                                                   */
int  vc_queue_message(unsigned msgid, const void *payload, unsigned size, int timeout_ms);
unsigned vc_calc_stride(unsigned size);      /* 8-byte rounded wire stride  */
/* Process everything pending on the receive side: incoming messages from the
 * peer stream, recycled slots, senders waiting for them.  No sleeping.      */
void vc_pump_rx(void);
/* Wake simulation entry (the real IRQ handler; host tests call it too).     */
void vc_doorbell_irq(int irq, void *arg);   /* [IRQ] */

/* Slot-zero base of the live transport (NULL before init); host tests use it
 * to model the VPU side of the same shared memory.                          */
void *vc_slot_base(void);
u32  vc_slot_bus(void);

/* Blocking orchestration used by cz_vchiq_connect (kernel: waits, host: the
 * test drives pump between attempts).                                       */
int  vc_handshake(int timeout_ms);
