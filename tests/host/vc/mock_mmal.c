/* Mock MMAL VPU worker implementation (see mock_mmal.h).
 *
 * The worker is single threaded like the mock peer: it answers while the
 * consume walk runs, so exactly one request and one reply are in flight.  All
 * reply shapes come from include/cz/mmal.h - nothing here re-invents a layout,
 * which is what makes the byte-level checks meaningful.                */
#include <stdio.h>
#include <string.h>
#include "mock_vpu.h"
#include "mock_mmal.h"
#include "mock_zero.h"
#include "tcheck.h"

#define MAX_COMPS   8
#define MAX_PORTS   24

/* Published firmware MMAL version we report. */
#define W_MAJOR     15
#define W_MINOR     1
#define W_MINIMUM   10

enum { K_GENERIC = 0, K_DECODE, K_ISP };

struct comp_rec {
    char name[32];
    u32 handle;
    bool alive;                      /* DESTROY takes the object away      */
    u32 in, out, clocks;
};

struct port_rec {
    u32 comp, handle, type, index;
    bool enabled;                    /* the worker owns this, actions set it */
    bool pushed;                     /* last PORT_INFO_SET we received       */
    cz_mm_port_info_set_t set;
};

static struct {
    bool attached, inited;
    unsigned reqs, unhandled, bad_magic, short_frames, injected;
    unsigned type_count[CZ_MM_MSG_EVENT_TO_HOST + 1];
    unsigned act_count[CZ_MM_ACTION_SET_REQUIREMENTS + 1];
    u32 last_action, last_act_comp, last_act_port, last_peer_comp, last_peer_port;
    cz_mm_port_t last_wire;          /* copy of an action's with-port frame  */
    bool have_wire;
    bool fail_armed;                 /* answer one reply with fail_status    */
    u32 fail_status, fail_applied, fail_last_type;
    bool inject_pending;
    unsigned set_count, param_set_count, param_get_count;
    cz_mm_port_info_set_t last_set;
    char last_create[128];
    /* BUFFER_FROM_HOST bookkeeping - the frames are async, nothing replies. */
    unsigned post_count, post_comp, post_port, post_payload, post_length;
    u8 post_short[CZ_MMAL_SHORT_DATA];
    bool have_post;
    struct comp_rec comps[MAX_COMPS];
    unsigned ncomps;
    struct port_rec ports[MAX_PORTS];
    unsigned nports;
    u32 next_comp, next_port;
} W;

/* Demo SPS/PPS bytes the decode output reports as extradata (the client must
 * get these back verbatim - a truncated or shifted copy is a wire bug). */
static const u8 k_sps[8] = { 'a', 'v', 'c', 1, 's', 'p', 's', '1' };

/* The dispatcher (defined below) is what mock_vpu calls for DATA frames. */
static int mm_on_data(unsigned dstport, const u8 *payload, unsigned size);

static void worker_init(void)
{
    if (W.inited)
        return;
    memset(&W, 0, sizeof W);
    W.inited = true;
    /* Handles stay small and non-zero: a zero handle means "no such object"
     * on this protocol, so the client must never see one for a live port. */
    W.next_comp = 0x100;
    W.next_port = 0x2000;
    W.fail_status = ~0u;
}

void mmock_attach(void)
{
    worker_init();
    W.attached = true;
    mock_set_data_handler(mm_on_data);   /* answers every MMAL request      */
}
void mmock_detach(void) { W.attached = false; mock_set_data_handler(NULL); }
bool mmock_attached(void) { return W.attached; }

unsigned mmock_requests(void) { return W.reqs; }
unsigned mmock_unhandled(void) { return W.unhandled; }
unsigned mmock_bad_magic(void) { return W.bad_magic; }
unsigned mmock_short_frames(void) { return W.short_frames; }
unsigned mmock_type_count(u32 t) { return t <= CZ_MM_MSG_EVENT_TO_HOST ? W.type_count[t] : 0; }
unsigned mmock_action_count(u32 a) { return a <= CZ_MM_ACTION_SET_REQUIREMENTS ? W.act_count[a] : 0; }
u32  mmock_last_action(void) { return W.last_action; }
u32  mmock_last_action_comp(void) { return W.last_act_comp; }
u32  mmock_last_action_port(void) { return W.last_act_port; }
u32  mmock_last_action_peer_comp(void) { return W.last_peer_comp; }
u32  mmock_last_action_peer_port(void) { return W.last_peer_port; }
const cz_mm_port_t *mmock_last_action_wire(void) { return W.have_wire ? &W.last_wire : NULL; }
unsigned mmock_comp_count(void) { return W.ncomps; }
const char *mmock_last_create_name(void) { return W.last_create; }
unsigned mmock_set_count(void) { return W.set_count; }
const cz_mm_port_info_set_t *mmock_last_set(void) { return W.set_count ? &W.last_set : NULL; }
unsigned mmock_param_set_count(void) { return W.param_set_count; }
unsigned mmock_param_get_count(void) { return W.param_get_count; }
unsigned mmock_buffer_post_count(void) { return W.post_count; }
u32  mmock_buffer_post_comp(void) { return W.post_comp; }
u32  mmock_buffer_post_port(void) { return W.post_port; }
u32  mmock_buffer_payload_in_msg(void) { return W.post_payload; }
u32  mmock_buffer_length(void) { return W.post_length; }
const u8 *mmock_buffer_short_data(void) { return W.have_post ? W.post_short : NULL; }
unsigned mmock_injected_frames(void) { return W.injected; }

static bool g_dec_sim;
static bool g_dec_fail;
static bool g_inline;
static unsigned g_dec_chunks;
static bool g_dec_fmt_sent;

void mmock_decode_sim(bool enable, bool fail_midway)
{
    g_dec_sim = enable;
    g_dec_fail = fail_midway;
    g_dec_chunks = 0;
    g_dec_fmt_sent = false;
}
void mmock_inline_frame(bool on) { g_inline = on; }
unsigned mmock_decode_chunks_seen(void) { return g_dec_chunks; }
const u8 *mmock_extradata_pattern(unsigned *len)
{
    if (len)
        *len = sizeof k_sps;
    return k_sps;
}

u32 mmock_comp_handle_by_name(const char *name)
{
    for (unsigned i = 0; i < W.ncomps; i++)
        if (W.comps[i].alive && !strcmp(W.comps[i].name, name))
            return W.comps[i].handle;
    return 0;
}

u32 mmock_port_handle(u32 comp_handle, unsigned type, unsigned index)
{
    for (unsigned i = 0; i < W.nports; i++)
        if (W.ports[i].comp == comp_handle && W.ports[i].type == type &&
            W.ports[i].index == index)
            return W.ports[i].handle;
    return 0;
}

void mmock_fail_next(unsigned mmal_status)
{
    worker_init();
    W.fail_armed = true;
    W.fail_status = mmal_status;
    W.fail_last_type = 0;
}
unsigned mmock_fail_armed(void) { return W.fail_armed ? W.fail_status : ~0u; }
unsigned mmock_fail_applied(void) { return W.fail_applied; }
u32  mmock_fail_last_type(void) { return W.fail_last_type; }

void mmock_inject_unsolicited(void)
{
    worker_init();
    W.inject_pending = true;
}

/* ---- registry helpers ------------------------------------------------------- */
static int kind_of(const char *name)
{
    if (strstr(name, "decode"))
        return K_DECODE;
    if (strstr(name, "isp"))
        return K_ISP;
    return K_GENERIC;
}

static struct comp_rec *comp_find(u32 handle)
{
    for (unsigned i = 0; i < W.ncomps; i++)
        if (W.comps[i].alive && W.comps[i].handle == handle)
            return &W.comps[i];
    return NULL;
}

static int port_find(u32 comp, unsigned type, unsigned index)
{
    for (unsigned i = 0; i < W.nports; i++)
        if (W.ports[i].comp == comp && W.ports[i].type == type && W.ports[i].index == index)
            return (int)i;
    return -1;
}

/* The real worker mints a port handle the first time a port is queried, so a
 * get before any set behaves like firmware: same handle for every later use. */
static struct port_rec *port_ensure(u32 comp, unsigned type, unsigned index)
{
    int i = port_find(comp, type, index);
    if (i >= 0)
        return &W.ports[i];
    if (W.nports >= MAX_PORTS) {
        CHECK(W.nports < MAX_PORTS, "mock port table overflow (%u)", W.nports);
        return NULL;
    }
    struct port_rec *p = &W.ports[W.nports++];
    memset(p, 0, sizeof *p);
    p->comp = comp;
    p->type = type;
    p->index = index;
    p->handle = W.next_port;
    W.next_port += 4;               /* distinct, non-zero, stable           */
    return p;
}

/* ---- reply plumbing --------------------------------------------------------- */
static u32 want_status(u32 type)
{
    if (!W.fail_armed)
        return CZ_MM_STATUS_SUCCESS;
    W.fail_armed = false;
    W.fail_applied++;
    W.fail_last_type = type;
    return W.fail_status;
}

static void wreply(unsigned dstport, u32 type, u32 ctx, u32 status,
                   const void *payload, unsigned plen)
{
    static cz_mm_msg_t rep;          /* one in flight: the walk is serial    */
    CHECK(plen <= CZ_MMAL_MSG_MAX_PAYLOAD, "reply payload %u over cap", plen);
    memset(&rep, 0, sizeof rep);
    rep.h.magic = CZ_MMAL_MAGIC;
    rep.h.type = type;               /* a reply always echoes the request verb */
    rep.h.control_service = 0;
    rep.h.context = ctx;             /* the client matches on (type, context) */
    rep.h.status = status;           /* header and body status agree, as upstream */
    if (payload && plen)
        memcpy(rep.u.payload, payload, plen);
    mock_send_data(dstport, &rep, sizeof(rep.h) + plen);
}

static void wsimple(unsigned dstport, u32 type, u32 ctx)
{
    cz_mm_simple_reply_t s;
    s.status = want_status(type);
    wreply(dstport, type, ctx, s.status, &s, sizeof s);
}

/* Junk the client must skip: an unsolicited event plus a stale reply whose
 * context belongs to no pending request.  Sent right before the real answer
 * so the receive path has to look past both.                           */
static void inject_junk(unsigned dstport, u32 ctx)
{
    static cz_mm_msg_t j;
    memset(&j, 0, sizeof j);
    j.h.magic = CZ_MMAL_MAGIC;
    j.h.type = CZ_MM_MSG_EVENT_TO_HOST;
    j.h.context = 0;                 /* 0 marks an unsolicited message      */
    j.u.event_to_host.port_type = CZ_MMAL_PORT_OUTPUT;
    j.u.event_to_host.port_num = 0;
    j.u.event_to_host.cmd = CZ_MMAL_EVENT_EOS;
    j.u.event_to_host.length = 4;
    memcpy(j.u.event_to_host.data, "eos!", 4);
    mock_send_data(dstport, &j, sizeof(j.h) + sizeof(j.u.event_to_host));
    W.injected++;

    memset(&j, 0, sizeof j);
    j.h.magic = CZ_MMAL_MAGIC;
    j.h.type = CZ_MM_MSG_GET_VERSION;   /* same verb, dead context: late reply */
    j.h.context = ctx + 1000u;
    j.u.version.flags = 1;
    j.u.version.major = 999;             /* would betray a wrong match         */
    j.u.version.minor = 999;
    j.u.version.minimum = 999;
    mock_send_data(dstport, &j, sizeof(j.h) + sizeof(j.u.version));
    W.injected++;
}

/* ---- worker state defaults -----------------------------------------------
 * What firmware reports for a freshly created component: buffer minimums the
 * client must respect, the recommended pool, and an elementary-stream format
 * that matches the chips in the M3 pipelines (decode hands out 'avc1' with a
 * little SPS/PPS extradata, isp outputs the ISP RGB packing 'RV1F').    */
static void fill_defaults(const struct port_rec *p, cz_mm_port_t *w,
                          cz_mm_es_format_t *f, cz_mm_es_union_t *es,
                          u8 *xtra, u32 *xlen)
{
    struct comp_rec *c = comp_find(p->comp);
    int kind = c ? kind_of(c->name) : K_GENERIC;

    memset(w, 0, sizeof *w);
    memset(f, 0, sizeof *f);
    memset(es, 0, sizeof *es);
    w->type = p->type;
    w->index = (u16)p->index;
    w->index_all = (u16)p->index;
    /* The enable state stays the worker's own: PORT_INFO_SET does not switch
     * a port on or off, only PORT_ACTION does.                            */
    w->is_enabled = p->enabled ? 1u : 0u;
    w->component = p->comp;
    w->capabilities = p->type == CZ_MMAL_PORT_CONTROL
                      ? 0u : (CZ_MMAL_PORT_CAP_ALLOCATION |
                               (p->type == CZ_MMAL_PORT_OUTPUT ? CZ_MMAL_PORT_CAP_EVENT_FORMAT : 0u));

    if (p->type == CZ_MMAL_PORT_CONTROL) {
        /* Control traffic is small and short-lived upstream. */
        w->buffer_num_min = 1;
        w->buffer_size_min = 128;
        w->buffer_alignment_min = 32;
        w->buffer_num_recommended = 2;
        w->buffer_size_recommended = 256;
        w->buffer_num = 2;
        w->buffer_size = 256;
        f->type = CZ_MMAL_ES_CONTROL;
        *xlen = 0;
        return;
    }

    w->buffer_num_min = 3;
    w->buffer_size_min = 2048;
    w->buffer_alignment_min = 32;
    w->buffer_num_recommended = 5;
    w->buffer_size_recommended = 4096;
    /* A fresh port already runs at its recommendation, like mmal-vchiq does. */
    w->buffer_num = 5;
    w->buffer_size = 4096;
    f->type = CZ_MMAL_ES_VIDEO;

    if (p->type == CZ_MMAL_PORT_OUTPUT) {
        f->flags = CZ_MMAL_ES_FLAG_FRAMED;
        f->bitrate = 0;
        es->video.crop = (cz_mm_rect_t){ 0, 0, 1920, 1080 };
        es->video.frame_rate = (cz_mm_fract_t){ 30, 1 };
        es->video.par = (cz_mm_fract_t){ 1, 1 };
        if (kind == K_DECODE) {
            f->encoding = f->encoding_variant = CZ_MMAL_ENC_H264;
            es->video.width = 1920;
            es->video.height = 1080;
            *xlen = sizeof k_sps;
            memcpy(xtra, k_sps, sizeof k_sps);
            return;
        }
        f->encoding = f->encoding_variant = (kind == K_ISP) ? CZ_MMAL_ENC_RGB565_ISP
                                                           : CZ_MMAL_ENC_OPAQUE;
        es->video.width = 1920;
        es->video.height = 1080;
        *xlen = 0;
        return;
    }

    /* Inputs start opaque and unconstrained: the tunnel copy is what gives a
     * decoder output's geometry to an isp input later.                    */
    f->encoding = CZ_MMAL_ENC_OPAQUE;
    f->encoding_variant = CZ_MMAL_ENC_OPAQUE;
    *xlen = 0;
}

/* Build one full PORT_INFO reply for a tracked port from its state: either
 * what the client last pushed (PORT_INFO_SET) or firmware defaults.     */
static void send_port_info(unsigned dstport, u32 verb, u32 ctx,
                           const struct port_rec *p, u32 status)
{
    static cz_mm_msg_t rep;
    memset(&rep, 0, sizeof rep);
    cz_mm_port_info_reply_t *pi = &rep.u.port_info_reply;

    pi->status = status;
    pi->component_handle = p->comp;
    pi->port_type = p->type;
    pi->port_index = p->index;
    pi->found = 1;
    pi->port_handle = p->handle;

    if (p->pushed) {
        /* A set request carries the whole port + es format, so a get after it
         * answers with exactly those bytes - that is how a pushed geometry or
         * buffer pool becomes visible to the client again.                 */
        pi->port = p->set.port;
        pi->format = p->set.format;
        pi->es = p->set.es;
        memcpy(pi->extradata, p->set.extradata, sizeof pi->extradata);
        pi->port.is_enabled = p->enabled ? 1u : 0u;   /* worker stays authority */
    } else {
        u32 xlen = 0;
        fill_defaults(p, &pi->port, &pi->format, &pi->es, pi->extradata, &xlen);
        pi->format.extradata_size = xlen;
    }
    wreply(dstport, verb, ctx, status, pi, sizeof *pi);
}

/* ---- per-verb handlers ------------------------------------------------------ */
static void h_version(unsigned dst, u32 ctx, unsigned size)
{
    CHECK(size == sizeof(cz_mm_header_t) + sizeof(cz_mm_version_t),
          "GET_VERSION frame %u bytes", size);
    cz_mm_version_t v;
    v.flags = 0;
    v.major = W_MAJOR;
    v.minor = W_MINOR;
    v.minimum = W_MINIMUM;
    /* This reply carries no status field of its own; the header keeps it. */
    wreply(dst, CZ_MM_MSG_GET_VERSION, ctx, want_status(CZ_MM_MSG_GET_VERSION),
           &v, sizeof v);
}

static void h_create(unsigned dst, u32 ctx, const cz_mm_msg_t *m, unsigned size)
{
    CHECK(size == sizeof(cz_mm_header_t) + sizeof(cz_mm_comp_create_t),
          "COMPONENT_CREATE frame %u bytes", size);
    char name[128];
    memcpy(name, m->u.component_create.name, sizeof name);
    name[sizeof name - 1] = '\0';
    CHECK(name[0] != '\0', "COMPONENT_CREATE carried an empty name");
    snprintf(W.last_create, sizeof W.last_create, "%.127s", name);

    u32 st = want_status(CZ_MM_MSG_COMPONENT_CREATE);
    cz_mm_comp_create_reply_t r;
    memset(&r, 0, sizeof r);
    r.status = st;
    if (st == CZ_MM_STATUS_SUCCESS) {
        if (W.ncomps < MAX_COMPS) {
            struct comp_rec *c = &W.comps[W.ncomps++];
            memset(c, 0, sizeof *c);
            snprintf(c->name, sizeof c->name, "%.31s", name);
            c->handle = W.next_comp;
            W.next_comp += 4;                     /* distinct per component */
            c->alive = true;
            int k = kind_of(name);
            c->in = 1;
            c->out = (k == K_ISP) ? 2u : 1u;      /* isp has two RGB outputs */
            c->clocks = 0;
            r.component_handle = c->handle;
            r.input_num = c->in;
            r.output_num = c->out;
            r.clock_num = c->clocks;
        }
    }
    wreply(dst, CZ_MM_MSG_COMPONENT_CREATE, ctx, st, &r, sizeof r);
}

static void h_port_get(unsigned dst, u32 ctx, const cz_mm_msg_t *m, unsigned size)
{
    CHECK(size == sizeof(cz_mm_header_t) + sizeof(cz_mm_port_info_get_t),
          "PORT_INFO_GET frame %u bytes", size);
    const cz_mm_port_info_get_t *q = &m->u.port_info_get;
    CHECK(comp_find(q->component_handle) != NULL,
          "PORT_INFO_GET for unknown component 0x%x", (unsigned)q->component_handle);
    struct port_rec *p = port_ensure(q->component_handle, q->port_type, q->index);
    if (!p) {
        wsimple(dst, CZ_MM_MSG_PORT_INFO_GET, ctx);
        return;
    }
    send_port_info(dst, CZ_MM_MSG_PORT_INFO_GET, ctx, p, want_status(CZ_MM_MSG_PORT_INFO_GET));
}

static void h_port_set(unsigned dst, u32 ctx, const cz_mm_msg_t *m, unsigned size)
{
    CHECK(size == sizeof(cz_mm_header_t) + sizeof(cz_mm_port_info_set_t),
          "PORT_INFO_SET frame %u bytes", size);
    const cz_mm_port_info_set_t *s = &m->u.port_info_set;
    /* The client must send a self-consistent request: the published port body
     * has to describe the very port being written, and the pool must respect
     * the minimums.  A mismatch would be accepted by firmware as garbage. */
    CHECK(s->port.type == s->port_type && s->port.index == s->port_index,
          "PORT_INFO_SET body type %u idx %u vs request type %u idx %u",
          s->port.type, s->port.index, s->port_type, s->port_index);
    CHECK(s->port.buffer_num >= s->port.buffer_num_min &&
          s->port.buffer_size >= s->port.buffer_size_min,
          "PORT_INFO_SET pool %ux%u under minimum %ux%u",
          s->port.buffer_num, s->port.buffer_size,
          s->port.buffer_num_min, s->port.buffer_size_min);
    CHECK(s->format.extradata_size <= CZ_MMAL_EXTRADATA_MAX,
          "PORT_INFO_SET extradata_size %u over cap", s->format.extradata_size);
    CHECK(s->format.type <= CZ_MMAL_ES_SUBPICTURE,
          "PORT_INFO_SET es type %u out of range", s->format.type);

    struct port_rec *p = port_ensure(s->component_handle, s->port_type, s->port_index);
    /* Take the status first: a refused write must not change worker state. */
    u32 st = want_status(CZ_MM_MSG_PORT_INFO_SET);
    if (!p) {
        cz_mm_simple_reply_t r = { st };
        wreply(dst, CZ_MM_MSG_PORT_INFO_SET, ctx, st, &r, sizeof r);
        return;
    }
    if (st == CZ_MM_STATUS_SUCCESS) {
        p->set = *s;
        p->pushed = true;
        W.last_set = *s;                   /* the test compares it byte-wise  */
        W.set_count++;
    }
    send_port_info(dst, CZ_MM_MSG_PORT_INFO_SET, ctx, p, st);
}

static struct port_rec *port_by_handle(u32 handle)
{
    for (unsigned i = 0; i < W.nports; i++)
        if (W.ports[i].handle == handle)
            return &W.ports[i];
    return NULL;
}

/* The two action frames differ in shape, and firmware picks them by the action
 * id.  Checking which one arrived is exactly what guards a GPU tunnel: a
 * CONNECT in the with-port frame never wires anything.                    */
static void h_action(unsigned dst, u32 ctx, const cz_mm_msg_t *m, unsigned size)
{
    /* Status first: a refused action must not move worker state either. */
    u32 st = want_status(CZ_MM_MSG_PORT_ACTION);
    CHECK(size >= sizeof(cz_mm_header_t) + 12u, "PORT_ACTION frame %u bytes", size);
    u32 action = m->u.action_handle.action;
    u32 comp = m->u.action_handle.component_handle;
    u32 port = m->u.action_handle.port_handle;
    W.last_action = action;
    W.last_act_comp = comp;
    W.last_act_port = port;
    if (action <= CZ_MM_ACTION_SET_REQUIREMENTS)
        W.act_count[action]++;

    if (action == CZ_MM_ACTION_CONNECT || action == CZ_MM_ACTION_DISCONNECT) {
        CHECK(size == sizeof(cz_mm_header_t) + sizeof(cz_mm_action_handle_t),
              "action %u must use the handle frame (%u bytes)", action, size);
        u32 pc = m->u.action_handle.connect_component_handle;
        u32 pp = m->u.action_handle.connect_port_handle;
        CHECK(pc != 0 && pp != 0, "tunnel action %u carried zero partner", action);
        CHECK(port_by_handle(port) != NULL, "action for unknown port 0x%x", (unsigned)port);
        CHECK(port_by_handle(pp) != NULL, "tunnel partner port 0x%x unknown", (unsigned)pp);
        W.last_peer_comp = pc;
        W.last_peer_port = pp;
    } else {
        CHECK(size == sizeof(cz_mm_header_t) + sizeof(cz_mm_action_port_t),
              "action %u must use the with-port frame (%u bytes)", action, size);
        const cz_mm_port_t *w = &m->u.action_port.port;
        struct port_rec *p = port_by_handle(port);
        CHECK(p != NULL, "with-port action for unknown port 0x%x", (unsigned)port);
        if (p) {
            CHECK(w->type == p->type && w->index == p->index,
                  "action port body type %u idx %u vs tracked %u idx %u",
                  w->type, w->index, p->type, p->index);
            CHECK(w->buffer_num >= w->buffer_num_min && w->buffer_size >= w->buffer_size_min,
                  "action pool %ux%u under minimum %ux%u",
                  w->buffer_num, w->buffer_size, w->buffer_num_min, w->buffer_size_min);
        }
        W.last_wire = *w;
        W.have_wire = true;
        /* The worker owns the enable state, and only a accepted action moves
         * it - otherwise the next PORT_INFO_GET would contradict the reply. */
        if (p && st == CZ_MM_STATUS_SUCCESS && action == CZ_MM_ACTION_ENABLE)
            p->enabled = true;
        else if (p && st == CZ_MM_STATUS_SUCCESS && action == CZ_MM_ACTION_DISABLE)
            p->enabled = false;
        struct comp_rec *c = comp_find(comp);
        if (p && c && !strcmp(c->name, "video_decode") && st == CZ_MM_STATUS_SUCCESS) {
            if (action == CZ_MM_ACTION_DISABLE)
                mzero_port_disabled(dst, port);
            else if (action == CZ_MM_ACTION_ENABLE && p->type == CZ_MMAL_PORT_OUTPUT)
                mzero_port_enabled(port);
        }
    }
    cz_mm_simple_reply_t r = { st };
    wreply(dst, CZ_MM_MSG_PORT_ACTION, ctx, st, &r, sizeof r);
}

/* The object is gone: later traffic for it must fail, and its ports go back
 * to the pool exactly as firmware frees them.  Without this the tables fill
 * up and later creates would fail for reasons no real device has.          */
static void comp_release(u32 handle)
{
    struct comp_rec *c = comp_find(handle);
    if (!c)
        return;
    c->alive = false;
    /* Drop every port record that belonged to this component. */
    unsigned w = 0;
    for (unsigned i = 0; i < W.nports; i++)
        if (W.ports[i].comp != handle)
            W.ports[w++] = W.ports[i];
    W.nports = w;
    /* Compact the component table so freed slots are reusable.           */
    unsigned k = 0;
    for (unsigned i = 0; i < W.ncomps; i++)
        if (W.comps[i].alive) {
            if (k != i)
                W.comps[k] = W.comps[i];
            k++;
        }
    W.ncomps = k;
}

static void h_comp_verb(unsigned dst, u32 ctx, u32 type, const cz_mm_msg_t *m, unsigned size)
{
    CHECK(size == sizeof(cz_mm_header_t) + sizeof(u32), "verb %u frame %u bytes", type, size);
    u32 handle = m->u.component_handle.component_handle;
    struct comp_rec *c = comp_find(handle);
    CHECK(c != NULL, "component verb %u for unknown handle 0x%x", type, (unsigned)handle);
    u32 st = want_status(type);
    if (type == CZ_MM_MSG_COMPONENT_DESTROY && st == CZ_MM_STATUS_SUCCESS && c) {
        comp_release(handle);
    }
    cz_mm_simple_reply_t r = { st };
    wreply(dst, type, ctx, st, &r, sizeof r);
}

static void h_param_set(unsigned dst, u32 ctx, const cz_mm_msg_t *m, unsigned size)
{
    CHECK(size >= sizeof(cz_mm_header_t) + offsetof(cz_mm_param_set_t, value),
          "PARAMETER_SET frame %u bytes", size);
    const cz_mm_param_set_t *q = &m->u.parameter_set;
    CHECK(port_by_handle(q->port_handle) != NULL,
          "PARAMETER_SET for unknown port 0x%x", (unsigned)q->port_handle);
    /* Upstream counts the id and size words inside the value size. */
    CHECK(q->size >= 8u, "PARAMETER_SET size %u below its own header", q->size);
    W.param_set_count++;
    if (!mzero_param(q->port_handle, q->id, q->value[0])) {
        cz_mm_simple_reply_t no = { CZ_MM_STATUS_ENOSYS };
        wreply(dst, CZ_MM_MSG_PORT_PARAMETER_SET, ctx, no.status, &no, sizeof no);
        return;
    }
    wsimple(dst, CZ_MM_MSG_PORT_PARAMETER_SET, ctx);
}

static void h_param_get(unsigned dst, u32 ctx, const cz_mm_msg_t *m, unsigned size)
{
    CHECK(size == sizeof(cz_mm_header_t) + sizeof(cz_mm_param_get_t),
          "PARAMETER_GET frame %u bytes", size);
    const cz_mm_param_get_t *q = &m->u.parameter_get;
    CHECK(port_by_handle(q->port_handle) != NULL,
          "PARAMETER_GET for unknown port 0x%x", (unsigned)q->port_handle);
    cz_mm_param_get_reply_t r;
    memset(&r, 0, sizeof r);
    r.status = want_status(CZ_MM_MSG_PORT_PARAMETER_GET);
    r.id = q->id;
    /* Eight payload bytes plus the two words the request already counted. */
    r.size = 2u * sizeof(u32) + 8u;
    r.value[0] = 0xf00dfeedu;
    r.value[1] = 0x00000008u;
    W.param_get_count++;
    wreply(dst, CZ_MM_MSG_PORT_PARAMETER_GET, ctx, r.status,
           &r, offsetof(cz_mm_param_get_reply_t, value) + 8u);
}

/* BUFFER_FROM_HOST is asynchronous: the worker takes the frame and answers
 * nothing until the port produces something.  These shape checks are what
 * make the client's posting path meaningful on the host suite.             */
static void h_post(unsigned dstport, const cz_mm_msg_t *m, unsigned size)
{
    CHECK(size >= sizeof(cz_mm_header_t) + offsetof(cz_mm_buffer_msg_t, short_data),
          "BUFFER_FROM_HOST frame %u bytes", size);
    const cz_mm_buffer_msg_t *b = &m->u.buffer_from_host;
    CHECK(b->drvbuf.magic == CZ_MMAL_MAGIC, "buffer drvbuf magic 0x%08x",
          (unsigned)b->drvbuf.magic);
    struct comp_rec *c = comp_find(b->drvbuf.component_handle);
    struct port_rec *p = port_by_handle(b->drvbuf.port_handle);
    CHECK(c != NULL,
          "buffer for unknown component 0x%x", (unsigned)b->drvbuf.component_handle);
    CHECK(p != NULL,
          "buffer for unknown port 0x%x", (unsigned)b->drvbuf.port_handle);
    CHECK(b->payload_in_message <= CZ_MMAL_SHORT_DATA,
          "payload_in_message %u over short-data cap", b->payload_in_message);
    if (b->payload_in_message > 0) {
        CHECK(b->buffer_header.length <= CZ_MMAL_SHORT_DATA,
              "short buffer length %u over cap", b->buffer_header.length);
    }
    W.post_count++;
    W.post_comp = b->drvbuf.component_handle;
    W.post_port = b->drvbuf.port_handle;
    W.post_payload = b->payload_in_message;
    W.post_length = b->buffer_header.length;
    memcpy(W.post_short, b->short_data, sizeof W.post_short);
    W.have_post = true;

    if (c && p && !strcmp(c->name, "video_decode")) {
        mzero_post(dstport, m, p->type == CZ_MMAL_PORT_OUTPUT);
        return;
    }
    if (g_dec_sim && c && p && strcmp(c->name, "ril.image_decode") == 0 &&
        p->type == CZ_MMAL_PORT_INPUT) {
        g_dec_chunks++;
        /* 1. Return the input buffer (triggers CZ_MM_IN_OTHER_PORT). */
        cz_mm_msg_t ret;
        memset(&ret, 0, sizeof ret);
        ret.h.magic = CZ_MMAL_MAGIC;
        ret.h.type = CZ_MM_MSG_BUFFER_TO_HOST;
        ret.h.context = b->drvbuf.client_context;
        ret.h.status = CZ_MM_STATUS_SUCCESS;
        ret.u.buffer_from_host.drvbuf = b->drvbuf;
        ret.u.buffer_from_host.buffer_header = b->buffer_header;
        ret.u.buffer_from_host.buffer_header.length = 0;
        mock_send_data(dstport, &ret, sizeof(ret.h) + sizeof(ret.u.buffer_from_host));

        /* 2. On first chunk, emit FORMAT_CHANGED (32x32 I420). */
        if (!g_dec_fmt_sent) {
            g_dec_fmt_sent = true;
            cz_mm_msg_t ev;
            memset(&ev, 0, sizeof ev);
            ev.h.magic = CZ_MMAL_MAGIC;
            ev.h.type = CZ_MM_MSG_EVENT_TO_HOST;
            ev.h.status = CZ_MM_STATUS_SUCCESS;
            ev.u.event_to_host.cmd = CZ_MMAL_EVENT_FORMAT_CHANGED;
            cz_mm_fmt_changed_t fc;
            memset(&fc, 0, sizeof fc);
            fc.buffer_size_min = 32u * 32u * 3u / 2u;
            fc.buffer_num_min = 1;
            fc.buffer_size_recommended = 32u * 32u * 3u / 2u;
            fc.buffer_num_recommended = 1;
            fc.format.type = CZ_MMAL_ES_VIDEO;
            fc.format.encoding = CZ_MMAL_ENC_I420;
            fc.es.video.width = 32;
            fc.es.video.height = 32;
            fc.es.video.crop.width = 32;
            fc.es.video.crop.height = 32;
            ev.u.event_to_host.length = offsetof(cz_mm_fmt_changed_t, extradata);
            memcpy(ev.u.event_to_host.data, &fc, ev.u.event_to_host.length);
            mock_send_data(dstport, &ev, sizeof(ev.h) + sizeof(ev.u.event_to_host));
        }

        /* 3. On EOS chunk, emit decoded output frame (or EIO if fail_midway). */
        if (b->buffer_header.flags & CZ_MMAL_BH_FLAG_EOS) {
            u32 out_h = mmock_port_handle(c->handle, CZ_MMAL_PORT_OUTPUT, 0);
            cz_mm_msg_t frm;
            memset(&frm, 0, sizeof frm);
            frm.h.magic = CZ_MMAL_MAGIC;
            frm.h.type = CZ_MM_MSG_BUFFER_TO_HOST;
            frm.h.status = g_dec_fail ? CZ_MM_STATUS_EIO : CZ_MM_STATUS_SUCCESS;
            frm.u.buffer_from_host.drvbuf.magic = CZ_MMAL_MAGIC;
            frm.u.buffer_from_host.drvbuf.component_handle = c->handle;
            frm.u.buffer_from_host.drvbuf.port_handle = out_h;
            frm.u.buffer_from_host.buffer_header.length = g_dec_fail ? 0u : (32u * 32u * 3u / 2u);
            if (g_inline) {
                frm.u.buffer_from_host.buffer_header.length = 5;
                frm.u.buffer_from_host.payload_in_message = 5;
                memcpy(frm.u.buffer_from_host.short_data, "frame", 5);
            }
            mock_send_data(dstport, &frm, sizeof(frm.h) + sizeof(frm.u.buffer_from_host));
        }
    }
}

static int mm_on_data(unsigned dstport, const u8 *payload, unsigned size)
{
    static cz_mm_msg_t in;             /* serial walk: one frame at a time   */

    W.reqs++;
    if (size < sizeof(cz_mm_header_t)) {
        W.short_frames++;
        return -CZ_EINVAL;
    }
    memset(&in, 0, sizeof in);
    memcpy(&in, payload, size > sizeof in ? sizeof in : size);
    if (in.h.magic != CZ_MMAL_MAGIC) {
        W.bad_magic++;
        CHECK(in.h.magic == CZ_MMAL_MAGIC, "frame magic %08x is not MMAL",
              (unsigned)in.h.magic);
        return -CZ_EINVAL;
    }
    u32 type = in.h.type, ctx = in.h.context;
    if (type <= CZ_MM_MSG_EVENT_TO_HOST)
        W.type_count[type]++;
    if (W.inject_pending) {
        W.inject_pending = false;
        inject_junk(dstport, ctx);      /* the client must look past both     */
    }
    switch (type) {
    case CZ_MM_MSG_GET_VERSION:              h_version(dstport, ctx, size); break;
    case CZ_MM_MSG_COMPONENT_CREATE:         h_create(dstport, ctx, &in, size); break;
    case CZ_MM_MSG_COMPONENT_DESTROY:
    case CZ_MM_MSG_COMPONENT_ENABLE:
    case CZ_MM_MSG_COMPONENT_DISABLE:        h_comp_verb(dstport, ctx, type, &in, size); break;
    case CZ_MM_MSG_PORT_INFO_GET:            h_port_get(dstport, ctx, &in, size); break;
    case CZ_MM_MSG_PORT_INFO_SET:            h_port_set(dstport, ctx, &in, size); break;
    case CZ_MM_MSG_PORT_ACTION:              h_action(dstport, ctx, &in, size); break;
    case CZ_MM_MSG_PORT_PARAMETER_SET:       h_param_set(dstport, ctx, &in, size); break;
    case CZ_MM_MSG_PORT_PARAMETER_GET:       h_param_get(dstport, ctx, &in, size); break;
    case CZ_MM_MSG_BUFFER_FROM_HOST:         h_post(dstport, &in, size); break;
    default:
        W.unhandled++;                    /* nothing answered on purpose     */
        return -CZ_ENOSYS;
    }
    return 0;
}
