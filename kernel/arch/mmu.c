/* Identity-mapped MMU setup with 2 MiB blocks (4 KiB granule, 32-bit VA).
 *
 *   0x00000000-0x00001000  unmapped (NULL trap; firmware armstub + spin tables
 *                          of the parked cores 1-3 at 0xd8-0xf0 live here; mapped
 *                          for a moment by cz_mmu_release_cores())
 *   0x00001000-0x1A000000  Normal, write-back cacheable (kernel + heap; only the
 *                          kernel's .text is executable)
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
 * Protection.  Everything here is EL1 only: ELF apps run at EL0 with tables
 * of their own (uspace.c) that share this part and cannot touch it.  For the
 * kernel itself: its code is read only, its constants are read only and not
 * executable, and all other memory is not executable, except where a loader or
 * compiler of the kernel asked for it with cz_exec_add() (the shader
 * and JavaScript JITs).  That memory is only ever executable for the kernel,
 * never for EL0.  The image is mapped with 4 KiB pages for that (IMG_L3
 * tables), in groups of 16 with the contiguous hint so they cost few TLB
 * entries.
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

#define PTE_RO        (1UL << 7)
#define PTE_CONT      (1UL << 52)
#define PTE_NX        (PTE_PXN | PTE_UXN)
#define IMG_L3        12           /* 4 KiB pages for the first 24 MiB (linker.ld checks) */

u64 l1_table[512] CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
static u64 l2_low[512]   CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
static u64 l2_high[512]  CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
static u64 l3_img[IMG_L3][512] CZ_ALIGNED(4096) __attribute__((section(".pagetables")));
#define PTE_PAGE      (1UL << 1)   /* level 3 page descriptor */

extern u8 __text_start[], __text_end[], __rodata_end[], __image_end[];

const u64 *cz_mmu_kernel_l1(void) { return l1_table; }

static void drop_lines(const void *p, size_t n)
{
    for (uintptr_t a = (uintptr_t)p; a < (uintptr_t)p + n; a += 64)
        __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
}

static u64 img_attr(u64 pa)
{
    if (pa >= (u64)(uintptr_t)__text_start && pa < (u64)(uintptr_t)__text_end)
        return PTE_RO | PTE_UXN;
    if (pa >= (u64)(uintptr_t)__text_end && pa < (u64)(uintptr_t)__rodata_end)
        return PTE_RO | PTE_NX;
    return PTE_NX;
}

/* No boundary of img_attr() inside [lo, hi): one attribute for all of it */
static bool img_uniform(u64 lo, u64 hi)
{
    u64 a = (u64)(uintptr_t)__text_start, b = (u64)(uintptr_t)__text_end, c = (u64)(uintptr_t)__rodata_end;
    return !(a > lo && a < hi) && !(b > lo && b < hi) && !(c > lo && c < hi);
}

/* The data cache is still off: every load and store here goes to RAM, so each
 * entry is written once and never read back. */
void cz_mmu_init(void)
{
    /* .pagetables is NOLOAD and not part of .bss: clear explicitly
     * (l2_low and l3_img are written in full below). */
    for (int i = 0; i < 512; i++) { l1_table[i] = 0; l2_high[i] = 0; }

    /* 4 KiB pages: the image's protection, and page 0 can stay unmapped: NULL
     * pointer dereferences and calls through unresolved (weak/undefined,
     * value 0) symbols fault immediately instead of running firmware code. */
    u64 *pg = &l3_img[0][0];
    for (u64 i = 0; i < IMG_L3 * 512; i += 16) {           /* 64 KiB runs */
        u64 lo = i << 12, hi = (i + 16) << 12;
        bool same = img_uniform(lo, hi);
        u64 d = PTE_ATTR(ATTR_NORMAL) | PTE_SH_INNER | PTE_AF | PTE_PAGE | PTE_VALID | (same ? img_attr(lo) : 0);
        /* not page 0, nor the heap behind the image: cz_exec_add() changes single pages there */
        if (same && i && hi <= (u64)(uintptr_t)__image_end)
            d |= PTE_CONT;
        for (u64 k = i ? 0 : 1; k < 16; k++)
            pg[i + k] = (lo + (k << 12)) | d | (same ? 0 : img_attr(lo + (k << 12)));
    }
    pg[0] = 0;

    for (u64 i = 0; i < 512; i++) {
        u64 pa = i << 21;
        u64 d;
        if (pa < CZ_DMA_BASE)
            d = PTE_ATTR(ATTR_NORMAL) | PTE_SH_INNER | PTE_NX;
        else if (pa < CZ_PERIPH_BASE)
            d = PTE_ATTR(ATTR_NC) | PTE_SH_INNER | PTE_PXN | PTE_UXN;
        else
            d = PTE_ATTR(ATTR_DEVICE) | PTE_PXN | PTE_UXN;
        l2_low[i] = pa | d | PTE_AF | PTE_BLOCK | PTE_VALID;
    }
    for (int i = 0; i < IMG_L3; i++)
        l2_low[i] = (u64)(uintptr_t)l3_img[i] | PTE_TABLE | PTE_VALID;
    /* 0x40000000: local peripherals (first 2 MiB only) */
    l2_high[0] = CZ_LOCAL_BASE | PTE_ATTR(ATTR_DEVICE) | PTE_PXN | PTE_UXN | PTE_AF | PTE_BLOCK | PTE_VALID;

    l1_table[0] = (u64)(uintptr_t)l2_low | PTE_TABLE | PTE_VALID;
    l1_table[1] = (u64)(uintptr_t)l2_high | PTE_TABLE | PTE_VALID;

    /* The tables were written with the MMU (and so the D-cache) off, straight
     * to RAM, but the walker below uses cacheable (WBWA) accesses: drop any
     * stale line for them first (as Linux arm64 head.S does).  DC IVAC works
     * with the MMU off (VA == PA). */
    drop_lines(l3_img, sizeof(l3_img));
    drop_lines(l2_high, sizeof(l2_high));
    drop_lines(l2_low, sizeof(l2_low));
    drop_lines(l1_table, sizeof(l1_table));

    u64 tcr = 25                 /* T0SZ: 39 bits (the walk starts at level 1; apps are above 4 GiB) */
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
    sctlr &= ~(1UL << 19); /* no WXN: cz_exec_add() makes memory of the heap executable */
    /* EL0 (ELF apps): DC ZVA works (memset uses it); cache maintenance, CTR_EL0,
     * WFI / WFE and the interrupt masks trap */
    sctlr |= 1UL << 14;
    sctlr &= ~((1UL << 26) | (1UL << 15) | (1UL << 9) | (1UL << 16) | (1UL << 18));
    /* no timers, counters, performance monitors or debug channel for EL0 */
    __asm__ volatile("msr cntkctl_el1, xzr\n msr pmuserenr_el0, xzr\n msr mdscr_el1, %0" :: "r"(1UL << 12));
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
        return pa | PTE_ATTR(ATTR_NORMAL) | PTE_SH_INNER | PTE_NX | PTE_AF | PTE_BLOCK | PTE_VALID;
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
 * entry, TLBI, then the new descriptor.  The image's blocks (code, stacks,
 * tables) never change, so running through this is safe. */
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

/* ---- code made at run time -------------------------------------------------
 * Only the permission of a live descriptor changes, not its size or memory
 * type, so there is no break-before-make: other code in the same block keeps
 * running, also on the worker cores.  Blocks and pages are counted, because
 * several pieces of code may share one. */
static u32 exec_blk[512];                       /* 2 MiB blocks (l2_low) */
static u32 exec_pg[IMG_L3 * 512];               /* 4 KiB pages below 24 MiB (l3_img) */

static u32 exec_lock;                           /* scripts on several cores can publish code in the same 2 MiB block */
static void exec_change(const void *addr, size_t len, int d)
{
    if (!len)
        return;
    uintptr_t p = (uintptr_t)addr, end = p + len;
    if (p < (uintptr_t)__image_end || end < p || end > CZ_PERIPH_BASE)
        cz_panic("cz_exec: %p + %zu is not heap memory", addr, len);
    bool changed = false;
    cz_irqflags_t f = cz__spin_lock(&exec_lock);
    while (p < end) {
        bool pg = p < IMG_L3 * (1ul << 21);
        int shift = pg ? 12 : 21;
        u32 *n = pg ? &exec_pg[p >> 12] : &exec_blk[p >> 21];
        volatile u64 *e = pg ? &l3_img[0][p >> 12] : &l2_low[p >> 21];
        if (d < 0 && !*n)
            cz_panic("cz_exec_remove: %p was not added", addr);
        u32 was = *n;
        *n = was + (u32)d;
        if (!was || !*n) {
            *e = *n ? *e & ~PTE_PXN : *e | PTE_PXN;
            changed = true;
        }
        p = ((p >> shift) + 1) << shift;
    }
    if (changed)
        __asm__ volatile("dsb ishst\n tlbi vmalle1is\n dsb ish\n isb" ::: "memory");
    cz__spin_unlock(&exec_lock, f);
}

void cz_exec_add(const void *addr, size_t len) { exec_change(addr, len, 1); }
void cz_exec_remove(const void *addr, size_t len) { exec_change(addr, len, -1); }

/* The spin table is in page 0, which stays unmapped to trap NULL pointers:
 * map it (non-cacheable: the parked cores read RAM directly) for the write.
 * An invalid entry is never cached in the TLB, so no TLBI before. */
void cz_mmu_release_cores(uintptr_t table, u64 entry)
{
    cz_irqflags_t f = cz_irq_save();
    l3_img[0][0] = PTE_ATTR(ATTR_NC) | PTE_SH_INNER | PTE_NX | PTE_AF | PTE_PAGE | PTE_VALID;
    __asm__ volatile("dsb ishst\n isb" ::: "memory");
    for (uintptr_t core = 1; core < 4; core++)
        __asm__ volatile("str %0, [%1]" :: "r"(entry), "r"(table + 8 * core) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    l3_img[0][0] = 0;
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

void cz_icache_sync(const void *addr, size_t len)
{
    u64 ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t dline = 4UL << ((ctr >> 16) & 0xF), iline = 4UL << (ctr & 0xF);
    uintptr_t end = (uintptr_t)addr + len, p;
    for (p = (uintptr_t)addr & ~(dline - 1); p < end; p += dline)
        __asm__ volatile("dc cvau, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
    for (p = (uintptr_t)addr & ~(iline - 1); p < end; p += iline)
        __asm__ volatile("ic ivau, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb ish\n\tisb" ::: "memory");
}

void cz_dcache_clean_invalidate(const void *addr, size_t len)
{
    size_t line = dcache_line();
    uintptr_t p = (uintptr_t)addr & ~(line - 1), end = (uintptr_t)addr + len;
    for (; p < end; p += line)
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
