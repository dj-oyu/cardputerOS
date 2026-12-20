/* Host unit tests for the VCHIQ transport (drivers/vc).  The mock peer
 * (mock_vpu.c) mirrors the firmware's master-side algorithm against the same
 * shared memory the driver allocated, so both slot queues, the recycle
 * protocol and every message travel byte-exactly like on hardware.
 * Position asserts always derive from the live published tx_pos plus stride
 * arithmetic - never a hand-kept counter, so scenarios cannot drift apart.
 * Exit code = number of failed checks.                                          */
#include <stdio.h>
#include <string.h>
#include <cz/types.h>
#include <cz/board.h>
#include <cz/vchiq.h>
#include "vc_priv.h"
#include "mock_vpu.h"

extern volatile int shim_wakeups;
extern void (*shim_idle_hook)(void);
extern int shim_verbose;
void shim_platform(int p);
size_t shim_dma_bytes(void);

static int checks, fails;
#define CHECK(cond, ...) do {                                              \
    checks++;                                                            \
    if (!(cond)) {                                                       \
        fails++;                                                         \
        printf("FAIL %s:%d: ", __func__, __LINE__);                      \
        printf(__VA_ARGS__);                                             \
        printf("\n");                                                    \
    }                                                                    \
} while (0)

static cz_vc_slot_zero_t *Z(void) { return (cz_vc_slot_zero_t *)vc_slot_base(); }
static u32 cur_tx(void) { return (u32)Z()->slave.tx_pos; }

/* Drive the peer and our RX path.  The host wait shim calls this hook from
 * inside blocking driver paths (a stalled sender during dispatch-driven echo
 * messages), so naive hooking recurses: dispatch -> send -> wait -> hook ->
 * dispatch -> ... and eventually overruns the stack under ASan (seen as a
 * SEGV loop).  Nested entries are folded into the outermost round loop,
 * which keeps driving until both sides are quiet; depth stays constant. */
static int drive_nest;
static void drive(void)
{
    if (drive_nest++)
        return;
    for (int i = 0; i < 32; i++) {
        u32 p0 = mock_rx_pos();
        u32 m0 = mock_msgs_total();
        unsigned w0 = (unsigned)shim_wakeups;
        u32 t0 = cur_tx();
        mock_step();
        vc_pump_rx();
        if (p0 == mock_rx_pos() && m0 == mock_msgs_total() &&
            w0 == (unsigned)shim_wakeups && t0 == cur_tx())
            break;                          /* nothing moved: quiet */
    }
    drive_nest--;
}

/* Send and assert the published position exactly, including any padding
 * header the crossing forces.  Returns the new published position.      */
static u32 send_and_track(unsigned msgid, const void *payload, unsigned size,
                          const char *what, int force_pad)
{
    u32 before = cur_tx();
    unsigned stride = vc_calc_stride(size);
    unsigned residue = VC_SLOT_SIZE - (before % VC_SLOT_SIZE);
    int crossed = stride > residue;
    CHECK(vc_queue_message(msgid, payload, size, 40) == 0, "%s sent", what);
    u32 expect = before + (crossed ? residue : 0u) + stride;
    CHECK(cur_tx() == expect, "%s publish %u != %u%s", what, cur_tx(), expect,
          crossed ? " (with padding)" : "");
    if (force_pad)
        CHECK(crossed, "%s should have crossed the slot end", what);
    return cur_tx();
}

/* ---------------------------------------------------------------- layout */
static void test_layout(void)
{
    /* Exact firmware ABI (ref vchiq_core.h, VCHIQ_ENABLE_DEBUG=1):
     * shared 372 = 7*4 + 4*12 + 64*4 + 11*4; slot zero 1288. */
    CHECK(sizeof(cz_vc_shared_state_t) == 372, "shared state size");
    CHECK(sizeof(cz_vc_slot_zero_t) == 1288, "slot zero size");
    CHECK(offsetof(cz_vc_slot_zero_t, magic) == 0, "magic offset");
    CHECK(offsetof(cz_vc_slot_zero_t, version) == 4, "version offset");
    CHECK(offsetof(cz_vc_slot_zero_t, version_min) == 6, "version_min offset");
    CHECK(offsetof(cz_vc_slot_zero_t, slot_zero_size) == 8, "slot_zero_size offset");
    CHECK(offsetof(cz_vc_slot_zero_t, platform_data) == 24, "platform_data offset");
    CHECK(offsetof(cz_vc_slot_zero_t, master) == 32, "master offset");
    CHECK(offsetof(cz_vc_slot_zero_t, slave) == 404, "slave offset");
    CHECK(offsetof(cz_vc_slot_zero_t, slots) == 776, "slots[] offset");
    CHECK(VC_DEBUG_MAX == 11, "DEBUG_MAX matches vchiq_core.h (VCHIQ_ENABLE_DEBUG)");
    CHECK(VC_MAX_SLOTS == 128 && VC_MAX_SLOTS_PER_SIDE == 64,
          "slot counts match vchiq_cfg.h ground truth");
    CHECK(offsetof(cz_vc_remote_event_t, armed) == 0 && sizeof(cz_vc_remote_event_t) == 12,
          "remote event layout");
    CHECK(offsetof(cz_vc_remote_event_t, fired) == 4, "fired offset");

    CHECK(VC_MAGIC == 0x56434849u, "fourcc 'VCHI' = %08x", (unsigned)VC_MAGIC);
    CHECK(VC_VERSION == 8 && VC_VERSION_MIN == 3, "versions");

    unsigned m = VC_MAKE_MSG(VC_MSG_CONNECT, 0, 0);
    CHECK(m == (1u << 24), "CONNECT wire type is 1 (msgid %08x)", m);
    CHECK(VC_MSG_TYPE(VC_MAKE_MSG(VC_MSG_DATA, 4095, 4094)) == VC_MSG_DATA, "type extract");
    CHECK(VC_MSG_SRCPORT(VC_MAKE_MSG(VC_MSG_OPEN, 4095, 0)) == 4095, "srcport extract");
    CHECK(VC_MSG_DSTPORT(VC_MAKE_MSG(VC_MSG_CLOSE, 3, 4094)) == 4094, "dstport extract");
    CHECK(VC_MSGID_PADDING == 0, "padding msgid is literal zero");

    CHECK(vc_calc_stride(0) == 8, "stride of empty message");
    CHECK(vc_calc_stride(12) == 24, "open payload stride");
    CHECK(vc_calc_stride(4048) == 4056, "stride 4048");
    CHECK(vc_calc_stride(4080) == 4088, "stride near a full slot");
    CHECK(vc_calc_stride(4088) == 4096, "stride fills a slot");

    /* Bus-address convention: bit 30 uncached alias. */
    CHECK(CZ_PHYS_TO_BUS((void *)(uintptr_t)0x1A000000ull) == 0xDA000000u, "phys to bus");

    /* Ring index math wraps at 64 entries. */
    CHECK(VC_QUEUE_POS(0) == 0, "queue pos 0");
    CHECK(VC_QUEUE_POS(64u * VC_SLOT_SIZE) == 0, "queue pos wraps to 0");
    CHECK(VC_QUEUE_POS(65u * VC_SLOT_SIZE) == 1, "queue pos wraps to 1");

    CHECK(!cz_vchiq_connected(), "not connected before bring-up");
}

/* -------------------------------------------------------------- transport */
static void test_transport(void)
{
    mock_mbox_fail(-CZ_ENOSYS);
    int r = vc_transport_init();
    CHECK(r == -CZ_ENOSYS, "first VCHIQ_INIT failure path (%d)", r);
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    CHECK(st.last_error < 0, "failure recorded");
    CHECK(st.slot_zero_bus != 0, "slot memory kept for retry");

    mock_mbox_fail(0);
    CHECK(vc_transport_init() == 0, "retry after mailbox failure");
    CHECK(mock_mbox_calls() == 2, "mailbox call count %d", mock_mbox_calls());
    cz_vchiq_get_status(&st);
    CHECK(st.state == CZ_VCHIQ_TRANSPORT, "state transport (%d)", (int)st.state);
    u32 bus = (u32)(uintptr_t)vc_slot_base();
    CHECK(st.slot_zero_bus == bus, "bus echoes slot base");
    CHECK(((uintptr_t)vc_slot_base() & 4095u) == 0, "slot ring is page aligned");
    CHECK(shim_dma_bytes() >= VC_TOTAL_SLOTS * VC_SLOT_SIZE + VC_MAX_FRAGMENTS * VC_FRAG_BYTES,
          "allocation covers slots + fragments");

    cz_vc_slot_zero_t *z = Z();
    CHECK(z->magic == (int)VC_MAGIC, "magic written");
    CHECK(z->version == VC_VERSION && z->version_min == VC_VERSION_MIN, "version fields");
    CHECK(z->slot_zero_size == (int)sizeof(cz_vc_slot_zero_t), "slot_zero_size");
    CHECK(z->slot_size == (int)VC_SLOT_SIZE, "slot_size");
    CHECK(z->max_slots == VC_MAX_SLOTS && z->max_slots_per_side == VC_MAX_SLOTS_PER_SIDE,
          "slot limits");
    /* Slot allocation must match what the firmware computes itself. */
    CHECK(z->master.slot_sync == 1 && z->master.slot_first == 2 && z->master.slot_last == 32,
          "master range %d/%d/%d", z->master.slot_sync, z->master.slot_first,
          z->master.slot_last);
    CHECK(z->slave.slot_sync == 33 && z->slave.slot_first == 34 && z->slave.slot_last == 64,
          "slave range %d/%d/%d", z->slave.slot_sync, z->slave.slot_first,
          z->slave.slot_last);
    CHECK(z->slave.slot_queue[0] == 34 && z->slave.slot_queue[30] == 64,
          "queue seed %d..%d", z->slave.slot_queue[0], z->slave.slot_queue[30]);
    CHECK(z->slave.slot_queue_recycle == 31, "recycle cursor %d", z->slave.slot_queue_recycle);
    CHECK(z->master.slot_queue[0] == 2 && z->master.slot_queue[30] == 32 &&
          z->master.slot_queue_recycle == 31, "firmware side seeded");
    CHECK(z->master.initialised == 1, "firmware initialised flag");
    CHECK(z->slave.initialised == 1, "our side marks itself initialised");

    /* Bulk fragment pool published exactly like upstream. */
    u32 frags_bus = bus + VC_TOTAL_SLOTS * VC_SLOT_SIZE;
    CHECK((u32)z->platform_data[0] == frags_bus, "platform_data[0] fragments bus");
    CHECK(z->platform_data[1] == VC_MAX_FRAGMENTS, "platform_data[1] fragment count");
    volatile u32 *f0 = (volatile u32 *)((char *)z + VC_TOTAL_SLOTS * VC_SLOT_SIZE);
    CHECK(f0[0] == frags_bus + VC_FRAG_BYTES, "fragment chain head");
    CHECK(f0[(VC_MAX_FRAGMENTS - 1) * VC_FRAG_BYTES / 4] == 0, "fragment chain ends with NULL");

    CHECK(vc_wait_peer_initialised(50) == 0, "wait for remote initialised");
    CHECK(cur_tx() == 0, "tx starts at zero");
}

/* ------------------------------------------------------ signalling rules */
static void test_armed_ringing(void)
{
    /* We ring the VPU bell on every signal (observed requirement of the
     * start_x stub), whether or not the peer had armed.               */
    mock_arm_master(0);
    unsigned b0 = mock_bell2_writes();
    send_and_track(VC_MAKE_MSG(VC_MSG_PADDING, 0, 0), NULL, 0, "empty message", 0);
    CHECK(mock_bell2_writes() > b0, "ring even while peer unarmed");

    mock_arm_master(1);
    char p[4] = { 1, 2, 3, 4 };
    unsigned b1 = mock_bell2_writes();
    send_and_track(VC_MAKE_MSG(VC_MSG_PADDING, 0, 0), p, 4, "four byte message", 0);
    CHECK(mock_bell2_writes() > b1, "doorbell rung for armed peer");
}

/* --------------------------------------------------------------- CONNECT */
static void test_connect(void)
{
    u32 before = cur_tx();
    CHECK(vc_send_connect(20) == 0, "send CONNECT");
    CHECK(cur_tx() == before + vc_calc_stride(0), "CONNECT publishes one stride");
    unsigned conns = mock_type_count(VC_MSG_CONNECT);
    drive();
    CHECK(mock_type_count(VC_MSG_CONNECT) == conns + 1, "peer parsed our CONNECT");
    CHECK(mock_last_src() == 0 && mock_last_dst() == 0, "CONNECT has no ports");

    CHECK(mock_send_connect() == 0, "mock sends its CONNECT");
    vc_pump_rx();
    CHECK(cz_vchiq_connected(), "state connected after exchange");
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    CHECK(st.state == CZ_VCHIQ_CONNECTED, "status state");
    CHECK(st.peer_version == VC_VERSION, "peer version from slot zero (%d)", (int)st.peer_version);
    CHECK(st.rx_pos == vc_calc_stride(0), "rx consumed the peer CONNECT");

    /* Idempotence: further calls do nothing and stay connected. */
    u32 again = cur_tx();
    CHECK(vc_send_connect(10) == 0, "connect send is idempotent");
    CHECK(cur_tx() == again, "no duplicate CONNECT traffic");
    CHECK(vc_handshake(10) == 0, "handshake stays OK");
}

/* -------------------------------------------------- doorbell IRQ handler */
static void test_doorbell_irq(void)
{
    cz_vc_slot_zero_t *z = Z();
    z->slave.trigger.armed = 1;                 /* pretend the RX thread sleeps */
    z->slave.trigger.fired = 1;
    mock_ring_arm_bell();
    int w0 = shim_wakeups;
    vc_doorbell_irq(VC_IRQ_GPU_LINE2, NULL);
    CHECK(shim_wakeups > w0, "doorbell woke the RX wait queue");
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    CHECK(st.doorbell_gpu == 1, "gpu line counted");
    CHECK(mock_bell0_reads() >= 1, "handler acked by reading BELL0");
    vc_pump_rx();                                /* consumes fired             */
    z->slave.trigger.armed = 0;

    w0 = shim_wakeups;
    vc_doorbell_irq(VC_IRQ_GPU_LINE2, NULL);     /* status already cleared    */
    CHECK(shim_wakeups == w0, "cleared bell wakes nothing");

    vc_doorbell_irq(VC_IRQ_BASIC_BIT2, NULL);
    cz_vchiq_get_status(&st);
    CHECK(st.doorbell_basic == 1 && st.doorbell_gpu == 2, "both lines counted apart");
}

/* -------------------------------- padding, wrap-around and recycle stalls */
static void test_wrap_padding(void)
{
    cz_vc_slot_zero_t *z = Z();
    u32 tx0 = cur_tx();
    u32 off = tx0 % VC_SLOT_SIZE;
    /* Fill to exactly eight bytes short of the slot end so the next message
     * must be preceded by a PADDING header written over dirty bytes.  */
    /* Leave exactly one header's worth of space (8 bytes) in the slot: too
     * small even for an empty message, so the next send must pad.    */
    u32 target = VC_SLOT_SIZE - off - 2 * sizeof(cz_vc_header_t);
    static u8 bufA[4048];
    CHECK(target <= sizeof bufA && target % 8 == 0, "scenario math (off %u -> %u)",
          off, target);
    for (u32 i = 0; i < target && i < sizeof bufA; i++) bufA[i] = (u8)(i >> 3);
    char *cur_slot = VC_SLOT_DATA(vc_slot_base(), z->slave.slot_queue[(tx0 / VC_SLOT_SIZE) &
                                                                      VC_SLOT_QUEUE_MASK]);
    memset(cur_slot + off, 0xAA, VC_SLOT_SIZE - off);          /* dirty tail  */

    send_and_track(VC_MAKE_MSG(VC_MSG_DATA, 0, 0), bufA, target, "message A", 0);

    /* Message B cannot fit the residue: expect a padding header at the tail,
     * then B on a brand new queue position.                             */
    static u8 bufB[4048];
    memset(bufB, 0x5C, sizeof bufB);
    send_and_track(VC_MAKE_MSG(VC_MSG_DATA, 0, 0), bufB, sizeof bufB, "crossing B", 1);
    volatile u32 *padw = (volatile u32 *)(cur_slot + VC_SLOT_SIZE - sizeof(cz_vc_header_t));
    CHECK(padw[0] == 0, "padding msgid overwritten (%08x)", padw[0]);
    CHECK(padw[1] == 0, "padding size = space-8 (%u)", padw[1]);
    unsigned qB = tx0 / VC_SLOT_SIZE + 1;
    const cz_vc_header_t *hb =
        (const cz_vc_header_t *)VC_SLOT_DATA(vc_slot_base(), z->slave.slot_queue[qB &
                                                                                 VC_SLOT_QUEUE_MASK]);
    CHECK(hb->size == sizeof bufB && (unsigned)hb->msgid != 0, "B landed on a fresh slot");
    int hit = -1;
    for (int i = 34; i <= 64; i++) {
        const cz_vc_header_t *x = (const cz_vc_header_t *)VC_SLOT_DATA(vc_slot_base(), i);
        if (VC_MSG_TYPE((unsigned)x->msgid) == VC_MSG_DATA &&
            x->size == (int)sizeof bufB) { hit = i; break; }
    }
    CHECK(hit == (int)z->slave.slot_queue[qB & VC_SLOT_QUEUE_MASK],
          "B landed on the queue slot (%d)", hit);

    /* Realign onto the next boundary so the burst math below is exact. */
    static u8 bufC[32];
    memset(bufC, 0x77, sizeof bufC);
    send_and_track(VC_MAKE_MSG(VC_MSG_DATA, 0, 0), bufC, sizeof bufC, "realign", 0);
    CHECK(cur_tx() % VC_SLOT_SIZE == 0, "realigned to boundary (%u)", cur_tx());

    /* Burst of big DATA messages from the boundary: each takes one slot and
     * leaves residue 8, so queue positions run past the 64-entry wrap while
     * the peer has to recycle.  We drive only when a send stalls - that
     * proves the flush-and-recycle wait actually gates the producer.   */
    static u8 big[4080];
    for (size_t i = 0; i < sizeof(big); i++) big[i] = (u8)(i * 7 + 3);
    unsigned dc0 = mock_data_count();
    int stalls = 0, sent = 0;
    for (int n = 0; n < 80; n++) {
        u32 before = cur_tx();
        unsigned stride = vc_calc_stride(sizeof(big));
        unsigned residue = VC_SLOT_SIZE - (before % VC_SLOT_SIZE);
        int crossed = stride > residue;
        int r, tries = 0;
        do {
            r = vc_queue_message(VC_MAKE_MSG(VC_MSG_DATA, 0, 0), big, sizeof(big), 5);
            if (r != 0) {
                stalls++;
                CHECK(((u32)z->slave.tx_pos % VC_SLOT_SIZE) == 0,
                      "stall flushed at a boundary (%u)", (unsigned)z->slave.tx_pos);
                drive();                          /* consume + recycle     */
            }
        } while (r != 0 && ++tries < 120);
        CHECK(r == 0, "burst message %d delivered (r %d)", n, r);
        if (r == 0) {
            CHECK(cur_tx() == before + (crossed ? residue : 0u) + stride,
                  "burst %d publish exact", n);
            sent++;
        }
    }
    CHECK(sent == 80, "burst complete (%d)", sent);
    CHECK(stalls > 0, "the 31 seeded slots forced recycle waits (%d stalls)", stalls);

    u32 final_tx = cur_tx();
    for (int i = 0; i < 60 && mock_rx_pos() != final_tx; i++)
        drive();
    CHECK(mock_rx_pos() == final_tx, "peer consumed every byte (rx %u vs tx %u)",
          (unsigned)mock_rx_pos(), (unsigned)final_tx);
    CHECK(dc0 + 80 <= mock_data_count(), "all burst payloads recorded by the peer (%u)",
          mock_data_count() - dc0);

    /* Slot counters: each consumer released everything except the slot it is
     * standing in right now.                                          */
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    unsigned excl_arm = (unsigned)z->master.slot_queue[(st.rx_pos / VC_SLOT_SIZE) &
                                                       VC_SLOT_QUEUE_MASK];
    unsigned excl_vc = (unsigned)z->slave.slot_queue[(mock_rx_pos() / VC_SLOT_SIZE) &
                                                     VC_SLOT_QUEUE_MASK];
    for (int i = 2; i <= 32; i++) {              /* master slots: we consume */
        if ((unsigned)i == excl_arm) continue;
        CHECK(z->slots[i].use_count == z->slots[i].release_count,
              "master slot %d use %d release %d", i, z->slots[i].use_count,
              z->slots[i].release_count);
    }
    for (int i = 34; i <= 64; i++) {             /* slave slots: peer consumes */
        if ((unsigned)i == excl_vc) continue;
        CHECK(z->slots[i].use_count == z->slots[i].release_count,
              "slave slot %d use %d release %d", i, z->slots[i].use_count,
              z->slots[i].release_count);
    }
}

/* --------------------------------------- service open/close/send/recv */
static void test_services(void)
{
    const u32 FOURCC_TEST = CZ_VCHIQ_FOURCC('T', 'E', 'S', 'T');
    const u32 FOURCC_T2 = CZ_VCHIQ_FOURCC('T', '2', '-', '-');

    shim_idle_hook = drive;
    unsigned open0 = mock_open_seen(FOURCC_TEST);
    u32 before = cur_tx();
    unsigned h = 0; short pv = 0;
    int r = cz_vchiq_open(FOURCC_TEST, 8, 3, &h, &pv, 50);
    CHECK(r == 0, "open TEST (%d)", r);
    CHECK(h == 1, "handle is port+1 (%u)", h);
    CHECK(pv == VC_VERSION, "OPEN_ACK carries the peer version (%d)", (int)pv);
    CHECK(mock_open_seen(FOURCC_TEST) == open0 + 1, "one OPEN on the wire");
    CHECK(cur_tx() >= before + vc_calc_stride(sizeof(cz_vc_open_payload_t)),
          "tx accounts for OPEN (%u vs %u)", cur_tx(),
          before + vc_calc_stride(sizeof(cz_vc_open_payload_t)));

    /* Outgoing DATA: ports are ours -> remoteport. */
    unsigned dc0 = mock_data_count();
    CHECK(cz_vchiq_send(h, "hello", 5, 30) == 0, "send hello");
    drive();
    CHECK(mock_data_count() == dc0 + 1, "peer saw the DATA");
    CHECK(mock_last_src() == 0 && mock_last_dst() == 7, "DATA ports src=our 0 dst=peer 7");
    CHECK(mock_last_size() == 5 && memcmp(mock_last_data(), "hello", 5) == 0, "payload intact");

    /* Incoming DATA with truncation per buffer cap. */
    char buf[16]; u32 msgid = 0;
    CHECK(mock_send_data(0, "reply-42", 8) == 0, "peer sends DATA");
    int n = cz_vchiq_recv(h, buf, sizeof buf, &msgid, 30);
    CHECK(n == 8, "recv length (%d)", n);
    CHECK(memcmp(buf, "reply-42", 8) == 0, "recv content");
    CHECK(msgid == VC_MAKE_MSG(VC_MSG_DATA, 7, 0), "recv msgid carries peer port");

    static u8 big900[900];
    memset(big900, 0xA5, sizeof big900);
    CHECK(mock_send_data(0, big900, sizeof big900) == 0, "peer sends an oversize message");
    static u8 rb[1024];
    n = cz_vchiq_recv(h, rb, sizeof rb, NULL, 30);
    CHECK(n == VC_SVC_MSG_MAX, "large message truncated to the queue cap (%d)", n);
    CHECK(rb[0] == 0xA5 && rb[VC_SVC_MSG_MAX - 1] == 0xA5, "truncated copy sane");

    /* Service queue overflow must drop instead of corrupting. */
    for (int i = 0; i < VC_RX_RING + 2; i++) {
        char m[4] = { 'm', (char)('A' + i % 10), '!', 0 };
        mock_send_data(0, m, 3);
    }
    vc_pump_rx();
    int got = 0;
    while (cz_vchiq_recv(h, buf, sizeof buf, NULL, 15) > 0) got++;
    CHECK(got == VC_RX_RING - 1, "queue holds its cap and dropped the rest (%d)", got);

    /* Open retry semantics: a timed-out OPEN is waited on again without
     * re-sending when the hook is off.                               */
    shim_idle_hook = NULL;
    before = cur_tx();
    unsigned h2 = 0; short pv2 = 0;
    int t1 = cz_vchiq_open(FOURCC_T2, 8, 3, &h2, &pv2, 6);
    CHECK(t1 == -CZ_ETIMEDOUT, "T2 open times out waiting for ACK (%d)", t1);
    unsigned t2n = mock_open_seen(FOURCC_T2);
    int t2 = cz_vchiq_open(FOURCC_T2, 8, 3, &h2, &pv2, 6);
    CHECK(t2 == -CZ_ETIMEDOUT && mock_open_seen(FOURCC_T2) == t2n,
          "retry does not double-send OPEN");
    shim_idle_hook = drive;
    int t3 = cz_vchiq_open(FOURCC_T2, 8, 3, &h2, &pv2, 40);
    CHECK(t3 == 0 && h2 == 2, "third attempt reuses the in-flight OPEN (%d h=%u)", t3, h2);
    CHECK(cur_tx() == before + vc_calc_stride(sizeof(cz_vc_open_payload_t)),
          "exactly one OPEN hit the wire (%u vs %u)", cur_tx(),
          before + vc_calc_stride(sizeof(cz_vc_open_payload_t)));

    /* Close handshake: CLOSE out, a second CLOSE travelling back. */
    unsigned cl0 = mock_close_from_arm();
    before = cur_tx();
    int cr, tries = 0;
    while ((cr = cz_vchiq_close(h, 20)) == -CZ_ETIMEDOUT && ++tries < 40)
        drive();
    CHECK(cr == 0, "close TEST acknowledged (%d after %d tries)", cr, tries);
    CHECK(mock_close_from_arm() == cl0 + 1, "exactly one CLOSE from us on the wire (%u)",
          mock_close_from_arm() - cl0);
    CHECK(cur_tx() == before + vc_calc_stride(0), "CLOSE publish is one stride");
    CHECK(cz_vchiq_send(h, "x", 1, 10) == -CZ_EINVAL, "closed handle refuses send");
    CHECK(cz_vchiq_recv(h, buf, sizeof buf, NULL, 5) == -CZ_EINVAL, "closed handle refuses recv");

    /* Unsolicited close from the VPU: echo back and free the entry. */
    CHECK(mock_send_close(7, 1) == 0, "peer closes our T2 service");
    vc_pump_rx();
    CHECK(cz_vchiq_send(h2, "x", 1, 10) == -CZ_EINVAL, "T2 dropped after peer CLOSE");
    mock_step();                                  /* catch our echo        */

    /* PAUSE gets answered with RESUME right away. */
    unsigned resume0 = mock_type_count(VC_MSG_RESUME);
    CHECK(mock_pause() == 0, "peer PAUSE");
    vc_pump_rx();
    drive();
    CHECK(mock_type_count(VC_MSG_RESUME) > resume0, "PAUSE answered with RESUME");

    shim_idle_hook = NULL;
}

/* ------------------------------------------------------- negatives + emu */
static void test_negative_and_emulated(void)
{
    char buf[8]; u32 msgid;
    static u8 huge[VC_SLOT_SIZE];
    CHECK(cz_vchiq_recv(0, buf, sizeof buf, &msgid, 5) == -CZ_EINVAL, "handle 0 recv");
    CHECK(cz_vchiq_send(0, "x", 1, 5) == -CZ_EINVAL, "handle 0 send");
    CHECK(cz_vchiq_close(99, 5) == -CZ_EINVAL, "bogus handle close");
    CHECK(cz_vchiq_open(VC_MAGIC, 8, 3, NULL, NULL, 5) == -CZ_EINVAL, "null handle open");

    /* A live service proves the size guard itself. */
    shim_idle_hook = drive;
    unsigned h3 = 0;
    CHECK(cz_vchiq_open(CZ_VCHIQ_FOURCC('H', '2', '6', '4'), 8, 3, &h3, NULL, 50) == 0,
          "open H264 for the size check");
    CHECK(cz_vchiq_send(h3, huge, sizeof huge, 10) == -CZ_EINVAL, "oversize send rejected");
    u32 before = cur_tx();
    CHECK(cz_vchiq_send(h3, huge, VC_SLOT_SIZE - sizeof(cz_vc_header_t), 40) == 0,
          "maximum payload accepted");
    CHECK(cur_tx() > before, "max payload published");
    shim_idle_hook = NULL;

    /* Emulated platforms degrade without hanging. */
    shim_platform(CZ_PLATFORM_EMU);
    int r = cz_vchiq_connect();
    CHECK(r == -CZ_ENODEV, "connect on emulated returns ENODEV (%d)", r);
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    CHECK(st.state == CZ_VCHIQ_EMULATED, "state emulated (%d)", (int)st.state);
    CHECK(strcmp(cz_vchiq_state_str(CZ_VCHIQ_EMULATED), "unavailable (emulated)") == 0,
          "emulated state text");
    CHECK(strstr(cz_vchiq_state_str(CZ_VCHIQ_CONNECTED), "connected") != NULL,
          "connected state text");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-v"))
        shim_verbose = 1;

    /* Section traces on stderr (-v): help locate hangs quickly. */
#define SEC(name) if (shim_verbose) { fprintf(stderr, "-- %s\n", #name); }
    SEC(layout); test_layout();
    SEC(transport); test_transport();
    SEC(armed_ringing); test_armed_ringing();
    SEC(connect); test_connect();
    SEC(doorbell_irq); test_doorbell_irq();
    SEC(wrap_padding); test_wrap_padding();
    SEC(services); test_services();
    SEC(negative_emulated); test_negative_and_emulated();

    printf("vc host tests: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
