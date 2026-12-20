/* CBMC bounded model checking harness for CardputerOS ARM/GPU memory safety.
 *
 * Verifies that:
 *   1. Any address returned by VideoCore Mailbox (untrusted u32) is rejected
 *      if it falls inside unmapped Page 0 or the VideoCore GPU carve-out
 *      (0x1C000000..0x20000000 with gpu_mem=64), preventing the real-HW hang
 *      caused by dereferencing GPU-reserved addresses from ARM.
 *   2. Physical <-> BCM2837 uncached bus address (0xC0000000 alias) conversion
 *      is bijective for all valid DMA pool addresses without integer overflow.
 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CZ_PAGE0_END        0x00001000UL
#define CZ_DMA_BASE         0x1A000000UL
#define CZ_DMA_SIZE         0x01000000UL
#define CZ_ARM_RAM_END_64M  0x1C000000UL  /* 512 MiB - 64 MiB gpu_mem */
#define CZ_VC_RAM_END       0x20000000UL

static inline uint32_t cz_phys_to_bus(uintptr_t phys)
{
    return (uint32_t)(phys | 0xC0000000UL);
}

static inline uintptr_t cz_bus_to_phys(uint32_t bus)
{
    return (uintptr_t)(bus & 0x3FFFFFFFUL);
}

/* Safe validator that every ARM-side VideoCore/DMA buffer check must satisfy */
static inline bool cz_arm_dma_range_valid(uintptr_t phys, size_t len)
{
    if (len == 0 || len > CZ_DMA_SIZE)
        return false;
    if (phys < CZ_DMA_BASE)
        return false;
    if (phys > CZ_DMA_BASE + CZ_DMA_SIZE - len)
        return false;
    return true;
}

static inline bool cz_arm_ram_accessible(uintptr_t phys, size_t len, uintptr_t arm_end)
{
    if (len == 0 || arm_end > CZ_VC_RAM_END)
        return false;
    if (phys < CZ_PAGE0_END)
        return false;
    if (phys > arm_end || len > arm_end - phys)
        return false;
    return true;
}

#ifdef __CPROVER__
uint32_t nondet_u32(void);
size_t   nondet_size(void);
#else
static uint32_t nondet_u32(void) { return 0x1A024000u; }
static size_t   nondet_size(void) { return 4096u; }
#endif

int main(void)
{
    /* Property 1: Any address accepted by cz_arm_dma_range_valid is strictly
     * inside ARM-accessible RAM (never Page 0, never GPU carve-out >= 0x1C000000),
     * and round-trips cleanly through 0xC0000000 bus address conversion. */
    uint32_t phys = nondet_u32();
    size_t len = nondet_size();
    if (cz_arm_dma_range_valid(phys, len)) {
        assert(phys >= CZ_PAGE0_END);
        assert(phys + len <= CZ_ARM_RAM_END_64M);
        assert(cz_arm_ram_accessible(phys, len, CZ_ARM_RAM_END_64M));
        uint32_t bus = cz_phys_to_bus(phys);
        assert((bus & 0xC0000000u) == 0xC0000000u);
        assert(cz_bus_to_phys(bus) == (uintptr_t)phys);
    }

    /* Property 2: Any GPU carve-out address (like 0x1EB65100 returned by
     * ALLOCATE_MEMORY/LOCK_MEMORY) MUST be rejected by both validators. */
    uint32_t gpu_addr = nondet_u32();
    if (gpu_addr >= CZ_ARM_RAM_END_64M && gpu_addr < CZ_VC_RAM_END) {
        assert(!cz_arm_dma_range_valid(gpu_addr, 4096));
        assert(!cz_arm_ram_accessible(gpu_addr, 4096, CZ_ARM_RAM_END_64M));
    }

    /* Property 3: NULL / Page 0 is always rejected. */
    uint32_t low_addr = nondet_u32();
    if (low_addr < CZ_PAGE0_END) {
        assert(!cz_arm_dma_range_valid(low_addr, 64));
        assert(!cz_arm_ram_accessible(low_addr, 64, CZ_ARM_RAM_END_64M));
    }

    return 0;
}
