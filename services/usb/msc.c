/* USB mass storage function: Bulk-Only Transport + SCSI transparent command
 * set over a HAL block device (include/cz/usb_msc.h).
 *
 * Everything below runs in the UDC driver's worker thread (gadget callbacks),
 * except the public cz_usb_msc_* calls.  Block device I/O happens inside the
 * completion callbacks; two 64 KiB buffers alternate so that the controller
 * moves one buffer while the card reads / writes the other.
 *
 * Bulk-Only Transport rules implemented (USB MSC BOT 1.0, chapter 6):
 *   - CBW valid = 31 bytes + signature; meaningful = no reserved flag bits,
 *     LUN 0, CB length 1..16.  Otherwise both bulk endpoints are stalled and
 *     stay stalled (CLEAR_FEATURE is ignored) until the Bulk-Only Mass
 *     Storage Reset (Reset Recovery).
 *   - The thirteen host/device cases (6.7): data the device does not want
 *     from the host is received and discarded (never a bulk-OUT stall, see
 *     Linux f_mass_storage: the controller may have ACKed it already); a
 *     host IN transfer longer than the data ends with a short packet / ZLP;
 *     no IN data at all (Hi > Dn, Hi <> Do) or an aborted read stalls
 *     bulk-IN; direction / length mismatches give a phase error CSW.
 *   - dCSWDataResidue = expected - processed.
 */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/fs_sd.h>
#include <cz/soc.h>
#include <cz/usb_udc.h>
#include <cz/usb_msc.h>
#include <stdio.h>
#include <string.h>
#include "usb_priv.h"

#define TAG       "usbmsc"
#define BUF_SIZE  (64 * 1024)
#define NBUF      2
#define BLK       512u
#define RESP_SIZE 4096

#define CBW_SIG   0x43425355u      /* "USBC" */
#define CSW_SIG   0x53425355u      /* "USBS" */
#define CSW_GOOD  0
#define CSW_FAIL  1
#define CSW_PHASE 2

/* INQUIRY strings: vendor 8, product 16, revision 4 characters (T10) */
#define INQ_VENDOR   "CardptOS"
#define INQ_PRODUCT  "Cardputer Zero"

enum {
    SC_TEST_UNIT_READY = 0x00, SC_REQUEST_SENSE = 0x03, SC_INQUIRY = 0x12, SC_MODE_SENSE_6 = 0x1A,
    SC_START_STOP_UNIT = 0x1B, SC_PREVENT_ALLOW = 0x1E, SC_READ_FORMAT_CAPACITIES = 0x23,
    SC_READ_CAPACITY_10 = 0x25, SC_READ_10 = 0x28, SC_WRITE_10 = 0x2A, SC_VERIFY_10 = 0x2F,
    SC_SYNC_CACHE_10 = 0x35, SC_MODE_SENSE_10 = 0x5A, SC_READ_16 = 0x88, SC_WRITE_16 = 0x8A,
    SC_SYNC_CACHE_16 = 0x91, SC_SERVICE_ACTION_IN_16 = 0x9E, SC_READ_12 = 0xA8, SC_WRITE_12 = 0xAA,
};
/* sense key << 16 | ASC << 8 | ASCQ */
#define SS_NO_SENSE                     0x000000u
#define SS_MEDIUM_NOT_PRESENT           0x023A00u
#define SS_UNRECOVERED_READ_ERROR       0x031100u
#define SS_WRITE_ERROR                  0x030C00u
#define SS_INVALID_COMMAND              0x052000u
#define SS_LBA_OUT_OF_RANGE             0x052100u
#define SS_INVALID_FIELD_IN_CDB         0x052400u
#define SS_SAVING_PARAMS_NOT_SUPPORTED  0x053900u
#define SS_MEDIUM_REMOVAL_PREVENTED     0x055302u
#define SS_WRITE_PROTECTED              0x072700u

enum { DIR_NONE = 0, DIR_IN = 1, DIR_OUT = 2 };
enum { PH_IDLE, PH_CBW, PH_DATA, PH_WEDGED };

typedef struct {
    cz_usb_req_t req;
    u8  *buf;
    bool busy;                 /* queued: free again in its completion */
    u32  gen;
} mbuf_t;

static struct {
    cz_mutex_t lock;           /* cz_usb_msc_start / stop */
    bool running;
    cz_blockdev_t *bd;
    cz_msc_info_t info;
    cz_waitq_t wq;
    bool media;                /* medium loaded (not ejected) */
    bool state_pending;        /* START STOP UNIT: state change published once */
    cz_msc_state_t pending;    /* the host has fetched its CSW (see apply_pending) */
    /* bus */
    bool enabled;
    u16  mps;
    u32  gen;                  /* ++ on reset / disable: older completions are stale */
    int  phase;
    bool wedged;
    mbuf_t data[NBUF], cbw, csw, resp;
    bool csw_next;             /* a CSW waits for the previous one's completion */
    u32  csw_tag, csw_residue;
    u8   csw_status;
    /* command */
    u32  tag, hlen;
    int  hdir;
    u8   cdb[16], cdblen;
    u32  sense, sense_info;
    bool sense_info_valid;
    u8   status;               /* CSW status */
    /* device intent (from the command decoder) */
    int  ddir;
    u32  dlen;
    bool stream;               /* READ / WRITE through the block device */
    u64  lba;
    /* data stage */
    int  xdir;                 /* direction of the data stage being run */
    u32  xlen;                 /* bytes moved in the data stage */
    u32  keep;                 /* OUT: first `keep` bytes are processed, rest dropped */
    u32  queued, done, inflight, ok;
    bool zero_end;             /* IN: host wants more: end with short packet / ZLP */
    bool halt_in;              /* stall bulk-IN instead of sending data */
    bool io_err, short_out;
    u64  bd_lba;               /* next block written (OUT completions) */
} m;

static void req_done(cz_usb_req_t *r);
static void got_cbw(u32 len);

/* ------------------------------------------------------------ helpers */
static u32 be16(const u8 *p) { return (u32)p[0] << 8 | p[1]; }
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u64 be64(const u8 *p) { return (u64)be32(p) << 32 | be32(p + 4); }
static u32 le32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void put_be16(u8 *p, u32 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void put_be32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static void put_le32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static void set_state(cz_msc_state_t s)
{
    if (m.info.state == s)
        return;
    m.info.state = s;
    m.info.state_seq++;
    cz_waitq_wake_all(&m.wq);
}

/* Eject / load are published after the command's CSW went out: an app that
 * stops the drive as soon as it sees CZ_MSC_EJECTED must not take the device
 * off the bus before the host got the status of its START STOP UNIT. */
static void defer_state(cz_msc_state_t s)
{
    m.pending = s;
    m.state_pending = true;
}

static void apply_pending(void)
{
    if (m.state_pending) {
        m.state_pending = false;
        set_state(m.pending);
    }
}

static void sync_bd(void)
{
    if (m.bd && m.bd->sync && m.bd->sync(m.bd))
        CZ_LOGW(TAG, "sync of %s failed", m.bd->name);
}

static bool queue(mbuf_t *b, u8 ep, u32 len, bool zero)
{
    cz_usb_req_t *r = &b->req;
    memset(r, 0, sizeof(*r));
    r->buf = b->buf;
    r->length = len;
    r->zero = zero;
    r->complete = req_done;
    r->ctx = b;
    b->gen = m.gen;
    b->busy = true;
    int e = cz_udc_ep_queue(ep, r);
    if (e) {
        b->busy = false;
        if (m.enabled && e != -CZ_ESHUTDOWN)
            CZ_LOGW(TAG, "queue on ep %02x failed: %d", ep, e);
        return false;
    }
    return true;
}

static void dequeue(mbuf_t *b, u8 ep)
{
    if (b->busy)
        cz_udc_ep_dequeue(ep, &b->req);
}

static void queue_cbw(void)
{
    if (!m.enabled || m.cbw.busy)
        return;
    queue(&m.cbw, USBG_EP_OUT, m.mps, false);
}

static void fail(u32 sense)
{
    m.sense = sense;
    m.sense_info_valid = false;
    m.status = CSW_FAIL;
}

static void fail_at(u32 sense, u64 lba)
{
    fail(sense);
    m.sense_info = (u32)lba;
    m.sense_info_valid = lba <= 0xFFFFFFFFu;
}

/* --------------------------------------------------------------- CSW */
static void queue_csw(void)
{
    u8 *p = m.csw.buf;
    put_le32(p, CSW_SIG);
    put_le32(p + 4, m.csw_tag);
    put_le32(p + 8, m.csw_residue);
    p[12] = m.csw_status;
    if (!queue(&m.csw, USBG_EP_IN, 13, false))
        apply_pending();
}

static void send_csw(u32 residue)
{
    if (m.status != CSW_GOOD)
        m.info.errors++;
    m.phase = PH_CBW;
    m.csw_tag = m.tag;
    m.csw_residue = residue;
    m.csw_status = m.status;
    /* The previous CSW's request may still be owned by the UDC although the
     * host has it (it sent this command's CBW after reading it): the UDC can
     * report the CBW before that IN completion (DWC2 drains the RX FIFO
     * before the endpoint interrupts).  Queue this CSW from that completion. */
    if (m.csw.busy)
        m.csw_next = true;
    else
        queue_csw();
    queue_cbw();
}

static void finish_data(void)
{
    u32 residue = 0;
    if (m.hdir == DIR_IN) {
        bool ended = m.done == m.hlen || (m.zero_end && m.done == m.xlen && m.xlen > 0);
        if (!ended)
            cz_udc_ep_set_halt(USBG_EP_IN, true);
        residue = m.hlen - m.done;
    } else if (m.hdir == DIR_OUT) {
        residue = m.hlen - m.ok;
    }
    send_csw(residue);
}

/* ---------------------------------------------------------- data stage */
static mbuf_t *free_buf(void)
{
    for (int i = 0; i < NBUF; i++)
        if (!m.data[i].busy)
            return &m.data[i];
    return NULL;
}

static void pump(void)
{
    if (!m.enabled || m.phase != PH_DATA)
        return;
    if (m.xdir == DIR_IN) {
        if (!m.stream) {
            if (m.queued < m.xlen && !m.resp.busy) {
                if (queue(&m.resp, USBG_EP_IN, m.xlen, m.zero_end)) {
                    m.queued = m.xlen;
                    m.inflight++;
                } else {
                    m.io_err = true;
                }
            }
        } else {
            mbuf_t *b;
            while (m.queued < m.xlen && !m.io_err && (b = free_buf())) {
                u32 n = CZ_MIN((u32)BUF_SIZE, m.xlen - m.queued);
                u32 nblk = (n + BLK - 1) / BLK;
                int r = m.bd->read(m.bd, m.lba, nblk, b->buf);
                if (r) {
                    CZ_LOGW(TAG, "read %s lba %llu+%u: %d", m.bd->name, (unsigned long long)m.lba, nblk, r);
                    fail_at(SS_UNRECOVERED_READ_ERROR, m.lba);
                    m.io_err = true;
                    break;
                }
                m.lba += nblk;
                bool last = m.queued + n == m.xlen;
                if (!queue(b, USBG_EP_IN, n, last && m.zero_end)) {
                    m.io_err = true;
                    break;
                }
                m.queued += n;
                m.inflight++;
            }
        }
    } else if (m.xdir == DIR_OUT) {
        mbuf_t *b;
        while (m.queued < m.xlen && !m.short_out && (b = free_buf())) {
            u32 n = CZ_MIN((u32)BUF_SIZE, m.xlen - m.queued);
            if (!queue(b, USBG_EP_OUT, n, false)) {
                m.io_err = true;
                break;
            }
            m.queued += n;
            m.inflight++;
        }
    }
    if (m.inflight == 0 && (m.queued >= m.xlen || m.io_err || m.short_out))
        finish_data();
}

static void out_done(mbuf_t *b, u32 got, u32 asked)
{
    u32 start = m.done;
    m.done += got;
    if (!m.io_err && start < m.keep) {
        u32 use = CZ_MIN(m.done, m.keep) - start;
        u32 nblk = use / BLK;
        if (nblk) {
            int r = m.bd->write(m.bd, m.bd_lba, nblk, b->buf);
            if (r) {
                CZ_LOGW(TAG, "write %s lba %llu+%u: %d", m.bd->name, (unsigned long long)m.bd_lba, nblk, r);
                fail_at(SS_WRITE_ERROR, m.bd_lba);
                m.io_err = true;       /* keep receiving, drop the rest */
            } else {
                m.ok += nblk * BLK;
                m.info.write_bytes += nblk * BLK;
                m.info.last_io_us = cz_time_us();
                m.bd_lba += nblk;
            }
        }
    }
    if (got < asked) {
        /* short packet: the host ended its data stage early */
        m.short_out = true;
        for (int i = 0; i < NBUF; i++)
            if (&m.data[i] != b)
                dequeue(&m.data[i], USBG_EP_OUT);
    }
}

static void req_done(cz_usb_req_t *r)
{
    mbuf_t *b = r->ctx;
    b->busy = false;
    if (b == &m.csw) {
        if (m.csw_next) {      /* the next command's CSW waited for this request */
            m.csw_next = false;
            queue_csw();
            return;
        }
        apply_pending();
        return;
    }
    if (b == &m.cbw) {
        if (r->status == 0)
            got_cbw(r->actual);
        else if (m.enabled && m.phase == PH_CBW && b->gen != m.gen)
            queue_cbw();       /* cancelled by a reset: wait for the next CBW */
        return;
    }
    if (b->gen != m.gen) {     /* from before a reset: the buffer is free now */
        pump();
        return;
    }
    if (m.inflight)
        m.inflight--;
    if (r->status == -CZ_ESHUTDOWN)
        return;                /* endpoint disabled: reset / deconfigure follows */
    if (r->status) {
        if (r->status != -CZ_ECANCELED)
            m.io_err = true;
    } else if (m.xdir == DIR_IN) {
        m.done += r->actual;
        if (m.stream) {
            m.info.read_bytes += r->actual;
            m.info.last_io_us = cz_time_us();
        }
    } else {
        out_done(b, r->actual, r->length);
    }
    pump();
}

/* ------------------------------------------------------- SCSI commands */
static bool need_cdb(u8 len)
{
    if (m.cdblen >= len)
        return true;
    m.status = CSW_PHASE;      /* as Linux f_mass_storage */
    return false;
}

static bool need_medium(void)
{
    if (m.media)
        return true;
    fail(SS_MEDIUM_NOT_PRESENT);
    return false;
}

static void reply(u32 natural, u32 alloc)
{
    m.ddir = DIR_IN;
    m.dlen = CZ_MIN(natural, alloc);
}

static void do_inquiry(void)
{
    u8 *b = m.resp.buf;
    if (m.cdb[1] & 0x03) {     /* EVPD / CmdDt: no vital product data pages */
        fail(SS_INVALID_FIELD_IN_CDB);
        return;
    }
    if (m.cdb[2]) {
        fail(SS_INVALID_FIELD_IN_CDB);
        return;
    }
    memset(b, 0, 36);
    b[0] = 0x00;               /* direct access block device */
    b[1] = 0x80;               /* removable medium */
    b[2] = 0x02;               /* SCSI-2 (as Linux f_mass_storage) */
    b[3] = 0x02;               /* response data format 2 */
    b[4] = 31;                 /* additional length */
    memset(b + 8, ' ', 28);
    memcpy(b + 8, INQ_VENDOR, strlen(INQ_VENDOR) > 8 ? 8 : strlen(INQ_VENDOR));
    memcpy(b + 16, INQ_PRODUCT, strlen(INQ_PRODUCT) > 16 ? 16 : strlen(INQ_PRODUCT));
    /* revision: OS version digits, e.g. "0.1 " */
    extern const char cz_version_string[];
    const char *v = cz_version_string;
    while (*v && (*v < '0' || *v > '9'))
        v++;
    for (int i = 0; i < 4 && v[i] && v[i] != ' ' && v[i] != '('; i++)
        b[32 + i] = (u8)v[i];
    reply(36, be16(m.cdb + 3));          /* allocation length */
}

static void do_request_sense(void)
{
    u8 *b = m.resp.buf;
    memset(b, 0, 18);
    b[0] = 0x70 | (m.sense_info_valid ? 0x80 : 0);   /* current, fixed format */
    b[2] = (u8)(m.sense >> 16);
    if (m.sense_info_valid)
        put_be32(b + 3, m.sense_info);
    b[7] = 10;                 /* additional sense length */
    b[12] = (u8)(m.sense >> 8);
    b[13] = (u8)m.sense;
    m.sense = SS_NO_SENSE;
    m.sense_info_valid = false;
    reply(18, m.cdb[4]);
}

static void do_mode_sense(bool ten)
{
    u8 *b = m.resp.buf;
    u8 pc = m.cdb[2] >> 6, page = m.cdb[2] & 0x3F;
    if (pc == 3) {
        fail(SS_SAVING_PARAMS_NOT_SUPPORTED);
        return;
    }
    if ((page != 0x08 && page != 0x3F) || m.cdb[3]) {
        fail(SS_INVALID_FIELD_IN_CDB);
        return;
    }
    int hdr = ten ? 8 : 4;
    memset(b, 0, 64);
    u8 wp = m.info.read_only ? 0x80 : 0x00;
    u8 *p = b + hdr;
    /* caching mode page (as Linux f_mass_storage): WCE set so that hosts send
     * SYNCHRONIZE CACHE, which flushes the block device */
    p[0] = 0x08;
    p[1] = 18;
    if (pc != 1) {             /* current / default values; changeable: zero */
        p[2] = 0x04;
        put_be16(p + 4, 0xFFFF);
        put_be16(p + 8, 0xFFFF);
        put_be16(p + 10, 0xFFFF);
    }
    int len = hdr + 20;
    if (ten) {
        put_be16(b, (u32)(len - 2));
        b[3] = wp;
        reply((u32)len, be16(m.cdb + 7));
    } else {
        b[0] = (u8)(len - 1);
        b[2] = wp;
        reply((u32)len, m.cdb[4]);
    }
}

static void do_read_capacity(bool sixteen)
{
    u8 *b = m.resp.buf;
    u64 last = m.bd->num_blocks - 1;
    if (!sixteen) {
        u8 pmi = m.cdb[8] & 1;
        if (!pmi && be32(m.cdb + 2)) {
            fail(SS_INVALID_FIELD_IN_CDB);
            return;
        }
        put_be32(b, last > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)last);
        put_be32(b + 4, BLK);
        reply(8, 8);
    } else {
        memset(b, 0, 32);
        put_be32(b, (u32)(last >> 32));
        put_be32(b + 4, (u32)last);
        put_be32(b + 8, BLK);
        reply(32, be32(m.cdb + 10));
    }
}

static void do_read_format_capacities(void)
{
    u8 *b = m.resp.buf;
    memset(b, 0, 12);
    b[3] = 8;                  /* capacity list length */
    u64 n = m.bd->num_blocks;
    put_be32(b + 4, n > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)n);
    b[8] = 0x02;               /* formatted media */
    b[9] = 0; b[10] = (u8)(BLK >> 8); b[11] = (u8)BLK;
    reply(12, be16(m.cdb + 7));
}

static bool range_ok(u64 lba, u64 count)
{
    if (lba > m.bd->num_blocks || count > m.bd->num_blocks - lba) {
        fail_at(SS_LBA_OUT_OF_RANGE, lba);
        return false;
    }
    return true;
}

static void do_rw(bool write, u64 lba, u64 count)
{
    if (!need_medium())
        return;
    if (write && m.info.read_only) {
        fail(SS_WRITE_PROTECTED);
        return;
    }
    if (!range_ok(lba, count))
        return;
    if (count * BLK > 0xFFFFFFFFull) {
        fail(SS_INVALID_FIELD_IN_CDB);
        return;
    }
    m.ddir = write ? DIR_OUT : DIR_IN;
    m.dlen = (u32)(count * BLK);
    m.stream = true;
    m.lba = lba;
}

static void do_verify(void)
{
    if (!need_medium())
        return;
    if (m.cdb[1] & 0x02) {     /* BYTCHK: compare with host data - unsupported */
        fail(SS_INVALID_FIELD_IN_CDB);
        return;
    }
    u64 lba = be32(m.cdb + 2);
    u32 count = be16(m.cdb + 7);
    if (!range_ok(lba, count))
        return;
    /* read the blocks back (medium check) into a free data buffer, or the
     * response buffer while both are still owned by cancelled requests */
    mbuf_t *fb = free_buf();
    u8 *b = fb ? fb->buf : m.resp.buf;
    u32 step = (fb ? BUF_SIZE : RESP_SIZE) / BLK;
    for (u32 i = 0; i < count; i += step) {
        u32 n = CZ_MIN(step, count - i);
        if (m.bd->read(m.bd, lba + i, n, b)) {
            fail_at(SS_UNRECOVERED_READ_ERROR, lba + i);
            return;
        }
    }
}

static void do_start_stop(void)
{
    bool loej = m.cdb[4] & 0x02, start = m.cdb[4] & 0x01;
    if (m.cdb[4] & 0xF0)       /* power condition: accepted, nothing to do */
        return;
    if (!loej) {
        if (!start)            /* STOP: flush (Linux udisks "power off") */
            sync_bd();
        return;
    }
    if (!start) {
        if (m.info.prevent_removal) {
            fail(SS_MEDIUM_REMOVAL_PREVENTED);
            return;
        }
        sync_bd();
        if (m.media) {
            m.media = false;
            CZ_LOGI(TAG, "medium ejected by the host");
            defer_state(CZ_MSC_EJECTED);
        }
    } else if (!m.media) {
        m.media = true;
        CZ_LOGI(TAG, "medium loaded by the host");
        defer_state(CZ_MSC_CONNECTED);
    }
}

/* Decode + run the command: sets m.ddir / m.dlen (device intent), m.status
 * and the sense data; builds small responses in m.resp. */
static void scsi_command(void)
{
    u8 op = m.cdb[0];
    m.ddir = DIR_NONE;
    m.dlen = 0;
    m.stream = false;
    m.status = CSW_GOOD;
    if (op != SC_REQUEST_SENSE) {
        m.sense = SS_NO_SENSE;
        m.sense_info_valid = false;
    }
    switch (op) {
    case SC_TEST_UNIT_READY:
        if (need_cdb(6))
            need_medium();
        break;
    case SC_REQUEST_SENSE:
        if (need_cdb(6))
            do_request_sense();
        break;
    case SC_INQUIRY:
        if (need_cdb(6))
            do_inquiry();
        break;
    case SC_MODE_SENSE_6:
        if (need_cdb(6))
            do_mode_sense(false);
        break;
    case SC_MODE_SENSE_10:
        if (need_cdb(10))
            do_mode_sense(true);
        break;
    case SC_START_STOP_UNIT:
        if (need_cdb(6))
            do_start_stop();
        break;
    case SC_PREVENT_ALLOW:
        if (need_cdb(6)) {
            if (m.cdb[4] & ~1u) {
                fail(SS_INVALID_FIELD_IN_CDB);
                break;
            }
            m.info.prevent_removal = m.cdb[4] & 1;
        }
        break;
    case SC_READ_FORMAT_CAPACITIES:
        if (need_cdb(10) && need_medium())
            do_read_format_capacities();
        break;
    case SC_READ_CAPACITY_10:
        if (need_cdb(10) && need_medium())
            do_read_capacity(false);
        break;
    case SC_SERVICE_ACTION_IN_16:
        if (!need_cdb(16))
            break;
        if ((m.cdb[1] & 0x1F) != 0x10) {
            fail(SS_INVALID_COMMAND);
            break;
        }
        if (need_medium())
            do_read_capacity(true);
        break;
    case SC_READ_10:
    case SC_WRITE_10:
        if (need_cdb(10))
            do_rw(op == SC_WRITE_10, be32(m.cdb + 2), be16(m.cdb + 7));
        break;
    case SC_READ_12:
    case SC_WRITE_12:
        if (need_cdb(12))
            do_rw(op == SC_WRITE_12, be32(m.cdb + 2), be32(m.cdb + 6));
        break;
    case SC_READ_16:
    case SC_WRITE_16:
        if (need_cdb(16))
            do_rw(op == SC_WRITE_16, be64(m.cdb + 2), be32(m.cdb + 10));
        break;
    case SC_VERIFY_10:
        if (need_cdb(10))
            do_verify();
        break;
    case SC_SYNC_CACHE_10:
    case SC_SYNC_CACHE_16:
        if (need_cdb(op == SC_SYNC_CACHE_10 ? 10 : 16) && need_medium()) {
            if (m.bd->sync && m.bd->sync(m.bd))
                fail(SS_WRITE_ERROR);
        }
        break;
    default:
        fail(SS_INVALID_COMMAND);
        break;
    }
    if (m.dlen == 0)
        m.ddir = DIR_NONE;
}

/* ----------------------------------------------------------------- BOT */
static void wedge(void)
{
    m.phase = PH_WEDGED;
    m.wedged = true;
    m.csw_next = false;
    dequeue(&m.csw, USBG_EP_IN);
    cz_udc_ep_set_halt(USBG_EP_IN, true);
    cz_udc_ep_set_halt(USBG_EP_OUT, true);
    m.info.errors++;
}

static void got_cbw(u32 len)
{
    if (!m.enabled || m.phase != PH_CBW)
        return;
    const u8 *c = m.cbw.buf;
    if (len != 31 || le32(c) != CBW_SIG) {
        CZ_LOGW(TAG, "invalid CBW (%u bytes, signature %08x): stalling until reset", len, le32(c));
        wedge();
        return;
    }
    u8 flags = c[12], lun = c[13], cblen = c[14];
    if ((flags & 0x7F) || lun || cblen < 1 || cblen > 16) {
        CZ_LOGW(TAG, "CBW not meaningful (flags %02x lun %u len %u): stalling until reset", flags, lun, cblen);
        wedge();
        return;
    }
    if (m.csw.busy)
        apply_pending();       /* the host has the last CSW (see send_csw) */
    m.info.commands++;
    m.tag = le32(c + 4);
    m.hlen = le32(c + 8);
    m.hdir = m.hlen == 0 ? DIR_NONE : (flags & 0x80) ? DIR_IN : DIR_OUT;
    m.cdblen = cblen;
    memset(m.cdb, 0, sizeof(m.cdb));
    memcpy(m.cdb, c + 15, cblen);

    scsi_command();

    /* resolve the thirteen cases into the data stage to run */
    m.xdir = m.hdir;
    m.xlen = 0;
    m.keep = 0;
    m.queued = m.done = m.inflight = m.ok = 0;
    m.zero_end = m.io_err = m.short_out = false;
    m.bd_lba = m.lba;
    if (m.status == CSW_PHASE) {
        m.ddir = DIR_NONE;     /* bad command length: nothing is moved */
        m.dlen = 0;
        m.stream = false;
    }
    if (m.hdir == DIR_NONE) {
        if (m.ddir != DIR_NONE)
            m.status = CSW_PHASE;                    /* cases 2, 3 */
        m.xdir = DIR_NONE;
    } else if (m.hdir == DIR_IN) {
        if (m.ddir == DIR_OUT) {
            m.status = CSW_PHASE;                    /* case 8 */
        } else if (m.ddir == DIR_IN) {
            if (m.hlen < m.dlen) {
                m.status = CSW_PHASE;                /* case 7 */
                m.xlen = m.hlen;
            } else {
                m.xlen = m.dlen;                     /* cases 5, 6 */
                m.zero_end = m.hlen > m.dlen;
            }
        }
        /* xlen == 0 (cases 4, 8): bulk-IN is stalled by finish_data() */
    } else {
        m.xlen = m.hlen;       /* always take everything the host sends */
        if (m.ddir == DIR_IN) {
            m.status = CSW_PHASE;                    /* case 10 */
        } else if (m.ddir == DIR_OUT) {
            if (m.hlen < m.dlen) {
                m.status = CSW_PHASE;                /* case 13: drop it */
            } else {
                m.keep = m.dlen;                     /* cases 11, 12 */
            }
        }
        /* case 9: keep = 0, everything is discarded */
    }
    m.phase = PH_DATA;
    pump();
}

static void bot_reset(void)
{
    /* Bulk-Only Mass Storage Reset: abort the command, ready for a CBW.  The
     * halts stay until the host clears them (Reset Recovery). */
    apply_pending();
    m.gen++;
    m.wedged = false;
    for (int i = 0; i < NBUF; i++) {
        dequeue(&m.data[i], USBG_EP_IN);
        dequeue(&m.data[i], USBG_EP_OUT);
    }
    dequeue(&m.resp, USBG_EP_IN);
    m.csw_next = false;
    dequeue(&m.csw, USBG_EP_IN);
    m.inflight = 0;
    m.phase = PH_CBW;
    m.cbw.gen = m.gen;          /* a CBW request still queued stays valid */
    queue_cbw();
}

/* ------------------------------------------------------ function hooks */
static void f_enable(int speed, u16 mps)
{
    apply_pending();
    m.enabled = true;
    m.mps = mps;
    m.info.speed = speed;
    m.gen++;
    m.wedged = false;
    m.csw_next = false;
    m.inflight = 0;
    m.phase = PH_CBW;
    if (m.info.state == CZ_MSC_WAITING || m.info.state == CZ_MSC_DISCONNECTED) {
        m.media = true;
        set_state(CZ_MSC_CONNECTED);
    }
    queue_cbw();
}

static void f_disable(bool host_released)
{
    apply_pending();
    m.enabled = false;
    m.gen++;
    m.phase = PH_IDLE;
    m.wedged = false;
    m.csw_next = false;
    m.inflight = 0;
    m.info.prevent_removal = false;
    if (host_released && m.info.state == CZ_MSC_CONNECTED) {
        /* SET_CONFIGURATION(0): the host let go of the device (Linux
         * deauthorize / udisks power-off) - same as an eject */
        sync_bd();
        m.media = false;
        CZ_LOGI(TAG, "host deconfigured the device: treated as eject");
        set_state(CZ_MSC_EJECTED);
    }
}

static int f_setup(const cz_usb_setup_t *s)
{
    if (s->bRequest == 0xFF && s->bmRequestType == 0x21 && s->wValue == 0 && s->wLength == 0) {
        CZ_LOGI(TAG, "bulk-only mass storage reset");
        bot_reset();
        return 0;
    }
    if (s->bRequest == 0xFE && s->bmRequestType == 0xA1 && s->wValue == 0 && s->wLength >= 1) {
        u8 maxlun = 0;
        return usbg_ep0_reply(&maxlun, 1, s->wLength);
    }
    return -1;
}

static bool f_may_clear_halt(u8 ep)
{
    (void)ep;
    return !m.wedged;
}

static void f_event(int ev, int speed)
{
    apply_pending();
    switch (ev) {
    case USBG_EV_RESET:
        m.info.speed = speed;
        if (m.info.suspended) {
            m.info.suspended = false;
            m.info.state_seq++;
            cz_waitq_wake_all(&m.wq);
        }
        break;
    case USBG_EV_SUSPEND:
        /* PC asleep, or cable pulled where VBUS is not sensed (the bus looks
         * the same).  Never treat it as a disconnect: a sleeping PC still has
         * the FAT mounted, remounting it here could corrupt it.  Flush and tell
         * the UI instead. */
        if (m.info.state == CZ_MSC_CONNECTED && !m.info.suspended) {
            sync_bd();
            m.info.suspended = true;
            m.info.state_seq++;
            cz_waitq_wake_all(&m.wq);
        }
        break;
    case USBG_EV_RESUME:
        if (m.info.suspended) {
            m.info.suspended = false;
            m.info.state_seq++;
            cz_waitq_wake_all(&m.wq);
        }
        break;
    case USBG_EV_DISCONNECT:
        if (m.info.state == CZ_MSC_CONNECTED || m.info.state == CZ_MSC_EJECTED) {
            sync_bd();
            CZ_LOGI(TAG, "host disconnected");
            m.info.suspended = false;
            set_state(CZ_MSC_DISCONNECTED);
        }
        m.info.speed = CZ_USB_SPEED_UNKNOWN;
        break;
    default:
        break;
    }
}

const usbg_func_t usb_msc_func = {
    .cls = 0x08, .subcls = 0x06, .proto = 0x50,     /* mass storage, SCSI, BOT */
    .enable = f_enable,
    .disable = f_disable,
    .setup = f_setup,
    .may_clear_halt = f_may_clear_halt,
    .event = f_event,
};

/* ---------------------------------------------------------- public API */
static void make_serial(char *out, size_t n, const char *dev)
{
    cz_sd_info_t si;
    memset(&si, 0, sizeof(si));
    if (!strncmp(dev, "sd", 2) && cz_sd_info(&si) == 0 && si.present) {
        /* card identity (CID): manufacturer, OEM, serial, date */
        snprintf(out, n, "%02X%02X%02X%08X%02X%X", si.manufacturer, (u8)si.oem[0], (u8)si.oem[1],
                 (unsigned)si.serial, (unsigned)(si.year >= 2000 ? si.year - 2000 : 0) & 0xFF,
                 si.month & 0xF);
        return;
    }
    u64 bs = 0;
    if (cz_mbox_get_board_serial(&bs) == 0 && bs) {
        snprintf(out, n, "%016llX", (unsigned long long)bs);
        return;
    }
    snprintf(out, n, "000000000001");
}

static void free_bufs(void)
{
    for (int i = 0; i < NBUF; i++) {
        cz_free(m.data[i].buf);
        m.data[i].buf = NULL;
    }
    cz_free(m.cbw.buf);
    cz_free(m.csw.buf);
    cz_free(m.resp.buf);
    m.cbw.buf = m.csw.buf = m.resp.buf = NULL;
}

/* The USB serial console (acm.c) gives the port up while the drive runs. */
static int msc_start(const char *blockdev, bool read_only);

int cz_usb_msc_start(const char *blockdev, bool read_only)
{
    int r = msc_start(blockdev, read_only);
    if (r && r != -CZ_EBUSY && usbg_port_hook)
        usbg_port_hook(false);
    return r;
}

static int msc_start(const char *blockdev, bool read_only)
{
    if (!blockdev)
        blockdev = "sd0";
    cz_mutex_lock(&m.lock);
    if (m.running) {
        cz_mutex_unlock(&m.lock);
        return -CZ_EBUSY;
    }
    if (usbg_port_hook)
        usbg_port_hook(true);
    cz_blockdev_t *bd = cz_blockdev_find(blockdev);
    if (!cz_udc_present() || !bd || !bd->num_blocks || bd->block_size != BLK || !bd->read ||
        (!bd->write && !read_only)) {
        cz_mutex_unlock(&m.lock);
        return -CZ_ENODEV;
    }
    for (int i = 0; i < NBUF; i++)
        m.data[i].buf = cz_memalign(64, BUF_SIZE);
    m.cbw.buf = cz_memalign(64, 512);
    m.csw.buf = cz_memalign(64, 64);
    m.resp.buf = cz_memalign(64, RESP_SIZE);
    if (!m.data[NBUF - 1].buf || !m.data[0].buf || !m.cbw.buf || !m.csw.buf || !m.resp.buf) {
        free_bufs();
        cz_mutex_unlock(&m.lock);
        return -CZ_ENOMEM;
    }
    for (int i = 0; i < NBUF; i++)
        m.data[i].busy = false;
    m.cbw.busy = m.csw.busy = m.resp.busy = false;
    m.csw_next = false;
    m.bd = bd;
    m.media = true;
    m.enabled = false;
    m.state_pending = false;
    m.wedged = false;
    m.phase = PH_IDLE;
    m.sense = SS_NO_SENSE;
    m.sense_info_valid = false;
    u32 seq = m.info.state_seq;
    memset(&m.info, 0, sizeof(m.info));
    m.info.state_seq = seq;
    m.info.state = CZ_MSC_OFF;
    m.info.read_only = read_only;
    m.info.blocks = bd->num_blocks;
    char serial[40];
    make_serial(serial, sizeof(serial), blockdev);
    set_state(CZ_MSC_WAITING);
    int r = usbg_start(&usb_msc_func, serial);
    if (r) {
        CZ_LOGE(TAG, "USB controller failed to start: %d", r);
        free_bufs();
        m.bd = NULL;
        set_state(CZ_MSC_ERROR);
        cz_mutex_unlock(&m.lock);
        return r;
    }
    m.running = true;
    CZ_LOGI(TAG, "exporting %s (%llu blocks%s), serial %s", blockdev, (unsigned long long)bd->num_blocks,
            read_only ? ", read-only" : "", serial);
    cz_mutex_unlock(&m.lock);
    return 0;
}

void cz_usb_msc_stop(void)
{
    cz_mutex_lock(&m.lock);
    if (m.running) {
        usbg_stop();           /* every request completed, no more callbacks */
        m.enabled = false;
        m.phase = PH_IDLE;
        sync_bd();
        free_bufs();
        m.running = false;
        CZ_LOGI(TAG, "stopped (%llu bytes read, %llu written, %u commands, %u errors)",
                (unsigned long long)m.info.read_bytes, (unsigned long long)m.info.write_bytes,
                m.info.commands, m.info.errors);
        m.bd = NULL;
    }
    m.info.prevent_removal = false;
    m.info.speed = CZ_USB_SPEED_UNKNOWN;
    m.state_pending = false;
    set_state(CZ_MSC_OFF);
    cz_mutex_unlock(&m.lock);
    if (usbg_port_hook)
        usbg_port_hook(false);
}

int cz_usb_msc_info(cz_msc_info_t *out)
{
    if (!out)
        return -CZ_EINVAL;
    *out = m.info;
    return 0;
}

int cz_usb_msc_wait(u32 seen, int timeout_ms)
{
    int r = cz_wait_event(&m.wq, m.info.state_seq != seen, timeout_ms);
    return r ? r : (int)m.info.state_seq;
}
