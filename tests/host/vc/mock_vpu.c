/* Mock VPU peer implementation (see mock_vpu.h).  All master-side arithmetic
 * mirrors drivers/vc/vchiq.c so the two sides interoperate exactly like ARM
 * and firmware do on hardware.                                            */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/mmal.h>            /* just the service fourcc for OPEN counting */
#include "mock_vpu.h"
#include "mock_zero.h"


/* ---- fake hardware hooks (declared by vc_priv.h host branch) ------------- */
static u32 bell_status;
static unsigned bell0_reads, bell2_writes;
static int mbox_calls;
static u32 mbox_bus;
static int mbox_fail_rc;

u32 vc_hw_rd(u32 off)
{
    if (off == VC_BELL0) {              /* read acknowledges + clears        */
        bell0_reads++;
        u32 v = bell_status;
        bell_status = 0;
        return v;
    }
    return 0;
}

void vc_hw_wr(u32 off, u32 val)
{
    (void)val;
    if (off == VC_BELL2)               /* ARM ringing the VPU               */
        bell2_writes++;
}

void vc_hw_irq_attach(void (*h)(int, void *)) { (void)h; }   /* tests call the handler */

int vc_hw_mbox_vchiq_init(u32 bus)
{
    mbox_calls++;
    mbox_bus = bus;
    if (mbox_fail_rc)
        return mbox_fail_rc;
    /* The firmware accepts the channel base and brings up its master side
     * exactly like start_x.elf does: seed its slot queue, mark itself
     * initialised, and park its handlers (armed).                       */
    cz_vc_slot_zero_t *z = (cz_vc_slot_zero_t *)vc_slot_base();
    z->master.slot_sync = 1;
    z->master.slot_first = 2;
    z->master.slot_last = 33 - 1;
    z->master.slot_queue_recycle = 31;
    for (int i = 0; i < 31; i++)
        z->master.slot_queue[i] = 2 + i;
    z->master.trigger.armed = 1;       /* firmware slot handler waiting      */
    z->master.recycle.armed = 1;
    VC_WMB();
    z->master.initialised = 1;
    return 0;
}

void mock_mbox_fail(int rc) { mbox_fail_rc = rc; }
int  mock_mbox_calls(void) { return mbox_calls; }
u32  mock_mbox_bus(void) { return mbox_bus; }
void mock_ring_arm_bell(void) { bell_status |= VC_ARM_DS_ACTIVE; }
unsigned mock_bell0_reads(void) { return bell0_reads; }
unsigned mock_bell2_writes(void) { return bell2_writes; }
const cz_vc_slot_zero_t *mock_z(void) { return (cz_vc_slot_zero_t *)vc_slot_base(); }

/* ---- master-side peer state ---------------------------------------------- */
#define MOCK_PORT 7                    /* the VPU service port we hand out  */
#define MOCK_DATA_CAP 512

static u32 m_tx_pos;
static char *m_tx_slot;
static int m_avail;                     /* queue positions the ARM made good  */
static u32 m_rx_pos;
static const char *m_rx_slot;
static cz_vc_slot_info_t *m_rx_info;
static unsigned counts[32];
static unsigned msgs_total;
static unsigned last_size, last_src, last_dst;
static u32 last_msgid;
static int last_fourcc;
static short last_open_ver, last_open_min;
static unsigned open_test_n, open_t2_n, arm_close_n;
static u8 last_data[MOCK_DATA_CAP];
static unsigned last_data_len, data_count;
static unsigned open_mmal_n;                 /* OPENs for lowercase 'mmal'   */
static mock_data_fn data_handler;             /* worker side of an MMAL peer  */
bool mock_rx_drop_done;
int mock_smem_port = -1;                      /* the ARM's port of 'SMEM'     */
bool mock_refuse_smem;
static unsigned reply_errs;                  /* stalled mock_send_data calls  */

void mock_set_data_handler(mock_data_fn fn) { data_handler = fn; }
unsigned mock_reply_send_errors(void) { return reply_errs; }

void mock_reset_records(void)
{
    memset(counts, 0, sizeof(counts));
    msgs_total = 0; last_size = last_src = last_dst = 0; last_msgid = 0;
    last_fourcc = 0; last_open_ver = last_open_min = 0;
    open_test_n = open_t2_n = arm_close_n = data_count = last_data_len = 0;
    open_mmal_n = reply_errs = 0;
}

unsigned mock_type_count(unsigned t) { return t < 32 ? counts[t] : 0; }
unsigned mock_msgs_total(void) { return msgs_total; }
u32  mock_rx_pos(void) { return m_rx_pos; }
unsigned mock_rx_index(void)
{
    if (!m_rx_info)
        return ~0u;
    return (unsigned)(m_rx_info - mock_z()->slots);
}
void mock_arm_master(int on)
{
    cz_vc_slot_zero_t *z = (cz_vc_slot_zero_t *)vc_slot_base();
    z->master.trigger.armed = on ? 1 : 0;
    z->master.recycle.armed = on ? 1 : 0;
}
unsigned mock_last_size(void) { return last_size; }
u32  mock_last_msgid(void) { return last_msgid; }
unsigned mock_last_src(void) { return last_src; }
unsigned mock_last_dst(void) { return last_dst; }
int  mock_last_fourcc(void) { return last_fourcc; }
short mock_last_open_version(void) { return last_open_ver; }
short mock_last_open_version_min(void) { return last_open_min; }
unsigned mock_open_seen(u32 fourcc)
{
    if (fourcc == (u32)CZ_VCHIQ_FOURCC('T', 'E', 'S', 'T')) return open_test_n;
    if (fourcc == (u32)CZ_VCHIQ_FOURCC('T', '2', '-', '-')) return open_t2_n;
    if (fourcc == (u32)CZ_MMAL_SERVICE_FOURCC) return open_mmal_n;
    return 0;
}
const u8 *mock_last_data(void) { return last_data; }
unsigned mock_data_count(void) { return data_count; }
unsigned mock_close_from_arm(void) { return arm_close_n; }

/* ---- signalling toward the ARM (the peer's own event fields) ------------ */
static void mock_fire(cz_vc_remote_event_t *ev)
{
    VC_WMB();
    ev->fired = 1;                     /* slave field: woke the ARM side     */
    VC_DSB();
    bell_status |= VC_ARM_DS_ACTIVE;   /* always ring, like start_x does    */
}

/* ---- master transmit (mirror of vchiq.c's producer) --------------------- */
int mock_send(unsigned msgid, const void *payload, unsigned size)
{
    cz_vc_slot_zero_t *z = (cz_vc_slot_zero_t *)vc_slot_base();
    if (size > VC_SLOT_SIZE - sizeof(cz_vc_header_t))
        return -CZ_EINVAL;
    unsigned stride = vc_calc_stride(size);
    u32 pos = m_tx_pos;
    unsigned space = VC_SLOT_SIZE - (pos & VC_SLOT_MASK);
    if (stride > space) {
        cz_vc_header_t *pad = (cz_vc_header_t *)(m_tx_slot + (pos & VC_SLOT_MASK));
        pad->msgid = (int)VC_MSGID_PADDING;
        pad->size = space - sizeof(cz_vc_header_t);
        pos += space;
    }
    if ((pos & VC_SLOT_MASK) == 0) {
        int q = (int)(pos / VC_SLOT_SIZE);
        if (q >= m_avail) {            /* stall: flush and ask the ARM      */
            z->master.tx_pos = (int)pos;
            VC_WMB();
            mock_fire(&z->slave.trigger);
            return -CZ_EAGAIN;
        }
        int idx = z->master.slot_queue[q & VC_SLOT_QUEUE_MASK];
        m_tx_slot = VC_SLOT_DATA(vc_slot_base(), idx);
    }
    char *where = m_tx_slot + (pos & VC_SLOT_MASK);
    if (size)
        memcpy(where + sizeof(cz_vc_header_t), payload, size);
    cz_vc_header_t *h = (cz_vc_header_t *)where;
    h->msgid = (int)msgid;
    h->size = size;
    VC_WMB();
    m_tx_pos = pos + stride;
    z->master.tx_pos = (int)m_tx_pos;
    VC_WMB();
    mock_fire(&z->slave.trigger);
    return 0;
}

int mock_send_connect(void) { return mock_send(VC_MAKE_MSG(VC_MSG_CONNECT, 0, 0), NULL, 0); }
int mock_send_data(unsigned dstport, const void *p, unsigned size)
{
    int r = mock_send(VC_MAKE_MSG(VC_MSG_DATA, MOCK_PORT, dstport), p, size);
    /* A worker reply that could not be posted is lost traffic: count it so a
     * later timeout can be told apart from a genuinely slow peer.        */
    if (r != 0)
        reply_errs++;
    return r;
}
int mock_send_close(unsigned svc_port, unsigned dstport)
{
    return mock_send(VC_MAKE_MSG(VC_MSG_CLOSE, svc_port, dstport), NULL, 0);
}
int mock_pause(void) { return mock_send(VC_MAKE_MSG(VC_MSG_PAUSE, 0, 0), NULL, 0); }

/* ---- consume the ARM stream (mirror of parse_rx_slots / release) -------- */
static void mock_release(cz_vc_slot_info_t *info)
{
    cz_vc_slot_zero_t *z = (cz_vc_slot_zero_t *)vc_slot_base();
    unsigned idx = (unsigned)(info - z->slots);
    info->release_count++;
    if (info->release_count == info->use_count) {
        VC_RMB();
        int pos = z->slave.slot_queue_recycle;      /* producer = ARM       */
        z->slave.slot_queue[pos & VC_SLOT_QUEUE_MASK] = (int)idx;
        z->slave.slot_queue_recycle = pos + 1;
        mock_fire(&z->slave.recycle);
    }
}

int mock_step(void)
{
    cz_vc_slot_zero_t *z = (cz_vc_slot_zero_t *)vc_slot_base();
    /* our producer reclaiming master TX slots the ARM consumer released */
    while (m_avail != z->master.slot_queue_recycle) {
        (void)z->master.slot_queue[m_avail & VC_SLOT_QUEUE_MASK];
        m_avail++;
    }
    int n = 0;
    for (;;) {
        u32 tx = (u32)z->slave.tx_pos;
        while (m_rx_pos != tx) {
            if (!m_rx_slot) {
                u32 q = m_rx_pos / VC_SLOT_SIZE;
                unsigned idx = (unsigned)z->slave.slot_queue[q & VC_SLOT_QUEUE_MASK];
                m_rx_slot = VC_SLOT_DATA(vc_slot_base(), idx);
                m_rx_info = &z->slots[idx];
                m_rx_info->use_count = 1;
                m_rx_info->release_count = 0;
            }
            const cz_vc_header_t *h =
                (const cz_vc_header_t *)(m_rx_slot + (m_rx_pos & VC_SLOT_MASK));
            unsigned size = h->size;
            unsigned msgid = (unsigned)h->msgid;
            unsigned type = VC_MSG_TYPE(msgid);
            unsigned src = VC_MSG_SRCPORT(msgid);
            unsigned dst = VC_MSG_DSTPORT(msgid);
            last_msgid = msgid; last_size = size; last_src = src; last_dst = dst;
            if (type < 32)
                counts[type]++;
            msgs_total++;
            switch (type) {
            case VC_MSG_OPEN:
                if (size >= sizeof(cz_vc_open_payload_t)) {
                    /* Answer right away: the mock is single threaded and the
                     * reply only touches master TX fields, never the stream
                     * we are walking.                                     */
                    cz_vc_open_payload_t p;
                    memcpy(&p, m_rx_slot + (m_rx_pos & VC_SLOT_MASK) + sizeof(cz_vc_header_t),
                           sizeof(p));
                    last_fourcc = p.fourcc;
                    last_open_ver = p.version;
                    last_open_min = p.version_min;
                    if ((u32)p.fourcc == CZ_VCHIQ_FOURCC('T', 'E', 'S', 'T'))
                        open_test_n++;
                    if ((u32)p.fourcc == CZ_VCHIQ_FOURCC('T', '2', '-', '-'))
                        open_t2_n++;
                    if ((u32)p.fourcc == CZ_MMAL_SERVICE_FOURCC)
                        open_mmal_n++;   /* the MMAL client opened its service */
                    if ((u32)p.fourcc == CZ_VCHIQ_FOURCC('S', 'M', 'E', 'M')) {
                        if (mock_refuse_smem) {          /* as the firmware: a CLOSE */
                            mock_send(VC_MAKE_MSG(VC_MSG_CLOSE, 0, src), NULL, 0);
                            break;
                        }
                        mock_smem_port = (int)src;
                    }
                    cz_vc_openack_payload_t ack;
                    ack.version = VC_VERSION;
                    mock_send(VC_MAKE_MSG(VC_MSG_OPENACK, MOCK_PORT, src), &ack,
                              sizeof(ack));
                }
                break;
            case VC_MSG_CLOSE:
                if ((int)src == mock_smem_port)
                    mock_smem_port = -1;
                if (dst == MOCK_PORT) {
                    arm_close_n++;       /* our service close from the ARM  */
                    /* The acknowledge is a second CLOSE going back.       */
                    mock_send(VC_MAKE_MSG(VC_MSG_CLOSE, MOCK_PORT, src), NULL, 0);
                }
                break;
            case VC_MSG_DATA:
                if (size) {
                    unsigned c = size > MOCK_DATA_CAP ? MOCK_DATA_CAP : size;
                    memcpy(last_data,
                           m_rx_slot + (m_rx_pos & VC_SLOT_MASK) + sizeof(cz_vc_header_t), c);
                    last_data_len = c;
                } else {
                    last_data_len = 0;
                }
                data_count++;
                /* Reply to the port that asked (src), like OPEN_ACK does.  We
                 * are mid-walk but a reply only moves master TX fields.    */
                if ((int)src == mock_smem_port && size)
                    mzero_smem_data(src, (const u8 *)m_rx_slot + (m_rx_pos & VC_SLOT_MASK) +
                                    sizeof(cz_vc_header_t), size);
                else if (data_handler && size)
                    data_handler(src,
                                 (const u8 *)m_rx_slot + (m_rx_pos & VC_SLOT_MASK) +
                                 sizeof(cz_vc_header_t), size);
                break;
            case VC_MSG_BULK_TX:
            case VC_MSG_BULK_RX:
                if (size >= 8) {
                    u32 pl[2];
                    memcpy(pl, m_rx_slot + (m_rx_pos & VC_SLOT_MASK) + sizeof(cz_vc_header_t), 8);
                    int actual = (int)pl[1];
                    if (type == VC_MSG_BULK_RX && shim_rx_base)
                        shim_rx_phase = (shim_rx_phase == 1 && pl[1] == shim_rx_bytes) ? 2 : 99;
                    if (type == VC_MSG_BULK_RX && mock_rx_drop_done)
                        break;
                    unsigned rtype = (type == VC_MSG_BULK_TX) ? VC_MSG_BULK_TX_DONE
                                                              : VC_MSG_BULK_RX_DONE;
                    mock_send(VC_MAKE_MSG(rtype, MOCK_PORT, src), &actual, sizeof(actual));
                }
                break;
            default:
                break;
            }
            m_rx_pos += vc_calc_stride(size);
            if ((m_rx_pos & VC_SLOT_MASK) == 0) {
                mock_release(m_rx_info);
                m_rx_slot = NULL;
                m_rx_info = NULL;
            }
            n++;
        }
        if ((u32)z->slave.tx_pos == tx)
            break;
    }
    return n;
}
