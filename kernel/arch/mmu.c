/* Identity-mapped MMU setup with 2 MiB blocks (4 KiB granule, 32-bit VA).
 *
 *   0x00000000-0x00001000  unmapped (NULL trap; firmware armstub + spin tables
 *                          of the parked cores 1-3 at 0xd8-0xf0 live here);
 *                          mapped for a moment by cz_mmu_release_cores()
 *   0x00001000-0x1A000000  Normal, write-back cacheable (kernel + heap)
 *   0x1A000000-0x20000000  Normal, non-cacheable, execute-never (DMA pool, PV
 *                          window, VC RAM); after cz_mmu_apply_layout() on
 *                          hardware: 0x1B000000-ARM RAM end cacheable heap,
 *                          ARM RAM end-0x20000000 (VideoCore RAM) unmapped
 *   0x20000000-0x3F000000  unmapped after cz_mmu_apply_layout (no RAM)
 *   0x3F000000-0x40000000  Device-nGnRnE (SoC peripherals)
 *   0x40000000-0x40200000  Device-nGnRnE (ARM local peripherals)
 *
 * DMA engines see RAM through the L2-uncached bus alias 0xC0000000
 * (CZ_PHYS_TO_BUS; bcm2837.dtsi dma-ranges = <0xc0000000 0x0 0x3f000000>),
 * and the ARM on BCM2837 does not use the VideoCore L2 (disable_l2cache
 * defaults to 1), so the only coherency work is the ARM's own caches: the
 * DMA pool is non-cacheable, everything else needs cz_dcache_* around DMA.
 *
 * Caches and the MMU are required for exclusive load/store (spinlocks,
 * atomics) and for any reasonable performance on the Cortex-A53.
 */
#include <cz/types.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include "arch.h"

#define ATTR_DEVICE   0   /* MAIR index */
#define ATTR_NORMAL   1
#define ATTR_NC       2
#define MAIR_VALUE    ((0x00UL << (8 * ATTR_DEVICE)) | (0xFFUL << (8 * ATTR_NORMAL)) | (0x44UL << (8 * ATTR_NC)))

#define PTE_VALID     (1UL << 0)
#define PTE_TABLE     (1UL << 1)
#define PTE_BLOCK     (0UL << 1)
#define PTE_ATTR(i)   ((u64)(i) << 2)
#define PTE_SH_INNER  (3UL << 8)
#define PTE_AF        (1UL << 10)
#define PTE_PXN       (1UL << 53)
#define PTE_UXN       (1UL << 54)

static u64 l1_table[512] CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
static u64 l2_low[512]   CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
static u64 l2_high[512]  CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
static u64 l3_first[512] CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
#define PTE_PAGE      (1UL << 1)   /* level 3 page descriptor */

void cz_mmu_init(void)
{
    /* .pagetables is NOLOAD and not part of .bss: clear explicitly. */
    for (int i = 0; i < 512; i++) { l1_table[i] = 0; l2_low[i] = 0; l2_high[i] = 0; l3_first[i] = 0; }

    /* First 2 MiB with 4 KiB pages so that page 0 can stay unmapped: NULL
     * pointer dereferences and calls through unresolved (weak/undefined,
     * value 0) symbols fault immediately instead of running firmware code. */
    for (u64 i = 1; i < 512; i++)
        l3_first[i] = (i << 12) | PTE_ATTR(ATTR_NORMAL) | PTE_SH_INNER | PTE_AF | PTE_PAGE | PTE_VALID;

    for (u64 i = 0; i < 512; i++) {
        u64 pa = i << 21;
        u64 d;
        if (pa < CZ_DMA_BASE)
            d = PTE_ATTR(ATTR_NORMAL) | PTE_SH_INNER;
        else if (pa < CZ_PERIPH_BASE)
            d = PTE_ATTR(ATTR_NC) | PTE_SH_INNER | PTE_PXN | PTE_UXN;
        else
            d = PTE_ATTR(ATTR_DEVICE) | PTE_PXN | PTE_UXN;
        l2_low[i] = pa | d | PTE_AF | PTE_BLOCK | PTE_VALID;
    }
    l2_low[0] = (u64)(uintptr_t)l3_first | PTE_TABLE | PTE_VALID;
    /* 0x40000000: local peripherals (first 2 MiB only) */
    l2_high[0] = CZ_LOCAL_BASE | PTE_ATTR(ATTR_DEVICE) | PTE_PXN | PTE_UXN | PTE_AF | PTE_BLOCK | PTE_VALID;

    l1_table[0] = (u64)(uintptr_t)l2_low | PTE_TABLE | PTE_VALID;
    l1_table[1] = (u64)(uintptr_t)l2_high | PTE_TABLE | PTE_VALID;

    /* The tables were written with the MMU (and so the D-cache) off, straight
     * to RAM, but the walker below uses cacheable (WBWA) accesses: drop any
     * stale line for them first (as Linux arm64 head.S does).  DC IVAC works
     * with the MMU off (VA == PA). */
    for (uintptr_t a = (uintptr_t)l3_first; a < (uintptr_t)l3_first + sizeof(l3_first); a += 64)
        __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    for (uintptr_t a = (uintptr_t)l2_high; a < (uintptr_t)l2_high + sizeof(l2_high); a += 64)
        __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    for (uintptr_t a = (uintptr_t)l2_low; a < (uintptr_t)l2_low + sizeof(l2_low); a += 64)
        __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    for (uintptr_t a = (uintptr_t)l1_table; a < (uintptr_t)l1_table + sizeof(l1_table); a += 64)
        __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");

    u64 tcr = 32                 /* T0SZ: 4 GiB */
            | (1UL << 8)         /* IRGN0 WBWA */
            | (1UL << 10)        /* ORGN0 WBWA */
            | (3UL << 12)        /* SH0 inner shareable */
            | (0UL << 14)        /* TG0 4 KiB */
            | (1UL << 23)        /* EPD1: no TTBR1 walks */
            | (0UL << 32);       /* IPS 32 bit */

    __asm__ volatile(
        "msr mair_el1, %0\n"
        "msr tcr_el1, %1\n"
        "msr ttbr0_el1, %2\n"
        "dsb ish\n"
        "isb\n"
        "tlbi vmalle1\n"
        "dsb ish\n"
        "isb\n"
        :: "r"(MAIR_VALUE), "r"(tcr), "r"((u64)(uintptr_t)l1_table) : "memory");

    u64 sctlr;
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr |= (1UL << 0)    /* M: MMU */
           | (1UL << 2)    /* C: data cache */
           | (1UL << 12);  /* I: instruction cache */
    sctlr &= ~(1UL << 1);  /* A: no alignment faults */
    sctlr &= ~(1UL << 19); /* WXN off */
    __asm__ volatile("msr sctlr_el1, %0\n isb" :: "r"(sctlr) : "memory");
}

/* Level-2 descriptor for 2 MiB block i once the layout is known (cur = the
 * boot-time descriptor, kept when nothing changes). */
static u64 layout_desc(u64 i, uintptr_t ram, bool hw, u64 cur)
{
    u64 pa = i << 21;
    if (pa >= 0x20000000UL && pa < CZ_PERIPH_BASE)
        return 0;                                       /* no RAM there */
    if (hw && pa >= CZ_PV_BASE && pa + (1UL << 21) <= ram)
        return pa | PTE_ATTR(ATTR_NORMAL) | PTE_SH_INNER | PTE_AF | PTE_BLOCK | PTE_VALID;
    if (hw && ram && pa >= CZ_ALIGN_UP(ram, (uintptr_t)(1u << 21)) && pa < 0x20000000UL)
        return 0;                                       /* VideoCore RAM: not ours */
    return cur;
}

/* Called once after cz_platform_detect() (still single threaded, IRQs off).
 *  - hardware: the RAM between CZ_PV_BASE and the end of ARM memory is not
 *    needed for a PV window -> map it cacheable (second heap region); the
 *    VideoCore's RAM above the ARM split (gpu_mem) is unmapped so nothing
 *    (not even a speculative access) touches it as Normal memory.  QEMU keeps
 *    its VC RAM mapped non-cacheable (the soc self test uses it).
 *  - everywhere: 0x20000000-0x3F000000 holds no RAM on a 512 MiB part; unmap
 *    it so stray pointers fault instead of aliasing RAM.
 * Changing the memory type of a live block needs break-before-make (ARM ARM
 * "TLB maintenance requirements and break-before-make"): write an invalid
 * entry, TLBI, then the new descriptor.  Block 0/1 (code, stacks, tables)
 * never change, so running through this is safe. */
void cz_mmu_apply_layout(void)
{
    static u64 next[512];
    uintptr_t ram = cz_arm_ram_size();
    bool hw = cz_platform() == CZ_PLATFORM_HW;
    bool broke = false;
    for (u64 i = 1; i < 512; i++) {
        next[i] = layout_desc(i, ram, hw, l2_low[i]);
        if (next[i] != l2_low[i] && l2_low[i]) {
            l2_low[i] = 0;                              /* break */
            broke = true;
        }
    }
    if (broke)
        __asm__ volatile("dsb ishst\n tlbi vmalle1\n dsb ish\n isb" ::: "memory");
    for (u64 i = 1; i < 512; i++)
        l2_low[i] = next[i];                            /* make */
    __asm__ volatile("dsb ishst\n tlbi vmalle1\n dsb ish\n isb" ::: "memory");
}

/* The spin table is in page 0, which stays unmapped to trap NULL pointers:
 * map it (non-cacheable: the parked cores read RAM directly) for the write.
 * An invalid entry is never cached in the TLB, so no TLBI before. */
void cz_mmu_release_cores(u64 entry, int ncores)
{
    volatile u64 *table = (volatile u64 *)(uintptr_t)0xd8;
    __asm__ volatile("" : "+r"(table));         /* no "NULL + offset" warnings */
    cz_irqflags_t f = cz_irq_save();
    l3_first[0] = PTE_ATTR(ATTR_NC) | PTE_SH_INNER | PTE_AF | PTE_PXN | PTE_UXN | PTE_PAGE | PTE_VALID;
    __asm__ volatile("dsb ishst\n isb" ::: "memory");
    for (int c = 1; c < ncores; c++)
        table[c] = entry;
    __asm__ volatile("dsb sy" ::: "memory");
    l3_first[0] = 0;
    __asm__ volatile("dsb ishst\n tlbi vmalle1is\n dsb ish\n isb\n sev" ::: "memory");
    cz_irq_restore(f);
}

/* ---- cache maintenance ---------------------------------------------------- */
static inline size_t dcache_line(void)
{
    u64 ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    return 4UL << ((ctr >> 16) & 0xF);
}

void cz_dcache_clean(const void *addr, size_t len)
{
    size_t line = dcache_line();
    uintptr_t p = (uintptr_t)addr & ~(line - 1), end = (uintptr_t)addr + len;
    for (; p < end; p += line)
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

void cz_dcache_invalidate(void *addr, size_t len)
{
    size_t line = dcache_line();
    uintptr_t p = (uintptr_t)addr & ~(line - 1), end = (uintptr_t)addr + len;
    for (; p < end; p += line)
        __asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

void cz_dcache_clean_invalidate(const void *addr, size_t len)
{
    size_t line = dcache_line();
    uintptr_t p = (uintptr_t)addr & ~(line - 1), end = (uintptr_t)addr + len;
    for (; p < end; p += line)
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

void cz_icache_sync(const void *addr, size_t len)
{
    cz_dcache_clean(addr, len);
    __asm__ volatile("ic ialluis\n dsb ish\n isb" ::: "memory");
}
