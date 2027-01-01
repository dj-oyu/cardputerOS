/* See mock_zero.h. */
#include <string.h>
#include <cz/smem.h>
#include <cz/board.h>
#include "mock_vpu.h"
#include "mock_mmal.h"
#include "mock_zero.h"
#include "tcheck.h"

extern void *shim_heap_by_bus(u32 bus);       /* shim.c */

mzero_knobs_t mzero;

static struct { u32 handle, addr, size, tag; int refs; bool freed; } L[32];
static struct { cz_mm_buffer_msg_t b; } Q[16];
static unsigned qn, imports, written, bulk, inputs, pending;
static u32 next_handle = 0xC0000001u, zero_port, out_port;
static bool eos, changing, out_on;
static u32 pic_w, pic_h;
static u8 seq;

void mzero_reset(void)
{
    memset(&mzero, 0, sizeof mzero);
    memset(L, 0, sizeof L);
    qn = imports = written = bulk = inputs = pending = 0;
    zero_port = out_port = 0;
    eos = changing = out_on = false;
    pic_w = MZERO_W;
    pic_h = MZERO_H;
    seq = 0;
}
unsigned mzero_lent(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 32; i++)
        n += L[i].handle != 0;
    return n;
}
unsigned mzero_imports(void) { return imports; }
unsigned mzero_written(void) { return written; }
unsigned mzero_bulk(void) { return bulk; }

static int find(u32 handle)
{
    for (int i = 0; i < 32; i++)
        if (handle && L[i].handle == handle)
            return i;
    return -1;
}

extern int mock_smem_port;
static void maybe_release(int i)
{
    if (!L[i].freed || L[i].refs || mzero.keep)
        return;
    u32 m[5] = { 0x8000000Bu, L[i].addr, L[i].size, L[i].tag, L[i].handle };
    memset(&L[i], 0, sizeof L[i]);
    mock_send_data((unsigned)mock_smem_port, m, sizeof m);
}

int mzero_smem_data(unsigned dstport, const u8 *payload, unsigned size)
{
    u32 w[15] = { 0 };
    memcpy(w, payload, size > sizeof w ? sizeof w : size);
    if (w[0] == 9) {
        CHECK(size == 12 && w[2] == 2, "CLIENT_VERSION 2");
        u32 a[2] = { 0x80000009u, 0 };
        u32 ask[5] = { 0x8000000Cu, 77, 4096, 4096, 0 };
        if (!mzero.mute) {
            mock_send_data(dstport, ask, sizeof ask);          /* must be refused, not fatal */
            mock_send_data(dstport, a, sizeof a);
        }
    } else if (w[0] == 10) {
        CHECK(size == 20 && w[2] == 77 && !w[3] && !w[4], "a request for memory is refused");
    } else if (w[0] == 8) {
        imports++;
        CHECK(size == 60 && w[2] == 1, "IMPORT, not cached");
        CHECK(!(w[3] & 4095) && !(w[4] & 4095) && w[4], "IMPORT of whole pages (%08x, %u)", w[3], w[4]);
        CHECK(shim_heap_by_bus(w[3]) != NULL, "IMPORT of live memory");
        u32 a[2] = { w[1], 0 };
        if ((int)imports != mzero.refuse_import) {
            int i = 0;
            while (L[i].handle) i++;
            L[i].handle = a[1] = next_handle++;
            L[i].addr = w[3];
            L[i].size = w[4];
            L[i].tag = w[5];
        }
        mock_send_data(dstport, a, sizeof a);
    } else if (w[0] == 4) {
        int i = find(w[2]);
        CHECK(size == 16 && i >= 0 && !L[i].freed, "FREE of a lent range");
        if (i >= 0) {
            L[i].freed = true;
            u32 a[2] = { w[1], 0 };
            mock_send_data(dstport, a, sizeof a);
            maybe_release(i);
        }
    } else {
        CHECK(false, "SMEM request %u", w[0]);
    }
    return 0;
}

bool mzero_param(u32 port, u32 id, u32 value)
{
    if (id != CZ_MMAL_PARAM_ZERO_COPY)
        return true;
    if (mzero.refuse_param)
        return false;
    zero_port = value ? port : 0;
    return true;
}

static void send_back(unsigned dst, const cz_mm_buffer_msg_t *b, u32 len, u32 flags)
{
    cz_mm_msg_t m;
    memset(&m, 0, sizeof m);
    m.h.magic = CZ_MMAL_MAGIC;
    m.h.type = CZ_MM_MSG_BUFFER_TO_HOST;
    m.u.buffer_from_host = *b;
    m.u.buffer_from_host.buffer_header.length = len;
    m.u.buffer_from_host.buffer_header.flags = flags;
    mock_send_data(dst, &m, sizeof m.h + sizeof m.u.buffer_from_host);
}

static void pop(unsigned dst, u32 len, u32 flags)
{
    cz_mm_buffer_msg_t b = Q[0].b;
    memmove(Q, Q + 1, --qn * sizeof Q[0]);
    int i = b.is_zero_copy ? find(b.buffer_header.data) : -1;
    if (i >= 0 && len) {
        u8 *p = shim_heap_by_bus(L[i].addr);
        CHECK(p && len <= L[i].size && !L[i].freed, "the picture fits into the lent range");
        if (p)
            memset(p, seq, len);
        written++;
    } else if (len) {
        bulk++;
    }
    send_back(dst, &b, len, flags);
    if (i >= 0) {
        L[i].refs--;
        maybe_release(i);
    }
}

static void send_format(unsigned dst)
{
    cz_mm_msg_t ev;
    cz_mm_fmt_changed_t fc;
    memset(&ev, 0, sizeof ev);
    memset(&fc, 0, sizeof fc);
    ev.h.magic = CZ_MMAL_MAGIC;
    ev.h.type = CZ_MM_MSG_EVENT_TO_HOST;
    ev.u.event_to_host.cmd = CZ_MMAL_EVENT_FORMAT_CHANGED;
    fc.buffer_size_min = fc.buffer_size_recommended = pic_w * pic_h * 3 / 2;
    fc.buffer_num_min = fc.buffer_num_recommended = 1;
    fc.format.type = CZ_MMAL_ES_VIDEO;
    fc.format.encoding = CZ_MMAL_ENC_I420;
    fc.es.video.width = fc.es.video.crop.width = pic_w;
    fc.es.video.height = fc.es.video.crop.height = pic_h;
    ev.u.event_to_host.length = offsetof(cz_mm_fmt_changed_t, extradata);
    memcpy(ev.u.event_to_host.data, &fc, ev.u.event_to_host.length);
    changing = true;
    mock_send_data(dst, &ev, sizeof ev.h + sizeof ev.u.event_to_host);
}

static void produce(unsigned dst)
{
    while (!changing && out_on && pending && qn) {
        pending--;
        seq++;
        pop(dst, pic_w * pic_h * 3 / 2, 0);
    }
    if (!changing && !pending && eos && qn) {
        eos = false;
        pop(dst, 0, CZ_MMAL_BH_FLAG_EOS);
    }
}

void mzero_post(unsigned dst, const cz_mm_msg_t *m, bool output)
{
    const cz_mm_buffer_msg_t *b = &m->u.buffer_from_host;
    if (output) {
        out_port = b->drvbuf.port_handle;
        CHECK(!!b->is_zero_copy == (out_port == zero_port), "is_zero_copy follows the port");
        if (b->is_zero_copy) {
            int i = find(b->buffer_header.data);
            CHECK(i >= 0 && !L[i].refs, "an output buffer is a lent range, queued once");
            if (i < 0)
                return;
            L[i].refs++;
            CHECK(b->buffer_header.alloc_size <= L[i].size, "no larger than lent");
        }
        CHECK(qn < 16, "output queue");
        Q[qn++].b = *b;
        produce(dst);
        return;
    }
    send_back(dst, b, 0, 0);
    if (b->buffer_header.length) {
        inputs++;
        if ((int)inputs == mzero.grow_at) {
            pic_w *= 2;
            pic_h *= 2;
        }
        if (inputs == 1 || (int)inputs == mzero.grow_at)
            send_format(dst);
        pending++;
    }
    if (b->buffer_header.flags & CZ_MMAL_BH_FLAG_EOS)
        eos = true;
    produce(dst);
}

void mzero_port_disabled(unsigned dst, u32 port)
{
    if (port != out_port)
        return;
    out_on = false;
    while (qn)
        pop(dst, 0, 0);
}

void mzero_port_enabled(u32 port)
{
    (void)port;                 /* inputs come first: what matters is that a change was committed */
    out_on = true;
    changing = false;
}
