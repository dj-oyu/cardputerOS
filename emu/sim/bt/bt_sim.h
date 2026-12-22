/* Host-side Bluetooth controller simulator for the CardputerOS emulator.
 *
 * Plain C99, no dependencies, single-threaded (call everything from one
 * thread, e.g. the bridge's PV poll loop).  It speaks HCI H4 on both sides:
 *   guest -> bt_sim_input()  (H4 command / ACL bytes, any chunking)
 *   bt_sim_output() -> guest (H4 event / ACL bytes)
 * and simulates a dual-mode Broadcom-like controller with three remote devices:
 *   "CZ Headphones"  BR/EDR, EIR name, NoInputNoOutput (just works), A2DP SBC sink
 *   "BT Keyboard"    BR/EDR, no EIR (name via remote name request), KeyboardOnly
 *                    (passkey entry: the "user" types the passkey after 0.4 s)
 *   "Pixel Phone"    dual mode: EIR + LE advertising (flags, appearance, name in
 *                    scan response), DisplayYesNo (numeric comparison)
 * See README.md for the bridge integration.                                   */
#ifndef BT_SIM_H
#define BT_SIM_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Power-cycle the controller (call when the guest sets czpv_bt.powered 0->1).
 * Remote devices keep their bonds (link keys) like real headphones do. */
void   bt_sim_reset(void);
/* Bytes the guest wrote to the g2h ring. */
void   bt_sim_input(const uint8_t *h4, size_t n);
/* Up to max bytes for the h2g ring; returns the count (0 = nothing). */
size_t bt_sim_output(uint8_t *out, size_t max);
/* Advance simulated time (monotonic ms; call every few ms). */
void   bt_sim_tick(uint64_t now_ms);

/* ---- optional extras (tests, bridge UI) ---------------------------------- */
size_t bt_sim_pending(void);                 /* bytes waiting for bt_sim_output */
void   bt_sim_factory_reset(void);           /* reset + remote devices forget bonds */
void   bt_sim_set_logger(void (*fn)(const char *line));
int    bt_sim_device_count(void);
const char *bt_sim_device_name(int idx);
/* Make a remote device (by name prefix) connect to us; it then authenticates
 * (pairs if it has no key).  Needs page scan (connectable).  0 started, -1 no. */
int    bt_sim_remote_connect(const char *name);
/* The connected headphones (0 ok, -1 not possible now):
 * bt_sim_hp_setup    set the A2DP stream up themselves; start: also START it (real
 *                    earbuds stop after the media channel: the source starts)
 * bt_sim_hp_drop     walk out of range: link lost with a connection timeout
 * bt_sim_hp_key      press + release an AVRCP button (0x44 play, 0x46 pause, 0x4B next, ...)
 * bt_sim_hp_volume   their own volume keys: 0..127
 * bt_sim_hp_state    absolute volume (0..127) and the playback status they were told (-1 none) */
int    bt_sim_hp_setup(int start);
int    bt_sim_hp_drop(void);
int    bt_sim_hp_key(int op);
int    bt_sim_hp_volume(int v);
void   bt_sim_hp_state(int *volume, int *status);

typedef struct {
    uint32_t cmds, events, acl_in, acl_out, unknown_cmds;
    uint32_t paired_mask;        /* bit i: device i holds a link key */
    uint32_t connected_mask;     /* bit i: device i has an ACL link */
    uint32_t a2dp_state;         /* 0 idle, 1 configured, 2 open, 3 streaming */
    uint32_t a2dp_packets, a2dp_frames, a2dp_bytes, a2dp_bad;
    uint32_t sbc_rate, sbc_channels, sbc_bitpool;
    uint32_t pcm_frames;         /* decoded PCM frames available/produced */
} bt_sim_stats_t;
void   bt_sim_get_stats(bt_sim_stats_t *st);

/* Decoded audio of the simulated headphones (interleaved S16 at sbc_rate,
 * sbc_channels): lets the bridge play BT audio on the host.  Returns frames. */
size_t bt_sim_audio_read(int16_t *pcm, size_t max_frames);

#ifdef __cplusplus
}
#endif
#endif
