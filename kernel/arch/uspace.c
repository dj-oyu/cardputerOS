/* User address spaces: see include/cz/uspace.h.
 *
 * A space is a level-1 table (39-bit addresses: 512 entries of 1 GiB).
 * Entries 0 and 1 are the kernel's own level-2 tables (all of it EL1 only,
 * mmu.c), entry CZ_USER_BASE >> 30 is the app's level-2 table, below it
 * 4 KiB pages.  The app's pages are not global: each space has an ASID, so
 * going in and out of EL0 needs no TLB flush. */
#include <cz/uspace.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <string.h>
#include "arch.h"

#define PTE_VALID    (1UL << 0)
#define PTE_TABLE    (3UL << 0)
#define PTE_PAGE     (3UL << 0)
#define PTE_NORMAL   (1UL << 2)            /* MAIR index 1 (mmu.c) */
#define PTE_NC       (2UL << 2)            /* MAIR index 2 */
#define PTE_EL0      (1UL << 6)
#define PTE_RO       (1UL << 7)
#define PTE_SH_INNER (3UL << 8)
#define PTE_AF       (1UL << 10)
#define PTE_NG       (1UL << 11)
#define PTE_PXN      (1UL << 53)
#define PTE_UXN      (1UL << 54)
#define PTE_ADDR     0x0000FFFFFFFFF000UL

#define USER_L1      (CZ_USER_BASE >> 30)
_Static_assert(CZ_USER_END - CZ_USER_BASE == 1UL << 30, "the user range is one level-1 entry");

struct cz_uspace {
    u64 *l1, *l2;
    u32  asid;
};

static u32 asids[8] = { 1 };               /* bit set = in use; 0 is the kernel's */

static u64 *table_alloc(void)
{
    u64 *t = cz_memalign(CZ_PAGE, CZ_PAGE);
    if (t)
        memset(t, 0, CZ_PAGE);
    return t;
}

static void flush(const cz_uspace_t *us)
{
    __asm__ volatile("dsb ishst\n tlbi aside1is, %0\n dsb ish\n isb" :: "r"((u64)us->asid << 48) : "memory");
}

cz_uspace_t *cz_uspace_create(void)
{
    cz_uspace_t *us = cz_calloc(1, sizeof(*us));
    if (!us)
        return NULL;
    us->l1 = table_alloc();
    us->l2 = table_alloc();
    for (u32 i = 1; i < 256 && !us->asid; i++)
        if (!(asids[i / 32] & (1u << (i % 32))))
            us->asid = i;
    if (!us->l1 || !us->l2 || !us->asid) {
        cz_free(us->l1);
        cz_free(us->l2);
        cz_free(us);
        return NULL;
    }
    asids[us->asid / 32] |= 1u << (us->asid % 32);
    const u64 *k = cz_mmu_kernel_l1();
    us->l1[0] = k[0];
    us->l1[1] = k[1];
    us->l1[USER_L1] = (u64)(uintptr_t)us->l2 | PTE_TABLE;
    __asm__ volatile("dsb ishst" ::: "memory");
    return us;
}

void cz_uspace_destroy(cz_uspace_t *us)
{
    if (!us)
        return;
    us->l1[USER_L1] = 0;
    flush(us);
    asids[us->asid / 32] &= ~(1u << (us->asid % 32));
    for (int i = 0; i < 512; i++)
        if (us->l2[i])
            cz_free((void *)(uintptr_t)(us->l2[i] & PTE_ADDR));
    cz_free(us->l2);
    cz_free(us->l1);
    cz_free(us);
}

static u64 *pte_of(cz_uspace_t *us, uintptr_t va, bool create)
{
    u64 *e = &us->l2[(va >> 21) & 511];
    if (!*e) {
        u64 *t = create ? table_alloc() : NULL;
        if (!t)
            return NULL;
        *e = (u64)(uintptr_t)t | PTE_TABLE;
    }
    return (u64 *)(uintptr_t)(*e & PTE_ADDR) + ((va >> 12) & 511);
}

static bool range_ok(uintptr_t va, size_t size)
{
    return !((va | size) & (CZ_PAGE - 1)) && size && va >= CZ_USER_BASE && va < CZ_USER_END &&
           size <= CZ_USER_END - va;
}

int cz_uspace_map(cz_uspace_t *us, uintptr_t va, const void *mem, size_t size, int prot)
{
    if (!range_ok(va, size) || ((uintptr_t)mem & (CZ_PAGE - 1)) || !(prot & CZ_PROT_R) ||
        (prot & (CZ_PROT_W | CZ_PROT_X)) == (CZ_PROT_W | CZ_PROT_X))
        return -CZ_EINVAL;
    u64 attr = PTE_PAGE | (prot & CZ_PROT_NC ? PTE_NC : PTE_NORMAL) | PTE_EL0 | PTE_SH_INNER | PTE_AF | PTE_NG | PTE_PXN;
    if (!(prot & CZ_PROT_W))
        attr |= PTE_RO;
    if (!(prot & CZ_PROT_X))
        attr |= PTE_UXN;
    for (size_t o = 0; o < size; o += CZ_PAGE) {
        u64 *p = pte_of(us, va + o, true);
        if (!p || *p) {
            if (o)
                cz_uspace_unmap(us, va, o);
            return p ? -CZ_EINVAL : -CZ_ENOMEM;
        }
        *p = ((uintptr_t)mem + o) | attr;
    }
    __asm__ volatile("dsb ishst\n isb" ::: "memory");
    return 0;
}

void cz_uspace_unmap(cz_uspace_t *us, uintptr_t va, size_t size)
{
    if (!range_ok(va, size))
        return;
    for (size_t o = 0; o < size; o += CZ_PAGE) {
        u64 *p = pte_of(us, va + o, false);
        if (p)
            *p = 0;
    }
    flush(us);
}

void cz_uspace_code_sync(const void *mem, size_t size)
{
    /* The code runs at another address than it was written at, and the
     * Cortex-A53's instruction cache is VIPT: IC IVAU by the kernel's address
     * may miss lines of the app's.  Clean by address, invalidate all. */
    cz_icache_sync(mem, size);
    __asm__ volatile("ic ialluis\n dsb ish\n isb" ::: "memory");
}

void cz_user_init(cz_uctx_t *c, cz_uspace_t *us, uintptr_t pc, uintptr_t sp, u64 arg)
{
    memset(c, 0, sizeof(*c));
    c->pc = pc;
    c->sp = sp;
    c->x[0] = arg;
    c->ttbr = (u64)(uintptr_t)us->l1 | (u64)us->asid << 48;
}

int cz_arch_user_run(cz_uctx_t *c);
int cz__user_run_masked(cz_uctx_t *c);      /* away.c: on a worker */

_Static_assert(offsetof(cz_uctx_t, sp) == 248 && offsetof(cz_uctx_t, esr) == 272 && offsetof(cz_uctx_t, tpidr) == 288 &&
               offsetof(cz_uctx_t, ttbr) == 296 && offsetof(cz_uctx_t, ksp) == 304 &&
               offsetof(cz_uctx_t, fpcr) == 312 && offsetof(cz_uctx_t, q) == 336, "vectors.S");

int cz__user_run_masked(cz_uctx_t *c)
{
    /* EL0t, AArch64, IRQ + FIQ on whatever the saved value says */
    c->pstate = (c->pstate & 0xF0000000UL) | 0x300;
    return cz_arch_user_run(c);
}

int cz_user_run(cz_uctx_t *c)
{
    int why = cz__user_run_masked(c);
    __asm__ volatile("msr daifclr, #3\n isb" ::: "memory");      /* a pending interrupt runs here */
    return why;
}
