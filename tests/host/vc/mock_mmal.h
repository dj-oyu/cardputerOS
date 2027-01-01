/* Mock MMAL VPU worker for the host suite (the peer of drivers/vc/mmal.c).
 *
 * It answers the MMAL control plane byte-correctly over mock_send_data():
 * every reply echoes the request's magic, verb and context, carries a wire
 * status, and uses exactly the shapes pinned in include/cz/mmal.h.  The
 * numbers follow the published protocol as re-measured in tools/cache/ref/mmal
 * (version 15/10, component/port handles as opaque u32, actions split into
 * the with-port and with-handle frames).
 *
 * Two knobs exist so a test can drive paths firmware forces on us:
 *   mmock_fail_next(status) - answer exactly one following request with that
 *     status, and mmock_inject_unsolicited() - put an EVENT_TO_HOST frame plus
 *     a stale-context look-alike in front of the next real reply.
 * Both are one-shot and repeatable; nothing is armed by default.           */
#pragma once
#include <cz/types.h>
#include <cz/mmal.h>

/* Install / remove the responder (mock_set_data_handler).  Attaching twice is
 * harmless; detaching means requests get recorded but never answered, which is
 * how the client's timeout path is exercised.                             */
void mmock_attach(void);
void mmock_detach(void);
bool mmock_attached(void);

/* Traffic counters (all survive detach so deltas stay meaningful).       */
unsigned mmock_requests(void);            /* MMAL frames parsed altogether   */
unsigned mmock_unhandled(void);            /* verbs we do not model           */
unsigned mmock_bad_magic(void);            /* frames without the MMAL magic   */
unsigned mmock_short_frames(void);         /* frames shorter than a header    */
unsigned mmock_type_count(u32 msg_type);   /* per cz_mm_msg_type_t            */

/* PORT_ACTION bookkeeping (what the VPU actually saw).                   */
unsigned mmock_action_count(u32 action);   /* per cz_mm_action_t              */
u32  mmock_last_action(void);
u32  mmock_last_action_comp(void);         /* component_handle of that frame  */
u32  mmock_last_action_port(void);
u32  mmock_last_action_peer_comp(void);    /* connect_component_handle        */
u32  mmock_last_action_peer_port(void);
const cz_mm_port_t *mmock_last_action_wire(void);   /* NULL until a port frame */

/* Component / port registry.                                            */
unsigned mmock_comp_count(void);
const char *mmock_last_create_name(void);
u32  mmock_comp_handle_by_name(const char *name);     /* 0 when never created  */
u32  mmock_port_handle(u32 comp_handle, unsigned type, unsigned index); /* 0/unk */

/* PORT_INFO_SET plus the parameter verbs the worker also models.          */
unsigned mmock_set_count(void);
const cz_mm_port_info_set_t *mmock_last_set(void);
unsigned mmock_param_set_count(void);
unsigned mmock_param_get_count(void);

/* BUFFER_FROM_HOST bookkeeping: count, and what the last frame said.     */
unsigned mmock_buffer_post_count(void);
u32  mmock_buffer_post_comp(void);            /* drvbuf.component_handle      */
u32  mmock_buffer_post_port(void);             /* drvbuf.port_handle           */
u32  mmock_buffer_payload_in_msg(void);        /* payload_in_message           */
u32  mmock_buffer_length(void);                /* buffer_header.length         */
const u8 *mmock_buffer_short_data(void);       /* payload bytes, if any        */

/* The extradata the worker publishes for a decode output, so a test can
 * compare it byte-for-byte instead of copying the pattern by hand.       */
const u8 *mmock_extradata_pattern(unsigned *len);

/* One-shot failure knob.                                               */
void mmock_fail_next(unsigned mmal_status);
unsigned mmock_fail_armed(void);           /* ~0u = disarmed                  */
unsigned mmock_fail_applied(void);
u32  mmock_fail_last_type(void);

/* Unsolicited-message knob (event + stale reply before the real one).   */
void mmock_inject_unsolicited(void);
unsigned mmock_injected_frames(void);

/* ril.image_decode streaming simulation: returns input buffers as
 * BUFFER_TO_HOST, emits FORMAT_CHANGED (32x32 I420) on first chunk, and emits
 * a decoded I420 frame (or MMAL_EIO if fail_midway) on EOS. */
void mmock_decode_sim(bool enable, bool fail_midway);
void mmock_inline_frame(bool on);
unsigned mmock_decode_chunks_seen(void);
