/* wireguard-platform.h implemented for CardputerOS.
 *
 * The vendored wireguard-lwip tree needs four platform services; the ESP32
 * version (wireguard-platform-esp32.c) is not compiled here. Mapping:
 *
 *   wireguard_sys_now()      -> cz_time_ms(), the same clock sys_now() uses
 *                                in net/core/port.
 *   wireguard_random_bytes() -> cz_random_bytes() (HWRNG when present).
 *   wireguard_tai64n_now()   -> an always-increasing tai64n value, see below.
 *   wireguard_is_under_load()-> heap pressure: when free heap falls under
 *                                the low-water mark the cookie reply path is
 *                                preferred over accepting new handshakes.
 *
 * Replay protection uses tai64n ("time after 1970", 8-byte big-endian seconds
 * plus 4-byte nanoseconds). WireGuard rejects a handshake whose tai64n value
 * is not larger than the last one seen from that peer, so the value must be
 * strictly increasing across reboots even when the wall clock was never set.
 * The ESP32 build persisted its floor in NVS; here it lives in the settings
 * store (key "tailscale.wg_floor"), loaded once and raised on demand:
 *
 *   floor = max(stored, rtc_seconds, boot_seconds + 1)
 *
 * cz_wg_tai64n_checkpoint() writes the floor back to the card - call it at
 * connect/disconnect boundaries only, never per handshake, because writing
 * settings.ini touches SD and wakes the CPU. */
#include "wireguard-platform.h"

#include "cz/kernel.h"
#include "cz/hal.h"            /* cz_rtc_get() */
#include "cz/mem.h"            /* cz_heap_stats() */
#include "cz/services.h"       /* cz_setting_get/set() */
#include "cz/crypto.h"         /* cz_random_bytes() */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static u64 s_floor_secs;            /* last tai64n second issued or loaded */
static bool s_floor_loaded;

static void floor_load(void)
{
    if (s_floor_loaded)
        return;
    s_floor_loaded = true;
    const char *saved = cz_setting_get("tailscale.wg_floor", "");
    s_floor_secs = saved && *saved ? strtoull(saved, NULL, 10) : 0;
}

/* tai64n seconds: wall clock when the RTC has one, monotonic boot time plus a
 * 1e12 offset otherwise so a battery-only reboot can never go backwards. */
static u64 now_secs(void)
{
    i64 unix_s = 0;
    if (cz_rtc_get(&unix_s) == 0 && unix_s > 0)
        return (u64)unix_s;
    return 1000000000000ULL + cz_time_ms() / 1000u;
}

uint32_t wireguard_sys_now(void)
{
    return (uint32_t)cz_time_ms();
}

void wireguard_random_bytes(void *bytes, size_t size)
{
    cz_random_bytes(bytes, size);
}

void wireguard_tai64n_now(uint8_t *output)
{
    floor_load();

    u64 secs = now_secs();
    /* Strictly increasing within this boot too, not just across boots. */
    if (secs <= s_floor_secs)
        secs = s_floor_secs + 1;
    s_floor_secs = secs;

    u32 nanos = (u32)(cz_time_us() % 1000000u);
    for (int i = 7; i >= 0; i--)
        output[i] = (u8)(secs >> (8 * i));
    for (int i = 3; i >= 0; i--)
        output[8 + i] = (u8)(nanos >> (8 * i));
}

bool wireguard_is_under_load(void)
{
    /* Below this much free main heap, prefer a cookie reply over accepting a
     * fresh handshake (handshake state is allocated by the caller). */
    cz_heap_stats_t st;
    cz_heap_stats(&st);
    return st.free < (256u * 1024u);
}

/* Persist the monotonic floor. Called from net/tailscale at boundaries. */
void cz_wg_tai64n_checkpoint(void)
{
    char buf[24];
    floor_load();
    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)s_floor_secs);
    cz_setting_set("tailscale.wg_floor", buf);
}
