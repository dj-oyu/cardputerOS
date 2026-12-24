/* CSPRNG for the target: fast-key-erasure ChaCha20 DRBG (drbg.c) seeded from
 *   - the BCM2835 hardware RNG (cz_hwrng_read, drivers/soc) when available,
 *   - CPU/memory timing jitter measured with the ARM generic timer,
 *   - boot time, wall clock, board serial + MAC (personalisation),
 *   - entropy fed by other modules through cz_random_add_entropy().
 * Reseeds every 1 MiB of output, every 60 s of use, and (at most once per
 * second) when new entropy was added.  Never blocks; no heap. */
#include <cz/kernel.h>
#include <cz/crypto.h>
#include "crypto_internal.h"
#include "drbg.h"

/* Optional providers: weak so that a missing driver (another module still
 * under construction) resolves to NULL instead of faulting. */
extern int cz_hwrng_read(void *buf, size_t len) __attribute__((weak));
extern int cz_mbox_get_board_serial(u64 *serial) __attribute__((weak));
extern int cz_mbox_get_mac(u8 mac[6]) __attribute__((weak));
extern i64 cz_wallclock(void) __attribute__((weak));

#define TAG "random"
#define RESEED_BYTES   (1u << 20)
#define RESEED_US      (60ull * 1000000)
#define POOL_US        (1000000ull)
#define HW_BYTES       48

static cz__drbg_t drbg;
static u8  pool[64];
static u32 pool_pos, pool_cnt;
static u64 last_reseed_us;
static bool seeded;          /* full seed done (thread context)           */
static bool hw_ok;           /* last reseed got hardware RNG bytes        */
static bool init_done;       /* our initcall ran: drivers are up          */
static bool warned;
static bool hw_seen;         /* hardware RNG bytes were mixed in at least once */
static u32 reseeds;

static inline u64 cntvct(void)
{
    u64 v;
    __asm__ __volatile__("isb; mrs %0, cntvct_el0" : "=r"(v) : : "memory");
    return v;
}

static int hw_read(u8 *buf, size_t len)
{
    if (!cz_hwrng_read)
        return -1;
    /* Sentinel pattern: works whatever the driver returns on success. */
    for (size_t i = 0; i < len; i++)
        buf[i] = (u8)(0xA5 ^ (i * 7));
    int r = cz_hwrng_read(buf, len);
    if (r < 0)
        return -1;
    unsigned diff = 0;
    for (size_t i = 0; i < len; i++)
        diff |= buf[i] ^ (u8)(0xA5 ^ (i * 7));
    return diff ? 0 : -1;
}

/* Timing jitter: time short pseudo-random memory walks with the generic
 * timer and hash every delta (no entropy estimate is claimed). */
static void jitter(cz_sha512_ctx *h, int samples)
{
    static volatile u8 scratch[4096];
    u64 prev = cntvct();
    u32 idx = (u32)prev;
    for (int s = 0; s < samples; s++) {
        for (int i = 0; i < 48; i++) {
            idx = idx * 1103515245u + 12345u + scratch[idx & 4095];
            scratch[(idx >> 9) & 4095] += (u8)(idx >> 3);
        }
        u64 now = cntvct();
        u64 d = now - prev;
        prev = now;
        cz_sha512_update(h, &d, sizeof(d));
    }
    cz_sha512_update(h, &idx, sizeof(idx));
}

static void reseed(bool full)
{
    cz_sha512_ctx h;
    u8 seed[64], hw[HW_BYTES], p[64];
    u64 v;

    cz_sha512_init(&h);
    v = cntvct();         cz_sha512_update(&h, &v, sizeof(v));
    v = cz_time_us();     cz_sha512_update(&h, &v, sizeof(v));
    cz_sha512_update(&h, &reseeds, sizeof(reseeds));

    hw_ok = hw_read(hw, sizeof(hw)) == 0;
    if (hw_ok)
        cz_sha512_update(&h, hw, sizeof(hw));

    cz_irqflags_t f = cz_irq_save();
    memcpy(p, pool, sizeof(p));
    memset(pool, 0, sizeof(pool));
    u32 pc = pool_cnt;
    pool_cnt = 0;
    cz_irq_restore(f);
    cz_sha512_update(&h, p, sizeof(p));
    cz_sha512_update(&h, &pc, sizeof(pc));

    if (full) {
        u64 serial = 0;
        u8 mac[6] = { 0 };
        i64 wall = 0;
        if (init_done && cz_mbox_get_board_serial)
            cz_mbox_get_board_serial(&serial);
        if (init_done && cz_mbox_get_mac)
            cz_mbox_get_mac(mac);
        if (cz_wallclock)
            wall = cz_wallclock();
        cz_sha512_update(&h, &serial, sizeof(serial));
        cz_sha512_update(&h, mac, sizeof(mac));
        cz_sha512_update(&h, &wall, sizeof(wall));
        jitter(&h, hw_ok ? 64 : 512);
    } else {
        jitter(&h, hw_ok ? 4 : 32);
    }
    cz_sha512_final(&h, seed);

    f = cz_irq_save();
    cz__drbg_mix(&drbg, seed, sizeof(seed));
    cz_irq_restore(f);

    cz_secure_zero(seed, sizeof(seed));
    cz_secure_zero(hw, sizeof(hw));
    cz_secure_zero(p, sizeof(p));
    last_reseed_us = cz_time_us();
    reseeds++;
    /* The bcm2835 RNG discards 256 Kbit after enable (~0.25 s): at the
     * first seeds of a boot it is normally still warming up.  Reseeds retry
     * every second until it delivers; complain only if it never does. */
    if (hw_ok && !hw_seen) {
        hw_seen = true;
        if (init_done && reseeds)
            CZ_LOGI(TAG, "hardware RNG mixed in (reseed %u)", (unsigned)reseeds);
    }
    if (!hw_ok && !hw_seen && init_done && !warned && cz_time_us() > 3000000) {
        warned = true;
        CZ_LOGW(TAG, "hardware RNG unavailable (cz_hwrng_read %s): seeding from timer jitter only",
                cz_hwrng_read ? "returns no data" : "missing");
    }
}

/* Thread context only. */
static void maybe_reseed(void)
{
    if (!seeded) {
        reseed(true);
        seeded = true;
        return;
    }
    u64 now = cz_time_us();
    u64 age = now - last_reseed_us;
    if (drbg.generated >= RESEED_BYTES || age >= RESEED_US ||
        ((pool_cnt || (!hw_ok && cz_hwrng_read)) && age >= POOL_US))
        reseed(false);
}

void cz_random_bytes(void *buf, size_t len)
{
    if (!len)
        return;
    if (!cz_in_irq()) {
        maybe_reseed();
    } else if (!seeded && !reseeds) {
        /* Emergency seed from IRQ context: counter + pool only (no hwrng,
         * no logging). A full seed follows at the next thread call. */
        u64 v[2] = { cntvct(), cz_time_us() };
        cz__drbg_mix(&drbg, v, sizeof(v));
        reseeds++;
    }
    if (len <= CZ__DRBG_BUF) {
        cz_irqflags_t f = cz_irq_save();
        cz__drbg_small(&drbg, buf, len);
        cz_irq_restore(f);
    } else {
        u8 k[32];
        cz_irqflags_t f = cz_irq_save();
        cz__drbg_ratchet(&drbg, k, len);
        cz_irq_restore(f);
        cz__drbg_stream(k, buf, len);
        cz_secure_zero(k, sizeof(k));
    }
}

uint32_t cz_random_u32(void)
{
    uint32_t v;
    cz_random_bytes(&v, sizeof(v));
    return v;
}

void cz_random_add_entropy(const void *buf, size_t len)
{
    const u8 *p = buf;
    u64 t = cntvct();
    cz_irqflags_t f = cz_irq_save();
    for (int i = 0; i < 8; i++)
        pool[(pool_pos + (u32)i) & 63] ^= (u8)(t >> (8 * i));
    pool_pos += 8;
    for (size_t i = 0; i < len; i++) {
        u32 j = pool_pos++ & 63;
        pool[j] = (u8)((pool[j] << 1 | pool[j] >> 7) ^ p[i]);
    }
    pool_cnt += (u32)len + 1;
    cz_irq_restore(f);
}

static int cz_random_init(void)
{
    init_done = true;
    if (!seeded) {
        reseed(true);
        seeded = true;
    } else {
        reseed(true);   /* drivers (hwrng, mailbox) are up now */
    }
    CZ_LOGI(TAG, "CSPRNG seeded (hwrng %s, %u reseeds)", hw_ok ? "ok" : cz_hwrng_read ? "warming up" : "missing",
            (unsigned)reseeds);
    return 0;
}
CZ_INIT(cz_random_init, CZ_INIT_NET);

/* Long computations (RSA key generation) call this often; yield every 4 ms. */
void cz__crypto_yield(void)
{
    static u64 last;
    u64 now = cz_time_us();
    if (now - last >= 4000) {
        last = now;
        cz_yield();
    }
}
