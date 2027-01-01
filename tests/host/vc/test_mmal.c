/* Host tests for the generic MMAL client (drivers/vc/mmal.c).
 *
 * The peer here is mock_mmal.c: a firmware-side MMAL worker that answers over
 * the same VCHIQ byte stream the VCHIQ suite already drives, so requests are
 * checked against real published shapes instead of a convenience stub.  Two
 * knobs reproduce what firmware forces on us - one failing status, and junk
 * messages ahead of the real reply - and everything runs twice to prove the
 * control plane leaks nothing and can be torn down and rebuilt.           */
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/mmal.h>
#include <cz/video.h>
#include "vc_priv.h"          /* VC_SVC_MSG_MAX: received frames must not truncate */
#include "mock_vpu.h"
#include "mock_mmal.h"
#include "tcheck.h"

void shim_platform(int p);
extern void (*shim_idle_hook)(void);
extern int shim_verbose;

#define MM_FOURCC     CZ_MMAL_SERVICE_FOURCC

/* What the mock worker publishes for data ports (see mock_mmal.c). */
#define B_NUM_MIN     3u
#define B_SIZE_MIN    2048u
#define B_ALIGN_MIN   32u
#define B_NUM_REC     5u
#define B_SIZE_REC    4096u

static cz_mmal_component_t *dec, *isp;

/* Independent re-pin of the wire ABI in this translation unit: a header edit
 * that quietly changes a number fails the build here, not only at run time. */
_Static_assert(sizeof(cz_mm_header_t) == 24, "header 24");
_Static_assert(sizeof(cz_mm_port_t) == 64, "port 64");
_Static_assert(sizeof(cz_mm_es_format_t) == 32, "es format 32");
_Static_assert(sizeof(cz_mm_video_format_t) == 44, "video 44");
_Static_assert(sizeof(cz_mm_es_union_t) == 44, "es union 44");
_Static_assert(sizeof(cz_mm_buffer_msg_t) == 272, "buffer message 272");
_Static_assert(sizeof(cz_mm_param_set_t) == 400, "parameter set 400");
_Static_assert(CZ_MMAL_SERVICE_FOURCC == 0x6d6d616cu, "lowercase mmal fourcc");
_Static_assert(CZ_MMAL_MAGIC == 0x6c616d6du, "message magic");
_Static_assert(sizeof(cz_mm_msg_t) <= CZ_MMAL_MSG_MAX_SIZE, "one wire message fits");

static unsigned pool_used(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < CZ_MMAL_MAX_COMPONENTS; i++)
        if (cz_mmal_slot(i) && cz_mmal_slot(i)->in_use)
            n++;
    return n;
}

static int slot_of(const cz_mmal_component_t *c)
{
    /* The pool is one array, so the index is what diagnostics report. */
    return (int)(c - cz_mmal_slot(0));
}

static cz_mmal_port_t *port_of(cz_mmal_component_t *c, cz_mmal_port_type_t t, unsigned i)
{
    return cz_mmal_port(c, t, i);
}

/* ------------------------------------------------------------- wire ABI */

/* CZ_MMAL_TIME_UNKNOWN is written as (i64)1 << 63, which trips UBSan's
 * signed-shift check when evaluated on a host.  Rebuild the same bit pattern
 * from an unsigned shift: the wire and i64 values stay identical.        */
static i64 time_unknown(void)
{
    u64 b = (u64)1 << 63;
    i64 t;
    memcpy(&t, &b, sizeof t);
    return t;
}

static void mm_abi(void)
{
    CHECK(sizeof(cz_mm_header_t) == 24, "header size %u", (unsigned)sizeof(cz_mm_header_t));
    CHECK(offsetof(cz_mm_header_t, context) == 12, "header context at 12");
    CHECK(offsetof(cz_mm_header_t, status) == 16, "header status at 16");
    CHECK(offsetof(cz_mm_header_t, type) == 4, "header verb at 4");

    CHECK(sizeof(cz_mm_port_t) == 64, "wire port is 64 bytes (%u)",
          (unsigned)sizeof(cz_mm_port_t));
    CHECK(offsetof(cz_mm_port_t, buffer_num) == 44, "port buffer_num at 44");
    CHECK(offsetof(cz_mm_port_t, capabilities) == 60, "port capabilities at 60");

    CHECK(sizeof(cz_mm_es_format_t) == 32, "wire es format 32 (%u)",
          (unsigned)sizeof(cz_mm_es_format_t));
    CHECK(sizeof(cz_mm_video_format_t) == 44, "video format 44 (%u)",
          (unsigned)sizeof(cz_mm_video_format_t));
    CHECK(sizeof(cz_mm_es_union_t) == 44, "es union takes the video side (%u)",
          (unsigned)sizeof(cz_mm_es_union_t));

    CHECK(offsetof(cz_mm_buffer_header_t, pts) == 32, "buffer pts at 32");
    CHECK(offsetof(cz_mm_buffer_header_t, dts) == 40, "buffer dts at 40");
    CHECK(offsetof(cz_mm_buffer_header_t, user_data) == 52, "buffer user_data at 52");
    CHECK(sizeof(cz_mm_buffer_msg_t) == 272, "buffer message 272 (%u)",
          (unsigned)sizeof(cz_mm_buffer_msg_t));

    CHECK(sizeof(cz_mm_param_set_t) == 400, "parameter set 400 (%u)",
          (unsigned)sizeof(cz_mm_param_set_t));

    /* Port info replies are what carries a whole port plus its es format. */
    CHECK(offsetof(cz_mm_port_info_reply_t, port) == 24, "reply port body at 24");
    CHECK(offsetof(cz_mm_port_info_reply_t, format) == 88, "reply format at 88");
    CHECK(offsetof(cz_mm_port_info_reply_t, es) == 120, "reply es at 120");
    CHECK(offsetof(cz_mm_port_info_reply_t, extradata) == 164, "reply extradata at 164");

    /* A tunnel travels on handles only; wrong offsets would wire nothing. */
    CHECK(offsetof(cz_mm_action_handle_t, connect_component_handle) == 12, "tunnel comp at 12");
    CHECK(offsetof(cz_mm_action_handle_t, connect_port_handle) == 16, "tunnel port at 16");
    CHECK(offsetof(cz_mm_action_port_t, port) == 12, "with-port action body at 12");

    /* Service identity: uppercase would make the firmware answer CLOSE. */
    CHECK(MM_FOURCC == 0x6d6d616cu, "MMAL service fourcc %08x", (unsigned)MM_FOURCC);
    CHECK(CZ_MMAL_MAGIC == 0x6c616d6du, "MMAL magic %08x", (unsigned)CZ_MMAL_MAGIC);
    CHECK(CZ_MMAL_VER == 15 && CZ_MMAL_MIN_VER == 10, "protocol versions 15/10");

    /* Nothing may exceed the published caps. */
    CHECK((unsigned)sizeof(cz_mm_msg_t) <= CZ_MMAL_MSG_MAX_SIZE, "message within cap");
    CHECK((unsigned)sizeof(((cz_mm_msg_t *)0)->u.port_info_reply) <= CZ_MMAL_MSG_MAX_PAYLOAD,
          "port info reply within the payload cap");
    CHECK((unsigned)sizeof(((cz_mm_msg_t *)0)->u.parameter_set) <= CZ_MMAL_MSG_MAX_PAYLOAD,
          "parameter set within the payload cap");
    CHECK(VC_SVC_MSG_MAX >= CZ_MMAL_MSG_MAX_SIZE,
          "receive buffer %u must hold a whole MMAL message (%u)",
          VC_SVC_MSG_MAX, CZ_MMAL_MSG_MAX_SIZE);

    /* Wire status -> our error space, including the unmapped fall-through. */
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_SUCCESS) == 0, "success maps to 0");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_ENOMEM) == -CZ_ENOMEM, "ENOMEM");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_ENOSPC) == -CZ_ENOSPC, "ENOSPC");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_EINVAL) == -CZ_EINVAL, "EINVAL");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_ENOSYS) == -CZ_ENOSYS, "ENOSYS");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_ENOENT) == -CZ_ENOENT, "ENOENT");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_ENOTREADY) == -CZ_EBUSY, "ENOTREADY -> busy");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_ECONFIG) == -CZ_EBUSY, "ECONFIG -> busy");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_EISCONN) == -CZ_EEXIST, "EISCONN -> exists");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_ENOTCONN) == -CZ_ENOTCONN, "ENOTCONN");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_EAGAIN) == -CZ_EAGAIN, "EAGAIN");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_EIO) == -CZ_EIO, "EIO falls through");
    CHECK(cz_mmal_status_to_err(CZ_MM_STATUS_EFAULT) == -CZ_EIO, "EFAULT falls through");

    /* Buffer conversions M3 uses; they make no RPC so they need no peer. */
    cz_mmal_buffer_t b = {
        .data_bus = 0xDA000000u, .alloc_size = 32768, .length = 4096, .offset = 128,
        .flags = CZ_MMAL_BH_FLAG_KEYFRAME | CZ_MMAL_BH_FLAG_FRAME_START,
        .pts = 90000, .dts = time_unknown(), .user_data = 0xBEEF,
    };
    cz_mm_buffer_header_t h;
    cz_mmal_buffer_fill_wire(&b, &h);
    CHECK(h.data == b.data_bus && h.alloc_size == b.alloc_size, "wire data/alloc_size");
    CHECK(h.length == b.length && h.offset == b.offset, "wire length/offset");
    CHECK(h.flags == b.flags, "wire flags %08x", h.flags);
    CHECK(h.pts == b.pts && h.dts == b.dts, "wire timestamps travel as i64");
    CHECK(h.user_data == b.user_data, "wire user_data");
    CHECK(h.next == 0 && h.cmd == 0, "fill leaves next/cmd empty");
    cz_mmal_buffer_t back;
    cz_mmal_buffer_parse_wire(&h, &back);
    CHECK(back.data_bus == b.data_bus && back.alloc_size == b.alloc_size &&
          back.length == b.length && back.offset == b.offset, "parse mirrors fill");
    CHECK(back.pts == b.pts && back.dts == b.dts && back.user_data == b.user_data &&
          back.flags == b.flags, "timestamps and flags round-trip");

    /* Pool inspector: NULL past the end is what `mmal status` relies on. */
    CHECK(cz_mmal_slot(CZ_MMAL_MAX_COMPONENTS) == NULL, "slot past the end is NULL");
    CHECK(pool_used() == 0, "component pool starts empty (%u)", pool_used());
}

/* -------------------------------------------------------- emulated host */
static void mm_emulated(void)
{
    /* Nothing may be opened and nothing may hang: every verb degrades. */
    shim_platform(CZ_PLATFORM_EMU);
    unsigned o0 = mock_open_seen(MM_FOURCC);
    CHECK(cz_mmal_init() == -CZ_ENODEV, "init on emulated returns ENODEV (%d)",
          cz_mmal_init());
    CHECK(!cz_mmal_is_open(), "no service on an emulated platform");
    CHECK(mock_open_seen(MM_FOURCC) == o0, "emulated platform sent no OPEN");
    CHECK(cz_mmal_version(NULL, NULL, NULL) == -CZ_ENODEV, "version degrades too (%d)",
          cz_mmal_version(NULL, NULL, NULL));
    CHECK(cz_mmal_deinit() == 0, "deinit without a service is clean");
    shim_platform(CZ_PLATFORM_HW);
}

/* ------------------------------------------- lazy open + GET_VERSION */
static void mm_open_version(void)
{
    shim_idle_hook = drive;
    /* The VCHIQ group leaves one oversized payload of its own in our TX stream
     * (its maximum-send guard).  Digest it while the MMAL worker is still
     * detached: that frame is not MMAL and must not be read as one.      */
    for (int i = 0; i < 8 && (u32)mock_z()->slave.tx_pos != mock_rx_pos(); i++)
        drive();
    CHECK((u32)mock_z()->slave.tx_pos == mock_rx_pos(),
          "the peer caught up with earlier traffic (tx %u rx %u)",
          (u32)mock_z()->slave.tx_pos, mock_rx_pos());
    mmock_attach();

    unsigned o0 = mock_open_seen(MM_FOURCC);
    CHECK(cz_mmal_init() == 0, "init opens the MMAL service");
    CHECK(mock_open_seen(MM_FOURCC) == o0 + 1, "exactly one OPEN on the wire (%u)",
          mock_open_seen(MM_FOURCC) - o0);
    /* The firmware only registers lowercase 'mmal' at version 15 min 10. */
    CHECK((u32)mock_last_fourcc() == MM_FOURCC, "OPEN fourcc %08x",
          (unsigned)mock_last_fourcc());
    CHECK(mock_last_open_version() == CZ_MMAL_VER, "OPEN version %d",
          (int)mock_last_open_version());
    CHECK(mock_last_open_version_min() == CZ_MMAL_MIN_VER, "OPEN version_min %d",
          (int)mock_last_open_version_min());
    CHECK(cz_mmal_is_open(), "service reported open");

    /* Idempotent: a second init must not touch the wire again. */
    unsigned before = mock_msgs_total();
    CHECK(cz_mmal_init() == 0 && cz_mmal_is_open(), "init is idempotent");
    drive();
    CHECK(mock_msgs_total() == before, "second init caused no traffic (%u)",
          mock_msgs_total() - before);

    u32 major = 0, minor = 0, minimum = 0;
    CHECK(cz_mmal_version(&major, &minor, &minimum) == 0, "GET_VERSION answered");
    CHECK(major == 15 && minor == 1 && minimum == 10, "version %u.%u min %u",
          major, minor, minimum);
    CHECK(mmock_type_count(CZ_MM_MSG_GET_VERSION) == 1, "one version request (%u)",
          mmock_type_count(CZ_MM_MSG_GET_VERSION));
    CHECK(cz_mmal_version(NULL, NULL, NULL) == 0, "version with NULL outputs works");
    CHECK(mmock_type_count(CZ_MM_MSG_GET_VERSION) == 2, "version asked again");
    CHECK(mmock_bad_magic() == 0 && mmock_short_frames() == 0, "no broken frames seen");
    CHECK(mock_reply_send_errors() == 0, "worker replies all posted");
}

/* ------------------------------------------------- components + ports */
static void mm_check_distinct(const u32 *h, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        for (unsigned j = i + 1; j < n; j++)
            CHECK(h[i] != h[j], "handles %u and %u collide (0x%x)", i, j, (unsigned)h[i]);
    for (unsigned i = 0; i < n; i++)
        CHECK(h[i] != 0, "handle %u must never be zero", i);
}

/* Creation and counts first, then bounds, cached values and the verbs: each
 * block stays short enough to read as one contract.                      */
static void mm_create_pair(void)
{
    unsigned used0 = pool_used();

    /* Guards come before any wire traffic. */
    char longname[40];
    memset(longname, 'v', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    cz_mmal_component_t *tmp = NULL;
    CHECK(cz_mmal_component_create(longname, &tmp) == -CZ_EINVAL,
          "a name over the component slot is refused");
    CHECK(cz_mmal_component_create("vc.ril.isp", NULL) == -CZ_EINVAL, "NULL out refused");
    CHECK(cz_mmal_component_destroy(NULL) == -CZ_EINVAL, "destroy(NULL)");
    CHECK(port_of(NULL, CZ_MMAL_PORT_OUTPUT, 0) == NULL, "port(NULL)");

    CHECK(cz_mmal_component_create("vc.ril.video_decode", &dec) == 0, "video_decode created");
    CHECK(dec && dec->in_use && strcmp(dec->name, "vc.ril.video_decode") == 0, "slot holds name");
    CHECK(dec->handle == mmock_comp_handle_by_name("vc.ril.video_decode"),
          "component handle 0x%x matches the worker's", (unsigned)dec->handle);
    CHECK(dec->handle != 0, "handle is non-zero");
    CHECK(dec->inputs == 1 && dec->outputs == 1 && dec->clocks == 0,
          "decode ports in %u out %u clock %u", dec->inputs, dec->outputs, dec->clocks);

    CHECK(cz_mmal_component_create("vc.ril.isp", &isp) == 0, "isp created");
    CHECK(isp->handle != dec->handle, "components get distinct handles");
    CHECK(isp->inputs == 1 && isp->outputs == 2 && isp->clocks == 0,
          "isp ports in %u out %u clock %u", isp->inputs, isp->outputs, isp->clocks);
    CHECK(pool_used() == used0 + 2, "two pool slots claimed (%u)", pool_used() - used0);

}

static void mm_port_registry(void)
{
    /* Accessor bounds: past a reported count or past the array is NULL. */
    cz_mmal_port_t *ctl = port_of(dec, CZ_MMAL_PORT_CONTROL, 0);
    cz_mmal_port_t *din = port_of(dec, CZ_MMAL_PORT_INPUT, 0);
    cz_mmal_port_t *dout = port_of(dec, CZ_MMAL_PORT_OUTPUT, 0);
    CHECK(ctl && ctl->type == CZ_MMAL_PORT_CONTROL && ctl->index == 0, "control port indexed");
    CHECK(port_of(dec, CZ_MMAL_PORT_CONTROL, 1) == NULL, "one control port only");
    CHECK(din && dout, "decode in/out exist");
    CHECK(port_of(dec, CZ_MMAL_PORT_OUTPUT, 1) == NULL, "decode has one output");
    CHECK(port_of(dec, CZ_MMAL_PORT_CLOCK, 0) == NULL, "decode reports no clocks");
    CHECK(port_of(dec, CZ_MMAL_PORT_INPUT, CZ_MMAL_MAX_PORTS) == NULL, "index cap enforced");
    CHECK(port_of(isp, CZ_MMAL_PORT_OUTPUT, 1) != NULL, "isp second output exists");
    CHECK(port_of(isp, CZ_MMAL_PORT_OUTPUT, 2) == NULL, "isp has two outputs");
    CHECK(din->component == dec && dout->component == dec, "ports know their component");

    /* The worker mints distinct handles for every queried port. */
    u32 hs[6] = { ctl->handle, din->handle, dout->handle, isp->control.handle,
                  isp->input[0].handle, isp->output[0].handle };
    mm_check_distinct(hs, 6);
    CHECK(dout->handle == mmock_port_handle(dec->handle, CZ_MMAL_PORT_OUTPUT, 0),
          "client port handle equals the worker's registry");

}

static void mm_cached_values(void)
{
    cz_mmal_port_t *dout = port_of(dec, CZ_MMAL_PORT_OUTPUT, 0);
    cz_mmal_port_t *ctl = port_of(dec, CZ_MMAL_PORT_CONTROL, 0);
    cz_mmal_port_t *din = port_of(dec, CZ_MMAL_PORT_INPUT, 0);

    /* port_info_get cached what firmware reported. */
    CHECK(dout->buffer_num_min == B_NUM_MIN && dout->buffer_size_min == B_SIZE_MIN,
          "output minimums %u x %u", dout->buffer_num_min, dout->buffer_size_min);
    CHECK(dout->buffer_alignment_min == B_ALIGN_MIN, "alignment minimum %u",
          dout->buffer_alignment_min);
    CHECK(dout->buffer_num_recommended == B_NUM_REC &&
          dout->buffer_size_recommended == B_SIZE_REC, "recommendation %u x %u",
          dout->buffer_num_recommended, dout->buffer_size_recommended);
    CHECK(dout->buffer_num == B_NUM_REC && dout->buffer_size == B_SIZE_REC,
          "a fresh port runs at its recommendation (%u x %u)", dout->buffer_num,
          dout->buffer_size);
    CHECK(dout->fmt_type == CZ_MMAL_ES_VIDEO, "decode output is a video stream (%u)",
          dout->fmt_type);
    CHECK(dout->encoding == CZ_MMAL_ENC_H264, "decode output encoding %08x", dout->encoding);
    CHECK(dout->flags == CZ_MMAL_ES_FLAG_FRAMED, "framed flag %08x", dout->flags);
    CHECK(dout->es.video.width == 1920 && dout->es.video.height == 1080,
          "decoded geometry %dx%d", dout->es.video.width, dout->es.video.height);
    CHECK(dout->es.video.crop.x == 0 && dout->es.video.crop.y == 0 &&
          dout->es.video.crop.width == 1920 && dout->es.video.crop.height == 1080,
          "crop covers the whole frame");
    CHECK(dout->es.video.frame_rate.numerator == 30 && dout->es.video.frame_rate.denominator == 1,
          "frame rate 30/1");
    unsigned xlen = 0;
    const u8 *pat = mmock_extradata_pattern(&xlen);
    CHECK(dout->extradata_size == xlen && xlen > 0, "extradata size %u", dout->extradata_size);
    CHECK(memcmp(dout->extradata, pat, xlen) == 0, "SPS/PPS extradata came back intact");
    CHECK(!dout->enabled, "a new port is not enabled yet");
    CHECK(ctl->fmt_type == CZ_MMAL_ES_CONTROL, "control port reports a control stream (%u)",
          ctl->fmt_type);
    CHECK(din->encoding == CZ_MMAL_ENC_OPAQUE, "input starts opaque %08x", din->encoding);
    CHECK(isp->output[0].encoding == CZ_MMAL_ENC_RGB565_ISP, "isp output packing %08x",
          isp->output[0].encoding);
    CHECK(port_of(isp, CZ_MMAL_PORT_OUTPUT, 1)->handle != isp->output[0].handle,
          "the two isp outputs get different handles");

}

static void mm_comp_verbs(void)
{
    /* Component enable/disable are the simple verbs. */
    unsigned e0 = mmock_type_count(CZ_MM_MSG_COMPONENT_ENABLE);
    unsigned d0 = mmock_type_count(CZ_MM_MSG_COMPONENT_DISABLE);
    CHECK(cz_mmal_component_enable(dec) == 0 && dec->enabled, "component enabled");
    CHECK(mmock_type_count(CZ_MM_MSG_COMPONENT_ENABLE) == e0 + 1, "one ENABLE frame");
    CHECK(cz_mmal_component_disable(dec) == 0 && !dec->enabled, "component disabled");
    CHECK(mmock_type_count(CZ_MM_MSG_COMPONENT_DISABLE) == d0 + 1, "one DISABLE frame");
    CHECK(mmock_unhandled() == 0, "worker answered every verb (%u unhandled)",
          mmock_unhandled());
}

static void mm_components(void)
{
    mm_create_pair();
    mm_port_registry();
    mm_cached_values();
    mm_comp_verbs();
}

/* ------------------------------------------------ port paths and verbs */
static void mm_enable_disable(void)
{
    cz_mmal_port_t *iin = port_of(isp, CZ_MMAL_PORT_INPUT, 0);
    cz_mmal_port_t *dout = port_of(dec, CZ_MMAL_PORT_OUTPUT, 0);

    /* ENABLE / DISABLE travel in the with-port frame.  The client only flips
     * its cache once firmware agrees, so both requests carry is_enabled=0:
     * ENABLE has not been honoured yet, DISABLE is cleared beforehand.     */
    CHECK(!iin->enabled, "a new input starts disabled");
    unsigned e0 = mmock_action_count(CZ_MM_ACTION_ENABLE);
    int r = cz_mmal_port_enable(iin);
    CHECK(r == 0 && iin->enabled, "isp input enabled (%d)", r);
    CHECK(mmock_action_count(CZ_MM_ACTION_ENABLE) == e0 + 1, "one ENABLE frame on the wire");
    CHECK(mmock_last_action() == CZ_MM_ACTION_ENABLE, "worker saw an ENABLE action");
    CHECK(mmock_last_action_comp() == isp->handle, "ENABLE addressed the isp component");
    CHECK(mmock_last_action_port() == iin->handle, "ENABLE carried the input handle");
    const cz_mm_port_t *w = mmock_last_action_wire();
    CHECK(w != NULL, "with-port frame recorded");
    if (w) {
        CHECK(w->type == CZ_MMAL_PORT_INPUT && w->index == 0, "action body type %u idx %u",
              w->type, w->index);
        CHECK(w->is_enabled == 0, "ENABLE is asked before the cache flips");
        CHECK(w->buffer_num >= w->buffer_num_min && w->buffer_size >= w->buffer_size_min,
              "action pool respects the minimums");
    }

    unsigned d0 = mmock_action_count(CZ_MM_ACTION_DISABLE);
    CHECK(cz_mmal_port_disable(iin) == 0 && !iin->enabled, "isp input disabled");
    CHECK(mmock_action_count(CZ_MM_ACTION_DISABLE) == d0 + 1, "one DISABLE frame");
    w = mmock_last_action_wire();
    CHECK(w && w->is_enabled == 0, "DISABLE says the port is down already");

    /* Verbs for a port that is where we want it cost nothing on the wire -
     * this is what keeps idle paths quiet.                               */
    unsigned acts0 = mmock_type_count(CZ_MM_MSG_PORT_ACTION);
    int m0 = (int)mock_msgs_total();
    CHECK(cz_mmal_port_disable(iin) == 0, "disable of a disabled port is a no-op");
    drive();
    CHECK(mmock_type_count(CZ_MM_MSG_PORT_ACTION) == acts0 && (int)mock_msgs_total() == m0,
          "no traffic for the no-op (%u actions, %d msgs)",
          mmock_type_count(CZ_MM_MSG_PORT_ACTION) - acts0, (int)mock_msgs_total() - m0);

    /* Bring the input back up: the tunnel teardown later has to disable it. */
    CHECK(cz_mmal_port_enable(iin) == 0 && iin->enabled, "input re-enabled");
    /* And enable the decode output we are about to wire. */
    CHECK(cz_mmal_port_enable(dout) == 0 && dout->enabled, "decode output enabled");
    CHECK(dout->buffer_num >= B_NUM_MIN, "output still reports its pool (%u)", dout->buffer_num);

}

static void mm_info_set_path(void)
{
    cz_mmal_port_t *io0 = port_of(isp, CZ_MMAL_PORT_OUTPUT, 0);

    /* PORT_INFO_SET pushes the cached values; the worker stores exactly what
     * arrived and answers with a full port info reply.                    */
    static const u8 pat[5] = { 0xC0, 0xFE, 0xE0, 0x05, 0xAA };
    io0->buffer_num = 8;
    io0->buffer_size = 6144;
    io0->es.video.width = 640;
    io0->es.video.height = 480;
    memcpy(io0->extradata, pat, sizeof pat);
    io0->extradata_size = sizeof pat;
    unsigned s0 = mmock_set_count();
    CHECK(cz_mmal_port_info_set(io0) == 0, "PORT_INFO_SET answered");
    CHECK(mmock_set_count() == s0 + 1, "worker recorded one set frame");
    const cz_mm_port_info_set_t *s = mmock_last_set();
    CHECK(s != NULL, "set request kept");
    if (s) {
        CHECK(s->component_handle == isp->handle && s->port_type == CZ_MMAL_PORT_OUTPUT &&
              s->port_index == 0, "set aimed at isp output 0");
        CHECK(s->port.buffer_num == 8 && s->port.buffer_size == 6144,
              "pushed pool %u x %u", s->port.buffer_num, s->port.buffer_size);
        CHECK(s->port.type == io0->type && s->port.index == 0, "wire body describes the port");
        CHECK(s->format.encoding == CZ_MMAL_ENC_RGB565_ISP, "pushed packing %08x",
              s->format.encoding);
        CHECK(s->es.video.width == 640 && s->es.video.height == 480, "pushed geometry %ux%u",
              s->es.video.width, s->es.video.height);
        CHECK(s->format.extradata_size == sizeof pat, "extradata length %u",
              s->format.extradata_size);
        CHECK(memcmp(s->extradata, pat, sizeof pat) == 0, "extradata bytes copied verbatim");
    }
    /* A set does not change enable state, and reading back echoes it. */
    CHECK(cz_mmal_port_info_get(io0) == 0, "read back after a set");
    CHECK(io0->buffer_num == 8 && io0->buffer_size == 6144, "pool echo %u x %u",
          io0->buffer_num, io0->buffer_size);
    CHECK(io0->es.video.width == 640 && io0->es.video.height == 480, "geometry echo");
    CHECK(io0->extradata_size == sizeof pat && memcmp(io0->extradata, pat, sizeof pat) == 0,
          "extradata round-trip intact");
    CHECK(!io0->enabled, "a set never switches a port on");

}

static void mm_param_path(void)
{
    cz_mmal_port_t *io0 = port_of(isp, CZ_MMAL_PORT_OUTPUT, 0);

    /* Parameters: the wire size counts id and size, so parsing must undo it. */
    u32 v[2] = { 0x1234abcdu, 0x0000c0deu };
    static u8 oversize[CZ_MMAL_PARAM_SPACE_U32 * sizeof(u32) + 4];
    unsigned ps0 = mmock_param_set_count();
    CHECK(cz_mmal_port_parameter_set(io0, 0x700a1u, v, sizeof v) == 0, "parameter set answered");
    CHECK(mmock_param_set_count() == ps0 + 1, "worker saw one parameter set");
    int rs = cz_mmal_port_parameter_set(io0, 0x700a2u, oversize, sizeof oversize);
    CHECK(rs == -CZ_EINVAL, "oversized parameter value refused (%d)", rs);
    CHECK(mmock_param_set_count() == ps0 + 1, "the rejected value never hit the wire");

    u32 got[2] = { 0, 0 };
    u32 len = 8;
    CHECK(cz_mmal_port_parameter_get(io0, 0x700a3u, got, &len) == 0, "parameter get answered");
    CHECK(len == 8, "returned size excludes id+size (%u)", len);
    CHECK(got[0] == 0xf00dfeedu && got[1] == 8u, "payload parsed %08x/%08x", got[0], got[1]);
    CHECK(cz_mmal_port_parameter_get(io0, 0x700a3u, got, NULL) == -CZ_EINVAL, "NULL size refused");
    CHECK(mmock_unhandled() == 0, "every verb we send is modelled (%u)", mmock_unhandled());
}

static void mm_port_paths(void)
{
    mm_enable_disable();
    mm_info_set_path();
    mm_param_path();
}

/* --------------------------------------------------- buffer posting  */
static void mm_buffers(void)
{
    cz_mmal_port_t *out = port_of(dec, CZ_MMAL_PORT_OUTPUT, 0);
    u8 bytes[CZ_MMAL_SHORT_DATA];
    for (unsigned i = 0; i < sizeof bytes; i++)
        bytes[i] = (u8)(0x10 + i);

    unsigned before = mmock_buffer_post_count();
    int m0 = (int)mock_msgs_total();
    CHECK(cz_mmal_port_post_short(out, bytes, sizeof bytes) == 0, "short post ok");
    drive();
    CHECK(mmock_buffer_post_count() == before + 1, "one frame arrived (%u)",
          mmock_buffer_post_count() - before);
    CHECK(mmock_buffer_post_comp() == dec->handle, "post names component 0x%x",
          (unsigned)mmock_buffer_post_comp());
    CHECK(mmock_buffer_post_port() == out->handle, "post names port 0x%x",
          (unsigned)mmock_buffer_post_port());
    CHECK(mmock_buffer_payload_in_msg() == sizeof bytes, "payload %u in message",
          mmock_buffer_payload_in_msg());
    CHECK(mmock_buffer_length() == sizeof bytes, "header length matches (%u)",
          mmock_buffer_length());
    const u8 *got = mmock_buffer_short_data();
    CHECK(got && memcmp(got, bytes, sizeof bytes) == 0, "payload bytes travel intact");
    /* Nothing is answered: buffers come back filled, not as a reply.     */
    CHECK((int)mock_msgs_total() == m0 + 1, "the post was the only traffic (%d)",
          (int)mock_msgs_total() - m0);

    /* A post over the short-data cap is refused before any traffic.     */
    int m1 = (int)mock_msgs_total();
    CHECK(cz_mmal_port_post_short(out, bytes, CZ_MMAL_SHORT_DATA + 1) == -CZ_EINVAL,
          "over-cap post refused (%d)", cz_mmal_port_post_short(out, bytes, CZ_MMAL_SHORT_DATA + 1));
    CHECK((int)mock_msgs_total() == m1, "over-cap post sent nothing (%d)",
          (int)mock_msgs_total() - m1);

    /* Posting against a destroyed component fails cleanly too.          */
    cz_mmal_component_t *tmp = NULL;
    CHECK(cz_mmal_component_create("null_sink", &tmp) == 0, "temp sink for posting");
    cz_mmal_port_t *tin = port_of(tmp, CZ_MMAL_PORT_INPUT, 0);
    CHECK(tin && cz_mmal_port_post_short(tin, bytes, 8) == 0, "sink accepts a short post");
    drive();
    CHECK(cz_mmal_component_destroy(tmp) == 0, "temp sink destroyed");
    int m2 = (int)mock_msgs_total();
    CHECK(cz_mmal_port_post_short(tin, bytes, 8) == -CZ_EINVAL, "post after destroy refused (%d)",
          cz_mmal_port_post_short(tin, bytes, 8));
    CHECK((int)mock_msgs_total() == m2, "the refused post sent nothing (%d)",
          (int)mock_msgs_total() - m2);
}

/* ------------------------------------------------- GPU-internal tunnel */
static void mm_tunnel(void)
{
    cz_mmal_port_t *dout = port_of(dec, CZ_MMAL_PORT_OUTPUT, 0);
    cz_mmal_port_t *iin = port_of(isp, CZ_MMAL_PORT_INPUT, 0);

    CHECK(!dout->peer_component && !dout->peer_port, "no tunnel before connect");
    /* A tunnel is output -> input; anything else is refused before traffic. */
    CHECK(cz_mmal_port_connect(iin, dout) == -CZ_EINVAL, "reversed port order refused (%d)",
          cz_mmal_port_connect(iin, dout));
    CHECK(cz_mmal_port_connect(NULL, iin) == -CZ_EINVAL, "NULL ports refused");
    int m0 = (int)mock_msgs_total();
    drive();
    CHECK((int)mock_msgs_total() == m0, "the refusals sent nothing (%d)",
          (int)mock_msgs_total() - m0);

    unsigned s0 = mmock_set_count();
    unsigned c0 = mmock_action_count(CZ_MM_ACTION_CONNECT);
    CHECK(cz_mmal_port_connect(dout, iin) == 0, "decode out 0 -> isp in 0 wired");
    CHECK(mmock_action_count(CZ_MM_ACTION_CONNECT) == c0 + 1, "exactly one CONNECT frame (%u)",
          mmock_action_count(CZ_MM_ACTION_CONNECT) - c0);
    CHECK(mmock_last_action() == CZ_MM_ACTION_CONNECT, "worker recorded a CONNECT action");
    CHECK(mmock_last_action_comp() == dec->handle, "CONNECT came from the decode component");
    CHECK(mmock_last_action_port() == dout->handle, "CONNECT carried the decode output handle");
    CHECK(mmock_last_action_peer_comp() == isp->handle, "CONNECT names the isp component");
    CHECK(mmock_last_action_peer_port() == iin->handle, "CONNECT names the isp input port");

    /* The reference order: copy the format onto the destination first, then
     * CONNECT.  Check what actually arrived against the client cache.     */
    CHECK(mmock_set_count() > s0, "the format was pushed to the destination first");
    const cz_mm_port_info_set_t *s = mmock_last_set();
    CHECK(s && s->component_handle == isp->handle && s->port_type == CZ_MMAL_PORT_INPUT &&
          s->port_index == 0, "push targeted isp input 0");
    if (s) {
        CHECK(s->format.encoding == iin->encoding, "pushed encoding matches the cache (%08x)",
              s->format.encoding);
        CHECK(s->es.video.width == iin->es.video.width &&
              s->es.video.height == iin->es.video.height, "pushed geometry matches the cache");
        CHECK(s->format.extradata_size == iin->extradata_size, "extradata length consistent");
        CHECK(memcmp(s->extradata, iin->extradata, CZ_MMAL_EXTRADATA_MAX) == 0,
              "extradata bytes travelled verbatim");
    }

    /* Geometry and stream type landed on the destination and survived the
     * worker's echo, which is what a real isp would be configured from.   */
    CHECK(iin->encoding == CZ_MMAL_ENC_H264, "isp input now carries %08x", iin->encoding);
    CHECK(iin->es.video.width == 1920 && iin->es.video.height == 1080,
          "tunnel geometry %ux%u", iin->es.video.width, iin->es.video.height);
    CHECK(iin->es.video.crop.width == 1920 && iin->es.video.crop.height == 1080,
          "crop followed the tunnel");
    CHECK(iin->es.video.frame_rate.numerator == 30, "frame rate followed the tunnel (%d)",
          iin->es.video.frame_rate.numerator);

    /* Both ends remember the partner - that is what stops double wiring. */
    CHECK(dout->peer_component == isp->handle && dout->peer_port == iin->handle,
          "output remembers the isp");
    CHECK(iin->peer_component == dec->handle && iin->peer_port == dout->handle,
          "input remembers the decode");

    /* Teardown order: disable the source port, then DISCONNECT on handles
     * naming the previous partner.                                       */
    unsigned dis0 = mmock_action_count(CZ_MM_ACTION_DISCONNECT);
    unsigned ena0 = mmock_action_count(CZ_MM_ACTION_DISABLE);
    CHECK(dout->enabled, "the wired output is enabled for traffic");
    CHECK(cz_mmal_port_disconnect(dout) == 0, "tunnel disconnected");
    CHECK(mmock_action_count(CZ_MM_ACTION_DISCONNECT) == dis0 + 1, "one DISCONNECT frame");
    CHECK(mmock_last_action() == CZ_MM_ACTION_DISCONNECT, "worker recorded a DISCONNECT");
    CHECK(mmock_last_action_peer_comp() == isp->handle &&
          mmock_last_action_peer_port() == iin->handle,
          "DISCONNECT names the partner it had");
    CHECK(mmock_action_count(CZ_MM_ACTION_DISABLE) > ena0, "disabled before disconnecting");
    CHECK(!dout->peer_component && !dout->peer_port, "output forgot the tunnel");
    CHECK(!dout->enabled, "output cache agrees with the worker after the refresh");
    /* Both sides forget the tunnel: the driver clears the partner's handles
     * as well, so no stale bookkeeping survives a disconnect.            */
    CHECK(iin->peer_component == 0 && iin->peer_port == 0,
          "input forgot the tunnel too (comp %u port %u)",
          iin->peer_component, iin->peer_port);
    CHECK(!iin->enabled, "input marked disabled along with the tunnel");

    /* Disconnecting an already-free port sends no new action at all. */
    unsigned acts0 = mmock_type_count(CZ_MM_MSG_PORT_ACTION);
    CHECK(cz_mmal_port_disconnect(dout) == 0, "second disconnect succeeds");
    drive();
    CHECK(mmock_type_count(CZ_MM_MSG_PORT_ACTION) == acts0, "no extra action for a free port (%u)",
          mmock_type_count(CZ_MM_MSG_PORT_ACTION) - acts0);
}

/* ------------------------------------------- failure statuses from VPU */
static void mm_error_status(void)
{
    unsigned used0 = pool_used();
    unsigned dst0 = mmock_type_count(CZ_MM_MSG_COMPONENT_DESTROY);
    unsigned ncomp0 = mmock_comp_count();
    unsigned f0 = mmock_fail_applied();

    /* One EINVAL: it maps into our error space and the pool slot comes back
     * without a spurious DESTROY for a handle that was never handed out.   */
    mmock_fail_next(CZ_MM_STATUS_EINVAL);
    cz_mmal_component_t *ren = NULL;
    int r = cz_mmal_component_create("vc.ril.video_render", &ren);
    CHECK(r == -CZ_EINVAL, "firmware EINVAL -> -CZ_EINVAL (%d)", r);
    CHECK(ren == NULL, "nothing handed out on a failed create");
    CHECK(mmock_fail_applied() == f0 + 1, "knob fired exactly once (%u)",
          mmock_fail_applied() - f0);
    CHECK(mmock_fail_last_type() == CZ_MM_MSG_COMPONENT_CREATE, "knob hit COMPONENT_CREATE (%u)",
          mmock_fail_last_type());
    CHECK(mmock_comp_count() == ncomp0, "the worker created nothing (%u)",
          mmock_comp_count() - ncomp0);
    CHECK(pool_used() == used0, "pool slot released after the failure (%u vs %u)",
          pool_used(), used0);
    CHECK(mmock_type_count(CZ_MM_MSG_COMPONENT_DESTROY) == dst0,
          "no DESTROY for a zero handle (%u)", mmock_type_count(CZ_MM_MSG_COMPONENT_DESTROY) - dst0);

    /* Same request now succeeds: nothing is stuck and the retry is repeatable. */
    CHECK(cz_mmal_component_create("vc.ril.video_render", &ren) == 0, "retry after EINVAL works");
    CHECK(ren && ren->in_use && ren->handle != 0 && ren->handle != dec->handle,
          "fresh handle 0x%x on retry", ren ? (unsigned)ren->handle : 0u);
    CHECK(pool_used() == used0 + 1, "slot claimed again (%u)", pool_used());

    /* ENOENT on a port verb must not clobber the cached requirements. */
    cz_mmal_port_t *io1 = port_of(isp, CZ_MMAL_PORT_OUTPUT, 1);
    u32 w0 = io1->es.video.width, n0 = io1->buffer_num, h0 = io1->handle;
    mmock_fail_next(CZ_MM_STATUS_ENOENT);
    int r2 = cz_mmal_port_refresh(io1);
    CHECK(r2 == -CZ_ENOENT, "ENOENT -> -CZ_ENOENT (%d)", r2);
    CHECK(io1->es.video.width == w0 && io1->buffer_num == n0 && io1->handle == h0,
          "a failed read leaves the cache alone");
    CHECK(cz_mmal_port_refresh(io1) == 0, "the very same port answers next time");
    CHECK(io1->handle == h0 && io1->buffer_num == B_NUM_REC, "cache recovered (%u x %u)",
          io1->buffer_num, io1->buffer_size);

    /* A refused action keeps the port disabled - the client only flips its
     * cache after firmware says yes.                                      */
    cz_mmal_port_t *din = port_of(dec, CZ_MMAL_PORT_INPUT, 0);
    unsigned e0 = mmock_action_count(CZ_MM_ACTION_ENABLE);
    mmock_fail_next(CZ_MM_STATUS_ENOSPC);
    int r3 = cz_mmal_port_enable(din);
    CHECK(r3 == -CZ_ENOSPC, "ENOSPC on an action maps (%d)", r3);
    CHECK(!din->enabled, "refused ENABLE leaves the port disabled");
    CHECK(mmock_action_count(CZ_MM_ACTION_ENABLE) == e0 + 1, "the action still went out");
    CHECK(cz_mmal_port_enable(din) == 0 && din->enabled, "retry enables it");

    CHECK(cz_mmal_component_destroy(ren) == 0, "render destroyed after the recovery");
    CHECK(pool_used() == used0, "pool back to the pipeline count (%u)", pool_used());
}

/* -------------------------------- unsolicited / stale frames ahead of a reply */
static void mm_unsolicited(void)
{
    unsigned inj0 = mmock_injected_frames();

    /* An EVENT_TO_HOST frame and a late reply with a dead context are put in
     * front of the real answer: the client must drain both and still match. */
    u32 major = 999, minor = 999, minimum = 999;
    mmock_inject_unsolicited();
    CHECK(cz_mmal_version(&major, &minor, &minimum) == 0, "version still answered");
    CHECK(major == 15 && minor == 1 && minimum == 10,
          "junk was skipped, not matched (%u.%u min %u)", major, minor, minimum);

    cz_mmal_port_t *dout = port_of(dec, CZ_MMAL_PORT_OUTPUT, 0);
    u32 h0 = dout->handle;
    mmock_inject_unsolicited();
    CHECK(cz_mmal_port_refresh(dout) == 0, "port info also succeeds past the junk");
    CHECK(dout->handle == h0 && dout->buffer_num == B_NUM_REC &&
          dout->es.video.width == 1920, "the real reply was used, not the junk");

    CHECK(mmock_injected_frames() == inj0 + 4, "two junk frames per armed request (%u)",
          mmock_injected_frames() - inj0);
    CHECK(mock_reply_send_errors() == 0, "no frame was lost on a stalled queue");
}

/* ------------------------------------------------------- bounded timeout */
static void mm_timeout(void)
{
    /* With no worker at all the client waits its own sync window and gives up:
     * it must return in bounded time instead of hanging the suite.        */
    unsigned d0 = mock_data_count();
    mmock_detach();
    shim_idle_hook = NULL;              /* nothing drives the peer here     */
    u64 t0 = cz_time_ms();
    int r = cz_mmal_version(NULL, NULL, NULL);
    long dt = (long)(cz_time_ms() - t0);
    CHECK(r == -CZ_ETIMEDOUT, "silence gives ETIMEDOUT (%d)", r);
    CHECK(dt < 4000, "timeout stayed bounded (%ld ms)", dt);
    CHECK(dt >= 2000, "it really waited the 3 s sync window (%ld ms)", dt);

    /* The request we published still has to leave the transport: consume it
     * now that nothing answers it, then bring the worker back.            */
    shim_idle_hook = drive;
    drive();
    CHECK(mock_data_count() > d0, "the request went out and was consumed (%u)",
          mock_data_count() - d0);
    mmock_attach();
    u32 major = 0, minor = 0, minimum = 0;
    CHECK(cz_mmal_version(&major, &minor, &minimum) == 0, "client recovers after a timeout");
    CHECK(major == 15, "version still parses (%u)", major);
}

/* --------------------------------- clean teardown and repeatability */
static void mm_probe_round(int round)
{
    u32 major = 0, minor = 0, minimum = 0;
    CHECK(cz_mmal_version(&major, &minor, &minimum) == 0, "round %d: version", round);
    cz_mmal_component_t *a = NULL, *b = NULL;
    CHECK(cz_mmal_component_create("vc.ril.video_decode", &a) == 0, "round %d: decode", round);
    CHECK(a && a->inputs == 1 && a->outputs == 1 && a->clocks == 0, "round %d: decode ports",
          round);
    CHECK(cz_mmal_component_create("vc.ril.isp", &b) == 0, "round %d: isp", round);
    CHECK(b && b->inputs == 1 && b->outputs == 2, "round %d: isp ports", round);
    CHECK(a->handle != b->handle, "round %d: distinct component handles", round);

    cz_mmal_port_t *ao = port_of(a, CZ_MMAL_PORT_OUTPUT, 0);
    cz_mmal_port_t *bi = port_of(b, CZ_MMAL_PORT_INPUT, 0);
    CHECK(ao && bi, "round %d: ports resolve", round);
    CHECK(ao->es.video.width == 1920 && ao->encoding == CZ_MMAL_ENC_H264,
          "round %d: port_info_get cached the geometry", round);
    unsigned c0 = mmock_action_count(CZ_MM_ACTION_CONNECT);
    CHECK(cz_mmal_port_connect(ao, bi) == 0, "round %d: tunnel wired", round);
    CHECK(mmock_action_count(CZ_MM_ACTION_CONNECT) == c0 + 1, "round %d: one CONNECT (%u)",
          round, mmock_action_count(CZ_MM_ACTION_CONNECT) - c0);
    CHECK(mmock_last_action_peer_port() == bi->handle, "round %d: CONNECT names the target",
          round);
    CHECK(ao->peer_component == b->handle && bi->peer_component == a->handle,
          "round %d: both sides remember the tunnel", round);
    CHECK(cz_mmal_port_disconnect(ao) == 0, "round %d: tunnel torn down", round);
    CHECK(!ao->peer_component && !ao->peer_port &&
          !bi->peer_component && !bi->peer_port,
          "round %d: both sides forget the tunnel entirely", round);
    CHECK(cz_mmal_component_destroy(a) == 0 && !a->in_use, "round %d: decode destroyed", round);
    CHECK(cz_mmal_component_destroy(b) == 0 && !b->in_use, "round %d: isp destroyed", round);
}

static void mm_teardown_repeat(void)
{
    /* A live pipeline owns the service: deinit must not tear it away. */
    int r = cz_mmal_deinit();
    CHECK(r == -CZ_EBUSY, "deinit is refused while components live (%d)", r);
    CHECK(cz_mmal_is_open(), "service stays open for its owner");

    int di = slot_of(dec), ii = slot_of(isp);
    unsigned dst0 = mmock_type_count(CZ_MM_MSG_COMPONENT_DESTROY);
    CHECK(cz_mmal_component_destroy(dec) == 0, "video_decode destroyed");
    dec = NULL;
    CHECK(cz_mmal_component_destroy(isp) == 0, "isp destroyed");
    isp = NULL;
    CHECK(mmock_type_count(CZ_MM_MSG_COMPONENT_DESTROY) == dst0 + 2, "two DESTROY frames (%u)",
          mmock_type_count(CZ_MM_MSG_COMPONENT_DESTROY) - dst0);
    CHECK(cz_mmal_slot(di) && !cz_mmal_slot(di)->in_use, "pool slot %d free again", di);
    CHECK(cz_mmal_slot(ii) && !cz_mmal_slot(ii)->in_use, "pool slot %d free again", ii);
    CHECK(cz_mmal_slot(di)->handle == 0 && cz_mmal_slot(ii)->handle == 0,
          "slots wiped: no stale handle behind");
    CHECK(pool_used() == 0, "no component left in the pool (%u)", pool_used());
    CHECK(cz_mmal_component_destroy(cz_mmal_slot(di)) == -CZ_EINVAL,
          "destroying a free slot is refused");
    CHECK(port_of(cz_mmal_slot(ii), CZ_MMAL_PORT_OUTPUT, 0) == NULL,
          "a freed slot resolves to no ports");

    unsigned c0 = mock_close_from_arm();
    CHECK(cz_mmal_deinit() == 0, "deinit closes the service");
    CHECK(mock_close_from_arm() == c0 + 1, "exactly one CLOSE from us (%u)",
          mock_close_from_arm() - c0);
    CHECK(!cz_mmal_is_open(), "closed is reported");
    unsigned c1 = mock_close_from_arm();
    CHECK(cz_mmal_deinit() == 0 && mock_close_from_arm() == c1, "a second deinit sends nothing");

    /* Re-open lazily and run the whole probe twice more: every round reopens
     * the service, mints fresh handles and leaves the pool empty.          */
    for (int round = 2; round <= 3; round++) {
        unsigned o0 = mock_open_seen(MM_FOURCC);
        CHECK(cz_mmal_init() == 0, "round %d re-opens the service", round);
        CHECK(mock_open_seen(MM_FOURCC) == o0 + 1, "round %d sent one OPEN (%u)",
              round, mock_open_seen(MM_FOURCC) - o0);
        CHECK(cz_mmal_is_open(), "round %d reports open", round);
        mm_probe_round(round);
        CHECK(pool_used() == 0, "round %d leaves no component (%u)", round, pool_used());
        unsigned cx = mock_close_from_arm();
        CHECK(cz_mmal_deinit() == 0, "round %d closes cleanly", round);
        CHECK(mock_close_from_arm() == cx + 1, "round %d one CLOSE (%u)",
              round, mock_close_from_arm() - cx);
        CHECK(!cz_mmal_is_open(), "round %d reports closed", round);
    }

    /* Integrity across the whole MMAL run. */
    CHECK(mmock_bad_magic() == 0 && mmock_short_frames() == 0, "no malformed frames ever");
    CHECK(mmock_unhandled() == 0, "every verb the client sent is modelled (%u)",
          mmock_unhandled());
    CHECK(mock_reply_send_errors() == 0, "worker never lost a reply");
}

/* ---- multi-threaded concurrency (TSan-verified) -------------------------- */
static int g_conc_active;
static int g_conc_overlap;
static int g_conc_ok;

static void *mm_conc_worker(void *arg)
{
    int rounds = *(int *)arg;
    for (int i = 0; i < rounds; i++) {
        if (cz_mmal_session_acquire() != 0)
            continue;
        int cur = __atomic_add_fetch(&g_conc_active, 1, __ATOMIC_SEQ_CST);
        if (cur > 1)
            __atomic_fetch_add(&g_conc_overlap, 1, __ATOMIC_SEQ_CST);
        cz_mmal_drain();
        u32 maj = 0, min = 0;
        cz_mmal_component_t *c = NULL;
        if (cz_mmal_version(&maj, &min, NULL) == 0 &&
            cz_mmal_component_create("video_decode", &c) == 0) {
            cz_mmal_component_destroy(c);
            __atomic_fetch_add(&g_conc_ok, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_sub_fetch(&g_conc_active, 1, __ATOMIC_SEQ_CST);
        cz_mmal_session_release();
    }
    return NULL;
}

static void mm_concurrent_sessions(void)
{
    /* Verify init/deinit refcounting: a second init prevents early close. */
    CHECK(cz_mmal_init() == 0, "refcount: first init succeeds");
    CHECK(cz_mmal_init() == 0, "refcount: second init succeeds");
    CHECK(cz_mmal_deinit() == -CZ_EBUSY, "refcount: deinit stays open while ref > 0");
    CHECK(cz_mmal_is_open(), "refcount: service still open");
    CHECK(cz_mmal_deinit() == 0, "refcount: final deinit closes cleanly");
    CHECK(!cz_mmal_is_open(), "refcount: service closed after final deinit");

    /* Two async threads (e.g. UI cam + shell) racing MMAL sessions. */
    g_conc_active = 0;
    g_conc_overlap = 0;
    g_conc_ok = 0;
    int rounds = 12;
    pthread_t t1, t2;
    int r1 = pthread_create(&t1, NULL, mm_conc_worker, &rounds);
    int r2 = pthread_create(&t2, NULL, mm_conc_worker, &rounds);
    if (r1 == 0) pthread_join(t1, NULL);
    if (r2 == 0) pthread_join(t2, NULL);
    CHECK(r1 == 0 && r2 == 0, "spawn both concurrent MMAL workers");
    CHECK(g_conc_overlap == 0, "no concurrent MMAL session overlap (%d)", g_conc_overlap);
    CHECK(g_conc_ok == 2 * rounds, "all %d concurrent sessions succeeded (%d)", 2 * rounds, g_conc_ok);
    CHECK(!cz_mmal_is_open(), "service closed after all concurrent sessions exit");
}

/* One frame through a decoder, as services/video streams H.264: three input buffers, one in flight, which
 * come back while the output is waited for; a format change; then the picture, or the VPU's error. */
#define MM_CHUNK 1024u
static int mm_stream_once(unsigned *returned, unsigned *changes, bool cached, bool in_message)
{
    *returned = *changes = 0;
    CHECK(cz_mmal_session_acquire() == 0, "stream: session");
    cz_mmal_drain();
    cz_mmal_component_t *c = NULL;
    CHECK(cz_mmal_component_create("ril.image_decode", &c) == 0, "stream: component");
    cz_mmal_port_t *in = cz_mmal_port(c, CZ_MMAL_PORT_INPUT, 0), *out = cz_mmal_port(c, CZ_MMAL_PORT_OUTPUT, 0);
    CHECK(in && out && cz_mmal_component_enable(c) == 0, "stream: ports");
    CHECK(cz_mmal_port_enable(in) == 0 && cz_mmal_port_enable(out) == 0, "stream: enable");
    u8 *tx = cz_dma_alloc(MM_CHUNK, 32);
    u8 *rx = cached ? cz_memalign(64, 4096) : cz_dma_alloc(4096, 64);
    memset(rx, 0xaa, 4096);
    shim_rx_phase = 0;
    shim_rx_base = cached ? rx : NULL;
    shim_rx_bytes = 32u * 32u * 3u / 2u;
    mmock_inline_frame(in_message);
    memset(tx, 0x5A, MM_CHUNK);
    cz_mmal_buffer_t b, hdr;
    memset(&b, 0, sizeof b);
    b.data_bus = CZ_PHYS_TO_BUS(rx);
    b.alloc_size = 4096;
    CHECK(cz_mmal_buf_send(out, &b, NULL, 0) == 0, "stream: output buffer queued");
    unsigned fed = 0;
    int r = CZ_MM_IN_OTHER_PORT;
    for (int i = 0; i < 16 && (r == CZ_MM_IN_OTHER_PORT || r == CZ_MM_IN_FORMAT_CHANGED); i++) {
        if (fed == *returned && fed < 3) {
            memset(&b, 0, sizeof b);
            b.data_bus = CZ_PHYS_TO_BUS(tx);
            b.alloc_size = b.length = MM_CHUNK;
            b.flags = ++fed == 3 ? CZ_MMAL_BH_FLAG_EOS : 0;
            CHECK(cz_mmal_buf_send(in, &b, tx, 0) == 0, "stream: input %u sent", fed);
        }
        cz_mm_fmt_changed_t fc;
        memset(&hdr, 0, sizeof hdr);
        r = cz_mmal_port_wait(out, &hdr, rx, 4096, &fc, 500);
        *returned += r == CZ_MM_IN_OTHER_PORT;
        if (r == CZ_MM_IN_FORMAT_CHANGED) {
            ++*changes;
            CHECK(fc.es.video.width == 32 && out->es.video.width == 32, "stream: new geometry in the port");
        }
    }
    if (r == CZ_MM_IN_FRAME && in_message)
        CHECK(hdr.length == 5 && !memcmp(rx, "frame", 5) && rx[5] == 0xaa,
              "stream: CPU inline copy is intact");
    else if (r == CZ_MM_IN_FRAME)
        CHECK(hdr.length == shim_rx_bytes, "stream: picture of %u bytes", (unsigned)hdr.length);
    unsigned expected_phase = (cached && !in_message && r == CZ_MM_IN_FRAME) ? 3u : 0u;
    CHECK(shim_rx_phase == (mock_rx_drop_done ? 2u : expected_phase),
          "stream: cache ownership order, cached=%d inline=%d phase=%u", cached, in_message, shim_rx_phase);
    shim_rx_base = NULL;
    mmock_inline_frame(false);
    cz_mmal_port_disable(out);
    cz_mmal_port_disable(in);
    cz_mmal_component_destroy(c);
    CHECK(cz_mmal_session_release_checked() == 0, "stream: close before returning storage");
    cz_dma_free(tx);
    if (cached) cz_free(rx);
    else cz_dma_free(rx);
    CHECK(!cz_mmal_is_open(), "stream: session closed");
    return r;
}

static void mm_stream_e2e(void)
{
    unsigned back, changes;
    for (int fail = 0; fail < 4; fail++) {    /* pool, error, cached bulk, cached inline */
        mmock_decode_sim(true, fail == 1);
        int r = mm_stream_once(&back, &changes, fail != 0, fail == 3);
        CHECK(fail == 1 ? r < 0 : r == CZ_MM_IN_FRAME, "stream %d ends with %d", fail, r);
        CHECK(mmock_decode_chunks_seen() == 3 && back == 3 && changes == 1, "stream %d: %u inputs, %u back, %u changes",
              fail, mmock_decode_chunks_seen(), back, changes);
    }
    mmock_decode_sim(true, false);
    mock_rx_drop_done = true;
    CHECK(mm_stream_once(&back, &changes, true, false) == -CZ_ESHUTDOWN,
          "a missing bulk DONE is not an idle output port");
    mock_rx_drop_done = false;
    mmock_decode_sim(false, false);
}

void test_mmal(void)
{
#define MMSEC(name) if (shim_verbose) fprintf(stderr, "-- mmal:%s\n", #name)
    /* The previous group ends on the emulated platform; MMAL needs HW paths. */
    shim_platform(CZ_PLATFORM_HW);
    MMSEC(abi);            mm_abi();
    MMSEC(emulated);       mm_emulated();
    MMSEC(open_version);  mm_open_version();
    MMSEC(components);     mm_components();
    MMSEC(port_paths);     mm_port_paths();
    MMSEC(buffers);        mm_buffers();
    MMSEC(tunnel);         mm_tunnel();
    MMSEC(error_status);   mm_error_status();
    MMSEC(unsolicited);    mm_unsolicited();
    MMSEC(timeout);        mm_timeout();
    MMSEC(teardown_repeat); mm_teardown_repeat();
    MMSEC(concurrent);     mm_concurrent_sessions();
    MMSEC(stream_e2e);     mm_stream_e2e();
    shim_idle_hook = NULL;                    /* leave nothing armed         */
    mmock_detach();
}
