/* VCHIQ transport to the VideoCore IV firmware (BCM2710A1 / BCM2837).
 *
 * M1 scope: slot-zero handshake (magic 'VCHI', version 8), the ARM doorbell,
 * VCHIQ_INIT through the property mailbox, control messages strong enough
 * for MMAL (M2): service open/close plus small message send/recv, and
 * contiguous bulk transfers for MMAL buffer payloads (M3).  Pause/resume is
 * answered with RESUME but nothing else about it is used.
 *
 * Everything here is lazy: nothing runs at boot, no timers, and while idle the
 * receive path sleeps on a wait queue woken only by the doorbell interrupt.
 * On emulated platforms (CZ_PLATFORM_EMU / CZ_PLATFORM_QEMU) the API degrades
 * cleanly: connect() returns -CZ_ENODEV and the state prints
 * "unavailable (emulated)" - never a hang, never a crash.
 * Thread context unless noted; all blocking calls take timeout_ms
 * (-1 = forever, 0 = check without sleeping... use real timeouts in shells). */
#pragma once
#include <cz/types.h>

/* Wire protocol facts (mirrors the Broadcom BCM283x VPU interface). */
#define CZ_VCHIQ_MAGIC        CZ_VCHIQ_FOURCC('V', 'C', 'H', 'I') /* 0x56434849 */
#define CZ_VCHIQ_VERSION      8
#define CZ_VCHIQ_VERSION_MIN  3
#define CZ_VCHIQ_SLOT_SIZE    4096
/* Fourcc as used in OPEN messages and service names, e.g. 'MMAL'. */
#define CZ_VCHIQ_FOURCC(a, b, c, d) \
    ((((u32)(unsigned char)(a)) << 24) | (((u32)(unsigned char)(b)) << 16) | \
     (((u32)(unsigned char)(c)) << 8) | ((u32)(unsigned char)(d)))

typedef enum {
    CZ_VCHIQ_IDLE = 0,       /* nothing attempted yet                              */
    CZ_VCHIQ_EMULATED,       /* no VideoCore on this platform (emu / plain QEMU)  */
    CZ_VCHIQ_TRANSPORT,      /* slot zero + mailbox done, handshake not run       */
    CZ_VCHIQ_CONNECTING,     /* VCHIQ_MSG_CONNECT sent, waiting for the peer's    */
    CZ_VCHIQ_CONNECTED,      /* both CONNECTs delivered                           */
    CZ_VCHIQ_FAILED,         /* last attempt failed; retry with cz_vchiq_connect  */
} cz_vchiq_state_t;

typedef struct {
    cz_vchiq_state_t state;
    int      platform;                  /* cz_platform_t value                     */
    u32      slot_zero_bus;             /* bus address of the slot-zero page       */
    u32      slot_mem_bytes;            /* slots + bulk fragment pool              */
    short    local_version, version_min;/* what we publish in slot zero            */
    short    peer_version;              /* slot-zero version seen at CONNECT       */
    u32      tx_pos, rx_pos;            /* published byte positions (shared)       */
    u32      doorbell_gpu, doorbell_basic; /* ack'ed doorbells per candidate line  */
    int      services_open;
    int      last_error;                /* -CZ_E* of the failed step, 0 fine       */
} cz_vchiq_status_t;

/* Human-readable state text: "connected", "connecting", "unavailable
 * (emulated)", ... [thread] */
const char *cz_vchiq_state_str(cz_vchiq_state_t st);
void cz_vchiq_get_status(cz_vchiq_status_t *out);   /* [thread] */
bool cz_vchiq_connected(void);

/* Slot-zero bus address (0 before init), handy for diagnostics. */
u32 cz_vchiq_slot_bus(void);

/* Full bring-up, idempotent: allocate the slot ring + fragment pool from
 * cz_dma_alloc(), tell the firmware via the VCHIQ_INIT mailbox tag, attach
 * the doorbell IRQs, start the receive thread, send VCHIQ_MSG_CONNECT and
 * wait for the peer's.  Returns 0 when connected, -CZ_ENODEV on emulated
 * platforms, <0 (retryable) otherwise.  Blocks up to a bounded time.     */
int cz_vchiq_connect(void);

/* ---- service primitives (ready for M2 MMAL) -----------------------------------
 * Ports are per-direction: our localport identifies the service toward the
 * VPU; the remoteport arrives with OPEN_ACK.  A handle is >= 1; handle 0 is
 * invalid.  Messages are control-sized: cz_vchiq_send takes up to 4088 bytes
 * and the receive queue holds small messages (larger ones are truncated,
 * which is fine for MMAL control traffic, see docs/modules/vc.md).          */

/* Open the service named by fourcc (e.g. CZ_VCHIQ_FOURCC('M','M','A','L')).
 * version/version_min state what we expect from the peer service; the
 * firmware's answer (its version) lands in *peer_version (may be NULL).     */
int cz_vchiq_open(u32 fourcc, short version, short version_min,
                  unsigned *handle, short *peer_version, int timeout_ms);
/* Ask the peer to close; frees our slot either way (the wire acknowledges
 * with a second CLOSE, not an "ack" type).  0 / <0.                        */
int cz_vchiq_close(unsigned handle, int timeout_ms);
/* Publish one DATA message (msgid carries our src/peer dst port).  0 once the
 * message sits in a slot visible to the VPU; no delivery ack exists for DATA. */
int cz_vchiq_send(unsigned handle, const void *data, size_t size, int timeout_ms);
/* Receive: copies up to cap payload bytes into buf and the raw msgid into
 * *msgid (either may be NULL).  Returns the byte count (>0), or
 * -CZ_EAGAIN / -CZ_ETIMEDOUT / -CZ_EINVAL.                                */
int cz_vchiq_recv(unsigned handle, void *buf, size_t cap, u32 *msgid, int timeout_ms);

/* ---- bulk transfers (M3) ---------------------------------------------------
 * A bulk message names a page list in coherent memory; the peer performs the
 * copy and answers with the actual byte count.  Only single contiguous ranges
 * are described, so every buffer must come from cz_dma_alloc(): on hardware the
 * address we publish is CZ_PHYS_TO_BUS(ptr), never anything inside the VideoCore
 * carve-out (formal/cbmc_addr_harness.c).  A transmit only needs 4-byte
 * alignment; a RECEIVE must start on a whole firmware cache line (32 bytes) or
 * the peer stages its head line into the fragment pool, which we do not read -
 * cz_vchiq_bulk_read refuses such a buffer instead of losing those bytes.
 * Four transfers per service and direction may be outstanding (the upstream
 * limit), and one issue is serialised at a time, so a caller that wants to
 * pipeline issues several before waiting.
 *
 * Both calls return the number of bytes moved (>0) or -CZ_E*; passing dma ==
 * NULL with bytes > 0 uses an internal scratch range, which is how upstream
 * keeps ordering for zero-length buffers (EOS) and flushes.  After a timeout
 * the FIFO of that direction is no longer trustworthy and the calls report
 * -CZ_ESHUTDOWN until the service is closed - honest rather than guessing. */
int cz_vchiq_bulk_write(unsigned handle, const void *dma, u32 bytes, int timeout_ms);
int cz_vchiq_bulk_read(unsigned handle, void *dma, u32 bytes, int timeout_ms);

/* A receive whose length is not a multiple of the firmware's cache line makes
 * it stage the head/tail lines in the fragment pool instead of writing them
 * straight into our memory, and we do not consume fragments: use this to size
 * a receive so it never takes that path (bytes 0 means "just order things"). */
u32 cz_vchiq_bulk_rx_aligned(u32 bytes, u32 alloc_limit);
