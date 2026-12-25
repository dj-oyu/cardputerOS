/* Guest-side helpers for the paravirtual window (owner: drivers/pv).
 * Only valid when cz_pv_present(). See cz/pv.h for the ABI. */
#pragma once
#include <cz/types.h>
#include <cz/pv.h>
#include <cz/board.h>

static inline volatile void *cz_pv(u32 off) { return (volatile void *)(uintptr_t)(CZPV_PHYS_BASE + off); }
#define CZ_PV_HDR     ((volatile struct czpv_header *)cz_pv(CZPV_OFF_HEADER))
#define CZ_PV_DISPLAY ((volatile struct czpv_display *)cz_pv(CZPV_OFF_DISPLAY))
#define CZ_PV_INPUT   ((volatile struct czpv_input *)cz_pv(CZPV_OFF_INPUT))
#define CZ_PV_AUDIO   ((volatile struct czpv_audio *)cz_pv(CZPV_OFF_AUDIO))
#define CZ_PV_NET     ((volatile struct czpv_net *)cz_pv(CZPV_OFF_NET))
#define CZ_PV_WIFI    ((volatile struct czpv_wifi *)cz_pv(CZPV_OFF_WIFI))
#define CZ_PV_BT      ((volatile struct czpv_bt *)cz_pv(CZPV_OFF_BT))
#define CZ_PV_POWER   ((volatile struct czpv_power *)cz_pv(CZPV_OFF_POWER))
#define CZ_PV_CONSOLE ((volatile struct czpv_console *)cz_pv(CZPV_OFF_CONSOLE))
#define CZ_PV_IMU     ((volatile struct czpv_imu *)cz_pv(CZPV_OFF_IMU))
#define CZ_PV_CAMERA  ((volatile struct czpv_camera *)cz_pv(CZPV_OFF_CAMERA))
/* Host feature bits (czpv_header.host_features), 0 without the bridge. */
static inline u32 cz_pv_host_features(void)
{
    return cz_pv_present() ? CZ_PV_HDR->host_features : 0;
}

/* Register a function called every 10 ms from the timer thread (PV only). */
typedef void (*cz_pv_poll_fn)(void);
void cz_pv_add_poller(cz_pv_poll_fn fn);
void cz_pv_set_feature(u32 feature_bit);   /* sets guest_features */
void cz_pv_set_state(u32 state);           /* CZPV_STATE_* */

/* Byte ring helpers (SPSC). data_off = CZPV_OFF_* of the ring data. */
size_t cz_pv_ring_write(volatile struct czpv_byte_ring *r, u32 data_off, const void *buf, size_t n);
size_t cz_pv_ring_read(volatile struct czpv_byte_ring *r, u32 data_off, void *buf, size_t n);
size_t cz_pv_ring_avail(volatile struct czpv_byte_ring *r);   /* bytes readable */
