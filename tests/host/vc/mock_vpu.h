/* Mock VPU (master side) peer for drivers/vc host tests: fake doorbell
 * registers, the mailbox VCHIQ_INIT call, and a firmware-side state machine
 * that mirrors the BCM283x master algorithm on the same shared memory.   */
#pragma once
#include <cz/types.h>
#include "vc_priv.h"

/* CPU release, mock firmware RX, CPU acquire. */
extern void *shim_rx_base;
extern size_t shim_rx_bytes;
extern unsigned shim_rx_phase;
extern bool mock_rx_drop_done;

/* Model control */
void mock_reset_records(void);                 /* counters only              */
void mock_mbox_fail(int rc);                   /* next VCHIQ_INIT fails      */
int  mock_mbox_calls(void);
u32  mock_mbox_bus(void);
void mock_arm_master(int on);                  /* master.trigger/recycle.armed */
void mock_ring_arm_bell(void);                 /* raise doorbell status      */

/* Inspect */
const cz_vc_slot_zero_t *mock_z(void);
unsigned mock_type_count(unsigned type);
unsigned mock_msgs_total(void);                /* headers parsed from ARM    */
u32  mock_rx_pos(void);                        /* consumer byte position     */
unsigned mock_rx_index(void);                  /* slot index mid-consume (or ~0) */
unsigned mock_bell0_reads(void);
unsigned mock_bell2_writes(void);
/* Last interesting messages */
unsigned mock_last_size(void);
u32  mock_last_msgid(void);
unsigned mock_last_src(void);
unsigned mock_last_dst(void);
int  mock_last_fourcc(void);                   /* last OPEN payload          */
short mock_last_open_version(void);
short mock_last_open_version_min(void);
unsigned mock_open_seen(u32 fourcc);           /* OPEN count for a fourcc    */
const u8 *mock_last_data(void);                /* last DATA payload          */
unsigned mock_data_count(void);
unsigned mock_close_from_arm(void);            /* CLOSEs aimed at MOCK_PORT  */

/* Data responder hook.  When installed, every DATA message the ARM sends is
 * handed to the handler with dstport = the ARM service port a reply must be
 * addressed to (the request's srcport).  The handler may answer from inside
 * the walk with mock_send_data(dstport, ...): replying only writes master TX
 * fields and never touches the stream being consumed, exactly like the
 * OPEN_ACK auto-reply does.  Default NULL keeps every existing test's
 * behaviour identical - DATA was only recorded before.                */
typedef int (*mock_data_fn)(unsigned dstport, const u8 *payload, unsigned size);
void mock_set_data_handler(mock_data_fn fn);
unsigned mock_reply_send_errors(void);   /* stalled replies we could not post */

/* Drive */
int  mock_step(void);                          /* recycle + consume + auto-
                                              * answer OPEN / CLOSE, and run
                                              * the installed data handler    */
int  mock_send(unsigned msgid, const void *payload, unsigned size);
int  mock_send_connect(void);
int  mock_send_data(unsigned dstport, const void *payload, unsigned size);
int  mock_send_close(unsigned svc_port, unsigned dstport);
int  mock_pause(void);
