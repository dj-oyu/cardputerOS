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
 * Replay protection uses tai64n (ts_stamp_bytes). WireGuard rejects a handshake whose tai64n value
 * is not larger than the last one seen from that peer, so the value must be
 * strictly increasing, also across reboots.  It is the wall clock in microseconds
 * (from the RTC at boot, then SNTP).  A second handshake in the same microsecond, or
 * after the clock was set back, takes the next one.  It must not count in whole
 * seconds: a burst to many peers would run ahead of the clock, and after a
 * reboot the peers would refuse us until the clock had caught up.
 *
 * Without a valid clock it is the time since boot plus an offset above every
 * wall clock: peers refuse that after a reboot until they forget us. */
#include "wireguard-platform.h"
#include "ts_priv.h"
#include "cz/kernel.h"
#include "cz/mem.h"            /* cz_heap_stats() */
#include "cz/crypto.h"         /* cz_random_bytes() */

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
    static u64 last;
    ts_stamp_bytes(ts_stamp_us(cz_wallclock_us(), cz_time_us(), &last), output);
}

bool wireguard_is_under_load(void)
{
    /* Below this much free main heap, prefer a cookie reply over accepting a
     * fresh handshake (handshake state is allocated by the caller). */
    cz_heap_stats_t st;
    cz_heap_stats(&st);
    return st.free < (256u * 1024u);
}
