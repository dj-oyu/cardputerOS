/* Firmware device tree (pointer in x0 at boot).
 *
 * The kernel does not configure itself from the DTB (the board is fixed),
 * but the Raspberry Pi firmware (and QEMU with -dtb) put fresh random bytes
 * into /chosen (rng-seed, kaslr-seed).  They are copied out very early -
 * before the heap may reuse the memory the DTB lives in - and handed to the
 * CSPRNG (lib/crypto, weak reference) before the init calls run.
 * Every access is bounds checked: a bogus x0 must not crash the boot.
 */
#include <cz/kernel.h>
#include <string.h>
#include "../arch/arch.h"

#define FDT_MAGIC      0xd00dfeedu
#define FDT_BEGIN_NODE 1u
#define FDT_END_NODE   2u
#define FDT_PROP       3u
#define FDT_NOP        4u
#define FDT_END        9u

static u8 seed[128];
static size_t seed_len;
static u32 dtb_total;

static inline u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

void cz_dtb_scan(u64 dtb)
{
    uintptr_t ram = cz_arm_ram_size();
    if (!ram)
        ram = 0x1A000000;
    if (!dtb || (dtb & 3) || dtb < 0x1000 || dtb > ram - 64)
        return;
    const u8 *h = (const u8 *)(uintptr_t)dtb;
    if (be32(h) != FDT_MAGIC)
        return;
    u32 total = be32(h + 4), off_struct = be32(h + 8), off_strings = be32(h + 12);
    if (total < 64 || total > (1u << 20) || dtb + total > ram || off_struct >= total ||
        off_strings >= total || (off_struct & 3))
        return;
    dtb_total = total;
    const u8 *p = h + off_struct, *end = h + total;
    const u8 *strings = h + off_strings;
    size_t strings_max = total - off_strings;
    int depth = 0, chosen_depth = -1;
    while (p + 4 <= end) {
        u32 tok = be32(p);
        p += 4;
        if (tok == FDT_BEGIN_NODE) {
            const u8 *name = p;
            while (p < end && *p)
                p++;
            if (p >= end)
                return;
            size_t nlen = (size_t)(p - name);
            p = (const u8 *)CZ_ALIGN_UP((uintptr_t)p + 1, (uintptr_t)4);
            depth++;
            if (depth == 2 && chosen_depth < 0 && nlen >= 6 && memcmp(name, "chosen", 6) == 0 &&
                (nlen == 6 || name[6] == '@'))
                chosen_depth = depth;
        } else if (tok == FDT_END_NODE) {
            if (depth == chosen_depth)
                chosen_depth = -1;
            if (--depth < 0)
                return;
        } else if (tok == FDT_PROP) {
            if (p + 8 > end)
                return;
            u32 len = be32(p), nameoff = be32(p + 4);
            p += 8;
            if (len > (u32)(end - p) || nameoff >= strings_max)
                return;
            if (depth == chosen_depth) {
                const char *pn = (const char *)strings + nameoff;
                size_t room = strings_max - nameoff;
                if ((strnlen(pn, room) == 8 && memcmp(pn, "rng-seed", 8) == 0) ||
                    (strnlen(pn, room) == 10 && memcmp(pn, "kaslr-seed", 10) == 0)) {
                    size_t n = CZ_MIN((size_t)len, sizeof(seed) - seed_len);
                    memcpy(seed + seed_len, p, n);
                    seed_len += n;
                }
            }
            p = (const u8 *)CZ_ALIGN_UP((uintptr_t)p + len, (uintptr_t)4);
        } else if (tok == FDT_NOP) {
            continue;
        } else {
            return;   /* FDT_END or garbage */
        }
    }
}

/* After the scheduler is up, before the init calls. */
void cz_dtb_feed_entropy(void)
{
    extern void cz_random_add_entropy(const void *buf, size_t len) __attribute__((weak));
    if (dtb_total)
        CZ_LOGI("kernel", "firmware DTB: %u bytes, %u bytes of boot entropy in /chosen",
                (unsigned)dtb_total, (unsigned)seed_len);
    if (seed_len && cz_random_add_entropy)
        cz_random_add_entropy(seed, seed_len);
    volatile u8 *v = seed;
    for (size_t i = 0; i < sizeof(seed); i++)
        v[i] = 0;
    seed_len = 0;
}
