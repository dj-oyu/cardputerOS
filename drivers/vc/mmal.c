/* Generic MMAL client over our VCHIQ transport (drivers/vc).
 *
 * Original C11, informed by the BSD-3-Clause Linux MMAL/VCHIQ reference in
 * tools/cache/ref/mmal/ (message framing, tunnel ordering, port bookkeeping);
 * no GPL source is copied.  The exact wire shapes and their offsets live in
 * include/cz/mmal.h with _Static_asserts measured against those headers.
 *
 * One service, synchronous request/reply: each request carries a per-message
 * context id and the reply is matched on (type, context).  Anything else that
 * arrives - events, service-closed notices, a late reply after a timeout - is
 * drained and logged instead of being mistaken for our answer.
 *
 * Power: the service opens lazily and closes again; nothing at boot, no
 * timers.  On emulated platforms every entry point returns -CZ_ENODEV.    */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/vchiq.h>
#include <cz/mmal.h>
#include <cz/services.h>
#include <string.h>

#include "vc_priv.h"

#define MM_TAG              "mmal"
#define MM_SYNC_MS          3000   /* upstream SYNC_MSG_TIMEOUT is 3 s      */

_Static_assert(VC_SVC_MSG_MAX >= CZ_MMAL_MSG_MAX_SIZE,
               "received MMAL messages must not be truncated");

static struct {
    cz_mutex_t lock;
    cz_mutex_t session_lock;  /* serializes streaming callers on VCHIQ FIFO  */
    bool opened;
    unsigned init_refs;       /* active cz_mmal_init() callers               */
    unsigned handle;
    short peer_version;
    volatile int last_error;
    u32 next_context;         /* never 0: 0 marks an unsolicited message     */
    u32 fourcc_override;      /* 0 = use CZ_MMAL_SERVICE_FOURCC              */
    short want_ver;           /* requested MMAL version (0 = pinned pair)    */
    short want_min;           /* requested minimum                         */
    /* Frames that arrive while an RPC is running must not be thrown away: a
     * live H.264 session queues buffers and then waits, and losing a
     * BUFFER_TO_HOST would strand it.  Small static ring, newest dropped
     * (loudly) when full - the policy the VCHIQ receive ring already uses. */
    struct { cz_mm_msg_t m; unsigned len; volatile int filled; } pend[16];   /* a disabled port returns all its buffers at once */
    volatile int pend_head, pend_tail;
    volatile u32 last_event;  /* EVENT_TO_HOST fourcc that was not a fmt change */
} mm;

/* Some firmware builds register the service under a different fourcc.  The
 * setting "mmal.fourcc" (hex integer) selects it; leave it unset for the
 * lowercase 'mmal' that upstream MMAL clients use.  The settings store is an
 * optional dependency here (the host suite links without it), so take it the
 * same way drivers/board does.                                            */
extern __typeof__(cz_setting_get_int) cz_setting_get_int __attribute__((weak));

static u32 service_fourcc(void)
{
    if (mm.fourcc_override)
        return mm.fourcc_override;
    long f = cz_setting_get_int ? cz_setting_get_int("mmal.fourcc", 0) : 0;
    return f > 0 ? (u32)f : CZ_MMAL_SERVICE_FOURCC;
}

/* Negotiation is diagnostic too: a firmware might implement the tunnel verbs
 * under a different protocol revision, so "mmal.version" / "mmal.min_version"
 * let us ask for another pair.  Unset keeps the pinned 15 / minimum 10.     */
static void requested_versions(short *ver, short *min)
{
    *ver = mm.want_ver;
    *min = mm.want_min;
    if (!*ver && cz_setting_get_int)
        *ver = (short)cz_setting_get_int("mmal.version", 0);
    if (!*min && cz_setting_get_int)
        *min = (short)cz_setting_get_int("mmal.min_version", 0);
}

/* Components live in a small static pool (no heap churn at runtime); the slot
 * index doubles as client_component so later events can find their owner. */
static cz_mmal_component_t pool[CZ_MMAL_MAX_COMPONENTS];

cz_mmal_component_t *cz_mmal_slot(unsigned idx)
{
    return idx < CZ_MMAL_MAX_COMPONENTS ? &pool[idx] : NULL;
}

static bool components_busy(void)
{
    for (unsigned i = 0; i < CZ_MMAL_MAX_COMPONENTS; i++)
        if (pool[i].in_use)
            return true;
    return false;
}

static bool mm_ready(void) { return mm.opened && cz_vchiq_connected(); }

/* Open the transport + the MMAL service if that has not happened yet.  The
 * fourcc and versions follow the reference exactly: lowercase 'mmal', 15/10. */
static int ensure_service(int timeout_ms)
{
    if (mm_ready())
        return 0;
    if (cz_platform() != CZ_PLATFORM_HW) {
        CZ_LOGD(MM_TAG, "no VideoCore on this platform");
        return -CZ_ENODEV;
    }
    int r = cz_vchiq_connect();
    if (r < 0)
        return r;
    unsigned h = 0;
    short pv = 0, wv = 0, wm = 0;
    requested_versions(&wv, &wm);
    r = cz_vchiq_open(service_fourcc(),
                      wv ? wv : CZ_MMAL_VER,
                      wm ? wm : CZ_MMAL_MIN_VER,
                      &h, &pv, timeout_ms);
    if (r < 0)
        return r;
    mm.handle = h;
    mm.peer_version = pv;
    mm.opened = true;
    if (mm.next_context == 0)
        mm.next_context = 1;
    CZ_LOGI(MM_TAG, "service open: handle %u peer version %d", h, (int)pv);
    return 0;
}

int cz_mmal_init(void)
{
    cz_mutex_lock(&mm.lock);
    int r = ensure_service(15000);
    if (r == 0)
        mm.init_refs++;
    mm.last_error = r;
    cz_mutex_unlock(&mm.lock);
    return r;
}

/* Close the service only while no init ref or component holds it, so a live
 * pipeline is never torn down behind another thread's back.               */
int cz_mmal_deinit(void)
{
    int r = 0;
    cz_mutex_lock(&mm.lock);
    if (mm.init_refs > 0)
        mm.init_refs--;
    if (mm.opened) {
        if (mm.init_refs > 0 || components_busy())
            r = -CZ_EBUSY;              /* somebody still uses the service   */
        else {
            int rc = cz_vchiq_close(mm.handle, 6000);
            mm.opened = false;
            mm.handle = 0;
            mm.last_event = 0;
            mm.pend_head = mm.pend_tail = 0;   /* nothing survives a close     */
            r = rc;
            CZ_LOGI(MM_TAG, "service closed (%d)", r);
        }
    }
    mm.last_error = r;
    cz_mutex_unlock(&mm.lock);
    return r;
}

int cz_mmal_session_acquire(void)
{
    cz_mutex_lock(&mm.session_lock);
    int r = cz_mmal_init();
    if (r < 0)
        cz_mutex_unlock(&mm.session_lock);
    return r;
}

int cz_mmal_session_release_checked(void)
{
    int rc = cz_mmal_deinit();
    cz_mutex_unlock(&mm.session_lock);
    return rc;
}

void cz_mmal_session_release(void)
{
    (void)cz_mmal_session_release_checked();
}

bool cz_mmal_is_open(void) { return mm_ready(); }

/* Pick the VCHIQ service name to open (0 = default lowercase 'mmal').
 * Useful when a firmware build registers a different MMAL service.        */
void cz_mmal_set_service_fourcc(u32 fourcc)
{
    mm.fourcc_override = fourcc;
}

/* Ask for a different protocol revision on OPEN (diagnostic).  0/0 goes back
 * to the pinned pair.  Call while the service is closed.                 */
void cz_mmal_set_requested_versions(short version, short minimum)
{
    mm.want_ver = version;
    mm.want_min = minimum;
}

/* ---- status mapping --------------------------------------------------------
 * The wire uses its own status enum; translate it once into our error space. */
int cz_mmal_status_to_err(u32 status)
{
    switch ((cz_mm_status_t)status) {
    case CZ_MM_STATUS_SUCCESS:   return 0;
    case CZ_MM_STATUS_ENOMEM:    return -CZ_ENOMEM;
    case CZ_MM_STATUS_ENOSPC:    return -CZ_ENOSPC;
    case CZ_MM_STATUS_EINVAL:    return -CZ_EINVAL;
    case CZ_MM_STATUS_ENOSYS:    return -CZ_ENOSYS;
    case CZ_MM_STATUS_ENOENT:    return -CZ_ENOENT;
    case CZ_MM_STATUS_ENOTREADY: return -CZ_EBUSY;
    case CZ_MM_STATUS_ECONFIG:   return -CZ_EBUSY;
    case CZ_MM_STATUS_EISCONN:   return -CZ_EEXIST;
    case CZ_MM_STATUS_ENOTCONN:  return -CZ_ENOTCONN;
    case CZ_MM_STATUS_EAGAIN:    return -CZ_EAGAIN;
    default:                     return -CZ_EIO;
    }
}

/* ---- synchronous request/reply ----------------------------------------------
 * payload_len must keep the whole message inside CZ_MMAL_MSG_MAX_SIZE.      */
static void hdr_fill(cz_mm_header_t *h, u32 type, u32 context)
{
    h->magic = CZ_MMAL_MAGIC;
    h->type = type;
    h->control_service = 0;      /* the service is implicit on our side      */
    h->context = context;
    h->status = 0;
    h->padding = 0;
}

static bool msg_is_ours(const cz_mm_msg_t *m, u32 type, u32 context)
{
    return m->h.magic == CZ_MMAL_MAGIC && m->h.type == type &&
           m->h.context == context;
}

/* A frame that is not the reply we wanted is either something a streaming
 * session is waiting for (buffer or event) or stale traffic.  Keep the
 * first, drop the second - a buffer must never vanish into a log line.  */
static void mm_pend_push(const cz_mm_msg_t *m, unsigned len)
{
    int next = (mm.pend_head + 1) % (int)CZ_ARRAY_SIZE(mm.pend);
    if (next == mm.pend_tail) {
        CZ_LOGW(MM_TAG, "pending-frame ring full (type %u dropped)", m->h.type);
        return;
    }
    memcpy(&mm.pend[mm.pend_head].m, m, sizeof(*m));
    mm.pend[mm.pend_head].len = len;
    VC_WMB();
    mm.pend[mm.pend_head].filled = 1;      /* publish after the content     */
    mm.pend_head = next;
}

static bool mm_pend_pop(cz_mm_msg_t *m)
{
    cz_mutex_lock(&mm.lock);
    if (mm.pend_tail == mm.pend_head) {
        cz_mutex_unlock(&mm.lock);
        return false;
    }
    VC_RMB();
    memcpy(m, &mm.pend[mm.pend_tail].m, sizeof(*m));
    mm.pend[mm.pend_tail].filled = 0;
    mm.pend_tail = (mm.pend_tail + 1) % (int)CZ_ARRAY_SIZE(mm.pend);
    cz_mutex_unlock(&mm.lock);
    return true;
}

/* Routing follows the reference callback: it dispatches on the message type
 * alone and only then inspects drvbuf.magic to tell a buffer from an event.
 * The header magic of a forwarded frame is not guaranteed, so never gate on
 * it here (mmal-vchiq.c service_callback does exactly this).             */
static bool mm_frame_is_stream(const cz_mm_msg_t *m)
{
    return m->h.type == CZ_MM_MSG_BUFFER_TO_HOST ||
           m->h.type == CZ_MM_MSG_EVENT_TO_HOST;
}

/* One message for a streaming session: pending first (never sleeps), then the
 * service.  >0 with *m filled, 0 when stale traffic was swallowed, <0 when
 * nothing came (-CZ_ETIMEDOUT) or the service vanished.                  */
static int mm_recv(cz_mm_msg_t *m, int timeout_ms)
{
    if (mm_pend_pop(m))
        return (int)sizeof(*m);
    int n = cz_vchiq_recv(mm.handle, m, sizeof(*m), NULL, timeout_ms);
    if (n < 0)
        return n;
    if (n >= (int)sizeof(cz_mm_header_t) && mm_frame_is_stream(m))
        return n;
    if (n > 0)
        CZ_LOGD(MM_TAG, "drained a stale frame type %u ctx %u (%d bytes)",
                m->h.type, m->h.context, n);
    return 0;
}

static int mmal_rpc(u32 type, const void *payload, unsigned plen,
                    cz_mm_msg_t *reply, unsigned reply_payload, int timeout_ms)
{
    if (plen > CZ_MMAL_MSG_MAX_PAYLOAD || reply_payload > CZ_MMAL_MSG_MAX_PAYLOAD)
        return -CZ_EINVAL;

    /* One request at a time: the static buffer is written under the lock. */
    static cz_mm_msg_t req;
    cz_mutex_lock(&mm.lock);
    int r = ensure_service(timeout_ms > 0 ? timeout_ms : MM_SYNC_MS);
    if (r < 0) {
        cz_mutex_unlock(&mm.lock);
        return r;
    }
    memset(&req, 0, sizeof req);
    if (payload && plen)
        memcpy(req.u.payload, payload, plen);
    u32 ctx = mm.next_context++;
    if (mm.next_context == 0)
        mm.next_context = 1;         /* never reuse the unsolicited marker     */
    hdr_fill(&req.h, type, ctx);

    r = cz_vchiq_send(mm.handle, &req, sizeof(req.h) + plen, MM_SYNC_MS);
    if (r < 0) {
        cz_mutex_unlock(&mm.lock);
        return r;
    }

    /* Match on (type, context); anything else is drained. */
    u64 deadline = cz_time_ms() + (timeout_ms > 0 ? (u64)timeout_ms : MM_SYNC_MS);
    for (;;) {
        u64 now = cz_time_ms();
        if (now >= deadline) {
            cz_mutex_unlock(&mm.lock);
            return -CZ_ETIMEDOUT;
        }
        long left = (long)(deadline - now);
        int n = cz_vchiq_recv(mm.handle, reply, sizeof(cz_mm_msg_t), NULL,
                              (int)left);
        if (n >= (int)(sizeof(cz_mm_header_t) + reply_payload)) {
            if (msg_is_ours(reply, type, ctx)) {
                cz_mutex_unlock(&mm.lock);
                return 0;
            }
            if (mm_frame_is_stream(reply)) {
                /* A waiting streaming session owns this one. */
                mm_pend_push(reply, (unsigned)n);
                CZ_LOGD(MM_TAG, "reply %d: kept type %u for a waiting session",
                        n, reply->h.type);
            } else {
                CZ_LOGW(MM_TAG, "reply %d: type %u ctx %u is not ours (want type %u ctx %u)",
                        n, reply->h.type, reply->h.context, type, ctx);
            }
        } else if (n > 0) {
            CZ_LOGW(MM_TAG, "short reply %d bytes for type %u", n, type);
        } else if (n == -CZ_EINVAL) {
            mm.opened = false;       /* service vanished under us            */
            cz_mutex_unlock(&mm.lock);
            return -CZ_ECONNRESET;
        } else {
            cz_mutex_unlock(&mm.lock);
            return n;                 /* -CZ_ETIMEDOUT / -CZ_EAGAIN          */
        }
    }
}

/* Small verbs whose request and reply are one u32 each. */
static int simple_op(u32 type, u32 component_handle)
{
    cz_mm_msg_t rep;
    int r = mmal_rpc(type, &component_handle, sizeof(component_handle),
                     &rep, sizeof(rep.u.simple_reply), MM_SYNC_MS);
    if (r < 0)
        return r;
    return cz_mmal_status_to_err(rep.u.simple_reply.status);
}

/* ---- version --------------------------------------------------------------- */
int cz_mmal_version(u32 *major, u32 *minor, u32 *minimum)
{
    cz_mm_msg_t rep;
    static const cz_mm_version_t zero = { 0, 0, 0, 0 };
    int r = mmal_rpc(CZ_MM_MSG_GET_VERSION, &zero, sizeof(zero), &rep,
                     sizeof(rep.u.version), MM_SYNC_MS);
    if (r < 0)
        return r;
    if (major)
        *major = rep.u.version.major;
    if (minor)
        *minor = rep.u.version.minor;
    if (minimum)
        *minimum = rep.u.version.minimum;
    return 0;
}

/* ---- components ------------------------------------------------------------
 * Creation follows the reference order: COMPONENT_CREATE, then PORT_INFO_GET
 * for the control port and every reported input / output / clock.          */
static void ports_init(cz_mmal_component_t *c)
{
    c->control.component = c;
    c->control.type = CZ_MMAL_PORT_CONTROL;
    c->control.index = 0;
    for (unsigned i = 0; i < CZ_MMAL_MAX_PORTS; i++) {
        c->input[i].component = c;
        c->input[i].type = CZ_MMAL_PORT_INPUT;
        c->input[i].index = i;
        c->output[i].component = c;
        c->output[i].type = CZ_MMAL_PORT_OUTPUT;
        c->output[i].index = i;
        c->clock[i].component = c;
        c->clock[i].type = CZ_MMAL_PORT_CLOCK;
        c->clock[i].index = i;
    }
}

static int query_ports(cz_mmal_component_t *c)
{
    int r = cz_mmal_port_info_get(&c->control);
    if (r < 0)
        return r;
    const u32 counts[3] = { c->inputs, c->outputs, c->clocks };
    cz_mmal_port_t *sets[3] = { c->input, c->output, c->clock };
    for (unsigned t = 0; t < 3; t++) {
        unsigned n = counts[t] > CZ_MMAL_MAX_PORTS ? CZ_MMAL_MAX_PORTS : counts[t];
        for (unsigned i = 0; i < n; i++) {
            r = cz_mmal_port_info_get(sets[t] + i);
            if (r < 0)
                return r;
        }
    }
    return 0;
}

int cz_mmal_component_create(const char *name, cz_mmal_component_t **out)
{
    if (!name || !out || strlen(name) >= sizeof(pool[0].name))
        return -CZ_EINVAL;
    cz_mutex_lock(&mm.lock);
    int slot = -1;
    for (unsigned i = 0; i < CZ_MMAL_MAX_COMPONENTS; i++) {
        if (!pool[i].in_use) {
            pool[i].in_use = true;      /* claimed before the RPC on purpose */
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        cz_mutex_unlock(&mm.lock);
        return -CZ_ENOSPC;
    }
    cz_mmal_component_t *c = &pool[slot];
    memset(c, 0, sizeof *c);
    c->in_use = true;
    strncpy(c->name, name, sizeof c->name - 1);
    c->name[sizeof c->name - 1] = '\0';
    ports_init(c);

    cz_mm_comp_create_t req;
    memset(&req, 0, sizeof req);
    req.client_component = (u32)slot;
    memcpy(req.name, name, strlen(name) + 1);   /* padded: rest stays zero    */
    req.pid = 0;

    cz_mm_msg_t rep;
    int r = mmal_rpc(CZ_MM_MSG_COMPONENT_CREATE, &req, sizeof req, &rep,
                     sizeof(rep.u.component_create_reply), MM_SYNC_MS);
    if (r == 0) {
        r = cz_mmal_status_to_err(rep.u.component_create_reply.status);
        if (r < 0)
            CZ_LOGW(MM_TAG, "%s: reply status %u (map %d), handle 0x%x counts %u/%u/%u",
                    name, rep.u.component_create_reply.status, r,
                    (unsigned)rep.u.component_create_reply.component_handle,
                    rep.u.component_create_reply.input_num,
                    rep.u.component_create_reply.output_num,
                    rep.u.component_create_reply.clock_num);
    }
    if (r == 0) {
        c->handle = rep.u.component_create_reply.component_handle;
        c->inputs = rep.u.component_create_reply.input_num;
        c->outputs = rep.u.component_create_reply.output_num;
        c->clocks = rep.u.component_create_reply.clock_num;
        r = query_ports(c);
    }
    if (r < 0) {
        if (c->handle)
            simple_op(CZ_MM_MSG_COMPONENT_DESTROY, c->handle);
        memset(c, 0, sizeof *c);
        cz_mutex_unlock(&mm.lock);
        return r;
    }
    CZ_LOGI(MM_TAG, "%s: handle 0x%x in %u out %u clock %u", c->name,
             (unsigned)c->handle, c->inputs, c->outputs, c->clocks);
    *out = c;
    cz_mutex_unlock(&mm.lock);
    return 0;
}

int cz_mmal_component_destroy(cz_mmal_component_t *comp)
{
    if (!comp || !comp->in_use)
        return -CZ_EINVAL;
    cz_mutex_lock(&mm.lock);
    int r = simple_op(CZ_MM_MSG_COMPONENT_DESTROY, comp->handle);
    memset(comp, 0, sizeof *comp);          /* the slot is free again         */
    cz_mutex_unlock(&mm.lock);
    return r;
}

int cz_mmal_component_enable(cz_mmal_component_t *comp)
{
    if (!comp || !comp->in_use)
        return -CZ_EINVAL;
    int r = simple_op(CZ_MM_MSG_COMPONENT_ENABLE, comp->handle);
    if (r == 0)
        comp->enabled = true;
    return r;
}

int cz_mmal_component_disable(cz_mmal_component_t *comp)
{
    if (!comp || !comp->in_use)
        return -CZ_EINVAL;
    int r = simple_op(CZ_MM_MSG_COMPONENT_DISABLE, comp->handle);
    comp->enabled = false;                  /* clear even on failure          */
    return r;
}

cz_mmal_port_t *cz_mmal_port(cz_mmal_component_t *comp, cz_mmal_port_type_t type,
                             unsigned index)
{
    if (!comp || !comp->in_use || index >= CZ_MMAL_MAX_PORTS)
        return NULL;
    switch (type) {
    case CZ_MMAL_PORT_CONTROL:
        return index == 0 ? &comp->control : NULL;
    case CZ_MMAL_PORT_INPUT:
        return index < comp->inputs ? &comp->input[index] : NULL;
    case CZ_MMAL_PORT_OUTPUT:
        return index < comp->outputs ? &comp->output[index] : NULL;
    case CZ_MMAL_PORT_CLOCK:
        return index < comp->clocks ? &comp->clock[index] : NULL;
    default:
        return NULL;
    }
}

/* ---- port information ------------------------------------------------------ */
static void wire_from_cache(const cz_mmal_port_t *p, cz_mm_port_t *w)
{
    memset(w, 0, sizeof *w);
    w->type = p->type;
    w->index = (u16)p->index;
    w->is_enabled = p->enabled ? 1u : 0u;
    w->index_all = 0;              /* informational only, upstream leaves 0  */
    w->is_enabled = p->enabled ? 1u : 0u;
    w->buffer_num_min = p->buffer_num_min;
    w->buffer_size_min = p->buffer_size_min;
    w->buffer_alignment_min = p->buffer_alignment_min;
    w->buffer_num_recommended = p->buffer_num_recommended;
    w->buffer_size_recommended = p->buffer_size_recommended;
    w->buffer_num = p->buffer_num;
    w->buffer_size = p->buffer_size;
    /* Upstream passes its own pointer here; the VPU treats it as opaque.     */
    w->userdata = (u32)(uintptr_t)p;
}

static void cache_wire_format(cz_mmal_port_t *p, const cz_mm_es_format_t *f,
                              const cz_mm_es_union_t *es, const u8 *xtra, u32 xlen)
{
    p->fmt_type = f->type;
    p->encoding = f->encoding;
    p->encoding_variant = f->encoding_variant;
    p->bitrate = f->bitrate;
    p->flags = f->flags;
    memcpy(&p->es, es, sizeof p->es);
    p->extradata_size = xlen > CZ_MMAL_EXTRADATA_MAX ? CZ_MMAL_EXTRADATA_MAX : xlen;
    if (p->extradata_size)
        memcpy(p->extradata, xtra, p->extradata_size);
}

int cz_mmal_port_info_get(cz_mmal_port_t *port)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    cz_mm_port_info_get_t req = {
        .component_handle = port->component->handle,
        .port_type = port->type,
        .index = port->index,
    };
    cz_mm_msg_t rep;
    int r = mmal_rpc(CZ_MM_MSG_PORT_INFO_GET, &req, sizeof req, &rep,
                     sizeof(rep.u.port_info_reply), MM_SYNC_MS);
    if (r < 0)
        return r;
    r = cz_mmal_status_to_err(rep.u.port_info_reply.status);
    if (r < 0)
        return r;

    const cz_mm_port_info_reply_t *pi = &rep.u.port_info_reply;
    port->handle = pi->port_handle;
    port->enabled = pi->port.is_enabled != 0;
    port->buffer_num_min = pi->port.buffer_num_min;
    port->buffer_size_min = pi->port.buffer_size_min;
    port->buffer_alignment_min = pi->port.buffer_alignment_min;
    port->buffer_num_recommended = pi->port.buffer_num_recommended;
    port->buffer_size_recommended = pi->port.buffer_size_recommended;
    port->buffer_num = pi->port.buffer_num;
    port->buffer_size = pi->port.buffer_size;
    cache_wire_format(port, &pi->format, &pi->es, pi->extradata, pi->format.extradata_size);
    CZ_LOGD(MM_TAG, "port info c%u p%u: handle 0x%x bufs %u x %u",
            port->component->handle, port->index, (unsigned)port->handle,
            port->buffer_num, port->buffer_size);
    return 0;
}

/* Push the cached values exactly like upstream does: only buffer_num/_size,
 * the es format and extradata are writable on a port.                       */
int cz_mmal_port_info_set(cz_mmal_port_t *port)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    static cz_mm_msg_t req;
    memset(&req, 0, sizeof req);
    req.u.port_info_set.component_handle = port->component->handle;
    req.u.port_info_set.port_type = port->type;
    req.u.port_info_set.port_index = port->index;
    wire_from_cache(port, &req.u.port_info_set.port);
    cz_mm_es_format_t *f = &req.u.port_info_set.format;
    f->type = port->fmt_type;
    f->encoding = port->encoding;
    f->encoding_variant = port->encoding_variant;
    f->bitrate = port->bitrate;
    f->flags = port->flags;
    f->es = 0;                 /* the union travels in its own message field */
    f->extradata_size = port->extradata_size;
    memcpy(&req.u.port_info_set.es, &port->es, sizeof port->es);
    if (port->extradata_size)
        memcpy(req.u.port_info_set.extradata, port->extradata, port->extradata_size);

    cz_mm_msg_t rep;
    int r = mmal_rpc(CZ_MM_MSG_PORT_INFO_SET, &req.u.port_info_set,
                     sizeof(req.u.port_info_set), &rep,
                     sizeof(rep.u.port_info_reply), MM_SYNC_MS);
    if (r < 0)
        return r;
    return cz_mmal_status_to_err(rep.u.port_info_reply.status);
}

int cz_mmal_port_refresh(cz_mmal_port_t *port) { return cz_mmal_port_info_get(port); }

/* ---- actions --------------------------------------------------------------- */
static int action_with_port(cz_mmal_port_t *p, cz_mm_action_t action)
{
    cz_mm_action_port_t req;
    memset(&req, 0, sizeof req);
    req.component_handle = p->component->handle;
    req.port_handle = p->handle;
    req.action = (u32)action;
    wire_from_cache(p, &req.port);

    cz_mm_msg_t rep;
    int r = mmal_rpc(CZ_MM_MSG_PORT_ACTION, &req, sizeof req, &rep,
                     sizeof(rep.u.simple_reply), MM_SYNC_MS);
    if (r < 0)
        return r;
    return cz_mmal_status_to_err(rep.u.port_action_reply.status);
}

static int action_with_handles(cz_mmal_port_t *p, cz_mm_action_t action,
                               u32 peer_component, u32 peer_port)
{
    cz_mm_action_handle_t req;
    memset(&req, 0, sizeof req);
    req.component_handle = p->component->handle;
    req.port_handle = p->handle;
    req.action = (u32)action;
    req.connect_component_handle = peer_component;
    req.connect_port_handle = peer_port;

    cz_mm_msg_t rep;
    int r = mmal_rpc(CZ_MM_MSG_PORT_ACTION, &req, sizeof req, &rep,
                     sizeof(rep.u.simple_reply), MM_SYNC_MS);
    if (r < 0)
        return r;
    return cz_mmal_status_to_err(rep.u.port_action_reply.status);
}

int cz_mmal_port_enable(cz_mmal_port_t *port)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    if (port->enabled)
        return 0;
    cz_mutex_lock(&mm.lock);
    int r = action_with_port(port, CZ_MM_ACTION_ENABLE);
    if (r == 0) {
        port->enabled = true;            /* set only after the VPU agreed     */
        r = cz_mmal_port_info_get(port);
    }
    cz_mutex_unlock(&mm.lock);
    return r;
}

int cz_mmal_port_disable(cz_mmal_port_t *port)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    if (!port->enabled)
        return 0;
    cz_mutex_lock(&mm.lock);
    port->enabled = false;               /* cleared before the action         */
    int r = action_with_port(port, CZ_MM_ACTION_DISABLE);
    if (r == 0)
        r = cz_mmal_port_info_get(port);
    cz_mutex_unlock(&mm.lock);
    return r;
}

/* Have the VPU adopt the requirements currently held in the cache.  This is
 * the SET_REQUIREMENTS action on the wire; it changes nothing client-side.  */
int cz_mmal_port_set_requirements(cz_mmal_port_t *port)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    cz_mutex_lock(&mm.lock);
    int r = action_with_port(port, CZ_MM_ACTION_SET_REQUIREMENTS);
    cz_mutex_unlock(&mm.lock);
    return r;
}

/* ---- bring-up diagnostics --------------------------------------------------
 * Firmware builds answer different subsets of PORT_ACTION, so these expose
 * every action number in both wire shapes.  They never touch client state,
 * which is why they are safe to run against a live component.             */
int cz_mmal_port_action_with_port(cz_mmal_port_t *port, cz_mm_action_t action)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    cz_mutex_lock(&mm.lock);
    int r = action_with_port(port, action);
    cz_mutex_unlock(&mm.lock);
    return r;
}

int cz_mmal_ports_action_with_handles(cz_mmal_port_t *out_port, cz_mm_action_t action,
                                      cz_mmal_component_t *peer_comp, unsigned peer_port_type,
                                      unsigned peer_port_index)
{
    if (!out_port || !out_port->component || !out_port->component->in_use ||
        !peer_comp || !peer_comp->in_use || peer_port_type > CZ_MMAL_PORT_CLOCK)
        return -CZ_EINVAL;
    cz_mmal_port_t *dst = cz_mmal_port(peer_comp, (cz_mmal_port_type_t)peer_port_type,
                                       peer_port_index);
    if (!dst)
        return -CZ_EINVAL;
    cz_mutex_lock(&mm.lock);
    int r = action_with_handles(out_port, action, peer_comp->handle, dst->handle);
    cz_mutex_unlock(&mm.lock);
    return r;
}

/* Copy the geometry a tunnel needs: encoding plus the video shape, as the
 * reference driver does before connecting an output to an input.           */
static void tunnel_copy_format(cz_mmal_port_t *dst, const cz_mmal_port_t *src)
{
    dst->encoding = src->encoding;
    dst->es.video.width = src->es.video.width;
    dst->es.video.height = src->es.video.height;
    dst->es.video.crop = src->es.video.crop;
    dst->es.video.frame_rate = src->es.video.frame_rate;
}

/* Drop an existing tunnel from out_port (disable first, then DISCONNECT with
 * the old partner's handles).                                             */
static int tunnel_teardown(cz_mmal_port_t *out)
{
    if (!out->peer_component)
        return 0;
    if (out->enabled) {
        int r = action_with_port(out, CZ_MM_ACTION_DISABLE);
        if (r < 0)
            return r;
        out->enabled = false;
    }
    u32 peer_comp = out->peer_component, peer_port = out->peer_port;
    int r = action_with_handles(out, CZ_MM_ACTION_DISCONNECT, peer_comp, peer_port);
    out->peer_component = out->peer_port = 0;
    if (r == 0 && peer_comp && peer_port) {
        /* Find the partner port so its cache matches reality. */
        for (unsigned i = 0; i < CZ_MMAL_MAX_COMPONENTS; i++) {
            cz_mmal_component_t *c = &pool[i];
            if (!c->in_use || c->handle != peer_comp)
                continue;
            for (unsigned t = 0; t < 4; t++) {
                cz_mmal_port_t *set = t == 0 ? c->input : t == 1 ? c->output : c->clock;
                unsigned n = t == 0 ? c->inputs : t == 1 ? c->outputs : c->clocks;
                for (unsigned k = 0; k < n; k++) {
                    if (set[k].handle == peer_port)
                        set[k].enabled = false;
                    set[k].peer_component = 0;
                    set[k].peer_port = 0;   /* forget the tunnel both ways    */
                }
                break;               /* one type list per handle is enough  */
            }
            break;
        }
    }
    return r;
}

int cz_mmal_port_connect(cz_mmal_port_t *out_port, cz_mmal_port_t *in_port)
{
    if (!out_port || !in_port || !out_port->component || !in_port->component)
        return -CZ_EINVAL;
    if (out_port->type != CZ_MMAL_PORT_OUTPUT || in_port->type != CZ_MMAL_PORT_INPUT)
        return -CZ_EINVAL;
    cz_mutex_lock(&mm.lock);
    int r = tunnel_teardown(out_port);
    if (r < 0) {
        cz_mutex_unlock(&mm.lock);
        return r;
    }
    tunnel_copy_format(in_port, out_port);
    r = cz_mmal_port_info_set(in_port);
    if (r == 0)
        r = cz_mmal_port_info_get(in_port);
    if (r == 0)
        r = action_with_handles(out_port, CZ_MM_ACTION_CONNECT,
                                in_port->component->handle, in_port->handle);
    if (r == 0) {
        out_port->peer_component = in_port->component->handle;
        out_port->peer_port = in_port->handle;
        in_port->peer_component = out_port->component->handle;
        in_port->peer_port = out_port->handle;
        CZ_LOGI(MM_TAG, "tunnel: %s out%u -> %s in%u", out_port->component->name,
                out_port->index, in_port->component->name, in_port->index);
    }
    cz_mutex_unlock(&mm.lock);
    return r;
}

int cz_mmal_port_disconnect(cz_mmal_port_t *out_port)
{
    if (!out_port || !out_port->component)
        return -CZ_EINVAL;
    cz_mutex_lock(&mm.lock);
    int r = tunnel_teardown(out_port);
    if (r == 0)
        r = cz_mmal_port_info_get(out_port);
    cz_mutex_unlock(&mm.lock);
    return r;
}

/* ---- parameters ------------------------------------------------------------ */
int cz_mmal_port_parameter_set(cz_mmal_port_t *port, u32 id, const void *value, u32 size)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    if (size > CZ_MMAL_PARAM_SPACE_U32 * sizeof(u32))
        return -CZ_EINVAL;
    static cz_mm_msg_t req;
    memset(&req, 0, sizeof req);
    req.u.parameter_set.component_handle = port->component->handle;
    req.u.parameter_set.port_handle = port->handle;
    req.u.parameter_set.id = id;
    /* The wire size counts the two u32 of id+size as well. */
    req.u.parameter_set.size = 2 * (u32)sizeof(u32) + size;
    if (value && size)
        memcpy(req.u.parameter_set.value, value, size);

    cz_mm_msg_t rep;
    int r = mmal_rpc(CZ_MM_MSG_PORT_PARAMETER_SET, &req.u.parameter_set,
                     sizeof(u32) * 4 + size, &rep,
                     sizeof(rep.u.simple_reply), MM_SYNC_MS);
    if (r < 0)
        return r;
    return cz_mmal_status_to_err(rep.u.parameter_set_reply.status);
}

int cz_mmal_port_parameter_get(cz_mmal_port_t *port, u32 id, void *value, u32 *size)
{
    if (!port || !port->component || !port->component->in_use || !size)
        return -CZ_EINVAL;
    cz_mm_param_get_t req = {
        .component_handle = port->component->handle,
        .port_handle = port->handle,
        .id = id,
        .size = 2 * (u32)sizeof(u32) + *size,
    };
    cz_mm_msg_t rep;
    int r = mmal_rpc(CZ_MM_MSG_PORT_PARAMETER_GET, &req, sizeof req, &rep,
                     offsetof(cz_mm_param_get_reply_t, value), MM_SYNC_MS);
    if (r < 0)
        return r;
    r = cz_mmal_status_to_err(rep.u.parameter_get_reply.status);
    if (r < 0)
        return r;
    u32 got = rep.u.parameter_get_reply.size;
    if (got >= 2 * (u32)sizeof(u32))
        got -= 2 * (u32)sizeof(u32);
    u32 copy = got > *size ? *size : got;
    if (value && copy)
        memcpy(value, rep.u.parameter_get_reply.value, copy);
    *size = got;
    return 0;
}

int cz_mmal_port_zero_copy(cz_mmal_port_t *port, bool on)
{
    if (!port || port->enabled)
        return -CZ_EINVAL;
    u32 v = on;
    int r = cz_mmal_port_parameter_set(port, CZ_MMAL_PARAM_ZERO_COPY, &v, sizeof v);
    if (r == 0)
        port->zero_copy = on;
    return r;
}

/* ---- buffer conversions prepared for M3 -------------------------------------- */
void cz_mmal_buffer_fill_wire(const cz_mmal_buffer_t *b, cz_mm_buffer_header_t *out)
{
    memset(out, 0, sizeof *out);
    out->cmd = 0;                 /* plain data */
    out->data = b->data_bus;      /* VPU pointers are 32-bit bus addresses   */
    out->alloc_size = b->alloc_size;
    out->length = b->length;
    out->offset = b->offset;
    out->flags = b->flags;
    out->pts = b->pts;
    out->dts = b->dts;
    out->user_data = b->user_data;
}

void cz_mmal_buffer_parse_wire(const cz_mm_buffer_header_t *in, cz_mmal_buffer_t *out)
{
    memset(out, 0, sizeof *out);
    out->data_bus = in->data;
    out->alloc_size = in->alloc_size;
    out->length = in->length;
    out->offset = in->offset;
    out->flags = in->flags;
    out->pts = in->pts;
    out->dts = in->dts;
    out->user_data = in->user_data;
}

/* Post one small buffer whose payload travels inside the control message.
 * This follows upstream's short-data path (opaque / clock ports) and needs no
 * bulk registration.  The message is fire-and-forget: the VPU returns buffers
 * later, and the next RPC drains them.                                   */
int cz_mmal_port_post_short(cz_mmal_port_t *port, const void *data, unsigned len)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    if (len > CZ_MMAL_SHORT_DATA)
        return -CZ_EINVAL;              /* longer payloads need bulk transfers */
    cz_mutex_lock(&mm.lock);
    int r = ensure_service(MM_SYNC_MS);
    if (r < 0) {
        cz_mutex_unlock(&mm.lock);
        return r;
    }
    static cz_mm_msg_t req;
    memset(&req, 0, sizeof req);
    cz_mm_buffer_msg_t *b = &req.u.buffer_from_host;
    b->drvbuf.magic = CZ_MMAL_MAGIC;
    b->drvbuf.component_handle = port->component->handle;
    b->drvbuf.port_handle = port->handle;
    b->drvbuf.client_context = mm.next_context++;   /* a token, never 0        */
    if (mm.next_context == 0)
        mm.next_context = 1;
    b->buffer_header.alloc_size = port->buffer_size ? port->buffer_size : len;
    b->buffer_header.length = len;
    b->buffer_header.offset = 0;
    b->payload_in_message = len;         /* the payload rides inside the frame */
    if (len && data)
        memcpy(b->short_data, data, len);
    hdr_fill(&req.h, CZ_MM_MSG_BUFFER_FROM_HOST, b->drvbuf.client_context);

    r = cz_vchiq_send(mm.handle, &req, sizeof(req.h) + sizeof *b, MM_SYNC_MS);
    cz_mutex_unlock(&mm.lock);
    if (r < 0)
        return r;
    CZ_LOGD(MM_TAG, "posted short buffer c%u p%u len %u", port->component->handle,
            port->index, len);
    return 0;
}

/* ---- buffer streaming (M3: real H.264 through 'video_decode') -------------
 * One session drives its ports at a time: the exchange is ordered by our own
 * VCHIQ stream, so a frame that belongs to another port is logged rather than
 * guessed at.  Buffers carry no wire id, which is why the echoed drvbuf is
 * what ties a BUFFER_TO_HOST back to the queue we posted (the reference
 * driver looks up its message context the same way).                     */
#define MM_BULK_MS       8000   /* a bulk copy of a frame is bounded, not forever */

static u32 mm_new_context(void)
{
    u32 c = mm.next_context++;
    if (mm.next_context == 0)
        mm.next_context = 1;      /* 0 marks an unsolicited message           */
    return c;
}

/* Push the geometry an event published into the port cache, exactly where
 * cz_mmal_port_info_set() would read it next.                            */
static void mm_fmt_apply(cz_mmal_port_t *port, const cz_mm_fmt_changed_t *fc)
{
    port->buffer_size_min = fc->buffer_size_min;
    port->buffer_num_min = fc->buffer_num_min;
    port->buffer_size_recommended = fc->buffer_size_recommended;
    port->buffer_num_recommended = fc->buffer_num_recommended;
    cache_wire_format(port, &fc->format, &fc->es, fc->extradata,
                      fc->format.extradata_size);
}

/* One buffer toward the VPU: the control frame carries the header, the payload
 * travels by bulk TX (or inline in short_data for OPAQUE / clock ports, like
 * upstream).  An OUTPUT port queues itself for receipt with length 0.     */
int cz_mmal_buf_send(cz_mmal_port_t *port, const cz_mmal_buffer_t *b,
                     const void *dma, int timeout_ms)
{
    if (!port || !b || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    bool out_port = port->type == CZ_MMAL_PORT_OUTPUT;
    u32 len = out_port ? 0u : b->length;
    if (len && !dma && !port->zero_copy)
        return -CZ_EINVAL;                /* the data has to travel too       */
    if (len > b->alloc_size)
        return -CZ_EINVAL;
    int to = timeout_ms > 0 ? timeout_ms : MM_SYNC_MS;

    cz_mutex_lock(&mm.lock);
    int r = ensure_service(to);
    if (r < 0) {
        cz_mutex_unlock(&mm.lock);
        return r;
    }
    static cz_mm_msg_t req;
    memset(&req, 0, sizeof req);
    cz_mm_buffer_msg_t *m = &req.u.buffer_from_host;
    u32 ctx = mm_new_context();
    m->drvbuf.magic = CZ_MMAL_MAGIC;
    m->drvbuf.component_handle = port->component->handle;
    m->drvbuf.port_handle = port->handle;
    m->drvbuf.client_context = ctx;
    cz_mmal_buffer_fill_wire(b, &m->buffer_header);
    if (out_port) {                 /* queued for receipt: nothing in it yet */
        m->buffer_header.length = 0;
        m->buffer_header.offset = 0;
        m->buffer_header.flags = 0;
        m->buffer_header.pts = CZ_MMAL_TIME_UNKNOWN;
        m->buffer_header.dts = CZ_MMAL_TIME_UNKNOWN;
    }
    bool short_path = !out_port && !port->zero_copy && len <= CZ_MMAL_SHORT_DATA &&
                      (port->type == CZ_MMAL_PORT_CLOCK ||
                       port->encoding == CZ_MMAL_ENC_OPAQUE);
    m->is_zero_copy = port->zero_copy;
    m->has_reference = 0;
    m->payload_in_message = short_path ? len : 0u;
    if (short_path && len)
        memcpy(m->short_data, dma, len);
    hdr_fill(&req.h, CZ_MM_MSG_BUFFER_FROM_HOST, ctx);

    r = cz_vchiq_send(mm.handle, &req, sizeof(req.h) + sizeof(*m), to);
    cz_mutex_unlock(&mm.lock);
    if (r < 0)
        return r;

    /* A zero-length buffer is a flag-only message: upstream orders it behind
     * real data through VCHIQ FIFO anyway, so no dummy transfer travels.  */
    u32 xfer = len ? ((len + 3u) & ~3u) : 0u;
    if (!short_path && !port->zero_copy && xfer) {
        int n = cz_vchiq_bulk_write(mm.handle, dma, xfer,
                                   timeout_ms > 0 ? timeout_ms : MM_BULK_MS);
        if (n < (int)len) {
            CZ_LOGW(MM_TAG, "input bulk moved %d of %u bytes (c%u p%u)",
                    n, len, port->component->handle, port->handle);
            return n < 0 ? n : -CZ_EIO;
        }
    }
    CZ_LOGD(MM_TAG, "buffer out c%u p%u len %u%s", port->component->handle,
            port->handle, len, short_path ? " (in message)" : "");
    return 0;
}

/* A buffer the VPU filled: copy the header back, then take the payload.  A
 * short payload is already inside the frame; anything else needs a bulk RX
 * whose length is rounded so the firmware never stages partial cache lines in
 * its fragment pool, which we do not read.                               */
static int mm_take_buffer(cz_mmal_port_t *port, const cz_mm_msg_t *m,
                          cz_mmal_buffer_t *hdr, void *dst, unsigned dst_alloc)
{
    const cz_mm_buffer_msg_t *b = &m->u.buffer_from_host;
    if (b->drvbuf.magic != CZ_MMAL_MAGIC) {
        CZ_LOGW(MM_TAG, "BUFFER_TO_HOST without the driver magic");
        return -CZ_EPROTO;
    }
    if (b->drvbuf.port_handle != port->handle) {
        if (b->drvbuf.component_handle == port->component->handle) {
            if (hdr)
                cz_mmal_buffer_parse_wire(&b->buffer_header, hdr);
            return CZ_MM_IN_OTHER_PORT;
        }
        CZ_LOGW(MM_TAG, "buffer for port 0x%x arrived on port 0x%x - dropped",
                b->drvbuf.port_handle, port->handle);
        return 0;                       /* keep waiting for ours             */
    }
    int r = cz_mmal_status_to_err(m->h.status);
    if (r < 0) {
        CZ_LOGW(MM_TAG, "buffer to host on port 0x%x failed: mmal status %u",
                b->drvbuf.port_handle, m->h.status);
        return r;
    }
    cz_mmal_buffer_parse_wire(&b->buffer_header, hdr);
    /* The VPU describes a decoded picture with plane offsets and pitches, so
     * hand them to the caller instead of letting it guess a packed layout. */
    hdr->ts_valid = b->buffer_header_type_specific.video.planes ? 1u : 0u;
    hdr->ts_planes = b->buffer_header_type_specific.video.planes;
    for (int i = 0; i < 4; i++) {
        hdr->ts_offset[i] = b->buffer_header_type_specific.video.offset[i];
        hdr->ts_pitch[i]  = b->buffer_header_type_specific.video.pitch[i];
    }
    u32 len = hdr->length;
    if (port->zero_copy) {              /* the VPU wrote to the lent memory   */
        if (len && (!b->is_zero_copy || b->payload_in_message)) {
            CZ_LOGW(MM_TAG, "port 0x%x copies although it should not", port->handle);
            return -CZ_EPROTO;
        }
        return CZ_MM_IN_FRAME;
    }
    if (b->payload_in_message) {
        u32 n = b->payload_in_message > CZ_MMAL_SHORT_DATA ? CZ_MMAL_SHORT_DATA
                                                           : b->payload_in_message;
        if (n > dst_alloc)
            n = dst_alloc;
        if (dst && n)
            memcpy(dst, b->short_data, n);
        hdr->length = n;
        return CZ_MM_IN_FRAME;
    }
    if (len == 0) {
        /* An empty EOS buffer still needs a dummy receive so the FIFO keeps
         * its order - upstream does exactly this.                         */
        if (hdr->flags & CZ_MMAL_BH_FLAG_EOS)
            (void)cz_vchiq_bulk_read(mm.handle, NULL, 8, MM_BULK_MS);
        return CZ_MM_IN_FRAME;
    }
    if (!dst || !dst_alloc) {
        CZ_LOGW(MM_TAG, "frame of %u bytes with nowhere to put it", len);
        return -CZ_EINVAL;
    }
    int got = cz_vchiq_bulk_read(mm.handle, dst,
                                 cz_vchiq_bulk_rx_aligned(len, dst_alloc),
                                 MM_BULK_MS);
    /* Unlike an idle port, a missing BULK_RX_DONE leaves the peer able
     * to write dst. The caller must hold it until service teardown. */
    if (got == -CZ_ETIMEDOUT)
        return -CZ_ESHUTDOWN;
    if (got < (int)len) {
        CZ_LOGW(MM_TAG, "output bulk moved %d of %u bytes", got, len);
        return got < 0 ? got : -CZ_EIO;
    }
    return CZ_MM_IN_FRAME;
}

/* An event: a format change updates the port cache (the geometry the decoder
 * really produced); anything else is reported through cz_mmal_last_event().
 * Events larger than the inline space are refused - the reference driver does
 * not support a bulk event payload either.                              */
static int mm_take_event(const cz_mm_msg_t *m, cz_mmal_port_t *port,
                         cz_mm_fmt_changed_t *fmt)
{
    const cz_mm_event_msg_t *e = &m->u.event_to_host;
    int r = cz_mmal_status_to_err(m->h.status);
    if (r < 0)
        return r;
    if (e->length > CZ_MMAL_EVENT_SPACE) {
        CZ_LOGW(MM_TAG, "event 0x%x payload %u exceeds the inline space", e->cmd, e->length);
        return -CZ_EPROTO;
    }
    if (e->cmd == CZ_MMAL_EVENT_FORMAT_CHANGED) {
        /* A worker may send less than the whole structure (upstream copies
         * exactly what arrived), so fill a zeroed picture from what is there.
         * Extradata only counts when its bytes really came.               */
        if (e->length < 20u) {
            CZ_LOGW(MM_TAG, "format-changed payload too short (%u)", e->length);
            return -CZ_EPROTO;
        }
        cz_mm_fmt_changed_t fc;
        memset(&fc, 0, sizeof fc);
        u32 n = e->length > sizeof fc ? sizeof fc : e->length;
        memcpy(&fc, e->data, n);
        u32 room = n > offsetof(cz_mm_fmt_changed_t, extradata)
                       ? n - offsetof(cz_mm_fmt_changed_t, extradata) : 0u;
        if (fc.format.extradata_size > room)
            fc.format.extradata_size = (u8)room;
        mm_fmt_apply(port, &fc);
        if (fmt)
            *fmt = fc;
        mm.last_event = 0;
        CZ_LOGI(MM_TAG, "format changed on port %u: %dx%d bufs %u x %u",
                port->index, (int)fc.es.video.width, (int)fc.es.video.height,
                fc.buffer_num_recommended, fc.buffer_size_recommended);
        return CZ_MM_IN_FORMAT_CHANGED;
    }
    if (e->cmd == CZ_MMAL_EVENT_EOS)
        return CZ_MM_IN_EOS;
    mm.last_event = e->cmd;
    CZ_LOGD(MM_TAG, "event 0x%x on port %u", e->cmd, port->index);
    return CZ_MM_IN_EVENT;
}

/* Wait for one frame or event on a port.  Frames land in *hdr with their
 * payload in dst_dma; a format change fills *fmt and the port cache.     */
int cz_mmal_port_wait(cz_mmal_port_t *port, cz_mmal_buffer_t *hdr,
                      void *dst_dma, unsigned dst_alloc,
                      cz_mm_fmt_changed_t *fmt, int timeout_ms)
{
    if (!port || !port->component || !port->component->in_use)
        return -CZ_EINVAL;
    int to = timeout_ms < 0 ? MM_SYNC_MS : timeout_ms;
    cz_mutex_lock(&mm.lock);
    int r = ensure_service(to > 0 ? to : MM_SYNC_MS);
    if (r < 0) {
        cz_mutex_unlock(&mm.lock);
        return r;
    }
    cz_mutex_unlock(&mm.lock);

    u64 deadline = cz_time_ms() + (u64)to;
    for (;;) {
        long left = to == 0 ? 0 : (long)(deadline - cz_time_ms());
        if (to > 0 && left <= 0)
            return -CZ_ETIMEDOUT;
        cz_mm_msg_t m;
        int n = mm_recv(&m, (int)left);
        if (n < 0)
            return n == -CZ_EAGAIN ? -CZ_ETIMEDOUT : n;
        if (n == 0) {
            if (to == 0)
                return -CZ_ETIMEDOUT;
            continue;                    /* stale traffic drained            */
        }
        if (m.h.type == CZ_MM_MSG_BUFFER_TO_HOST)
            return mm_take_buffer(port, &m, hdr, dst_dma, dst_alloc);
        if (m.h.type == CZ_MM_MSG_EVENT_TO_HOST)
            return mm_take_event(&m, port, fmt);
        CZ_LOGD(MM_TAG, "wait: ignoring message type %u", m.h.type);
    }
}

/* Throw away anything buffered so a later session starts clean. */
void cz_mmal_drain(void)
{
    cz_mutex_lock(&mm.lock);
    cz_mm_msg_t m;
    while (mm.pend_tail != mm.pend_head) {
        mm.pend[mm.pend_tail].filled = 0;
        mm.pend_tail = (mm.pend_tail + 1) % (int)CZ_ARRAY_SIZE(mm.pend);
    }
    if (mm_ready()) {
        unsigned h = mm.handle;
        while (cz_vchiq_recv(h, &m, sizeof m, NULL, 0) > 0)
            ;
    }
    mm.last_event = 0;
    cz_mutex_unlock(&mm.lock);
}

u32 cz_mmal_last_event(void) { return mm.last_event; }
