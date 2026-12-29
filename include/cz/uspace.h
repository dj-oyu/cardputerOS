/* User address spaces and EL0 execution (owner: kernel/arch/uspace.c).
 *
 * The kernel, its drivers and the built-in apps run at EL1 in one identity
 * mapped address space.  An ELF app (services/elf) runs at EL0 in a space of
 * its own: a translation table that shares the kernel's part, which EL0
 * cannot read, write or execute, and maps the app's pages from
 * CZ_USER_BASE up.  The kernel's own table does not map them, so a kernel
 * pointer that came from an app unchecked faults instead of working.
 *
 * A thread enters EL0 with cz_user_run() and comes back at the next
 * exception (system call, fault, interrupt), on its own kernel stack, like
 * from a function call. */
#pragma once
#include <cz/kernel.h>
#include <cz/resident.h>
#include <cz/types.h>

#define CZ_USER_BASE  0x100000000UL       /* 1 GiB above the 4 GiB the kernel uses */
#define CZ_USER_END   0x140000000UL
#define CZ_PAGE       4096u

enum { CZ_PROT_R = 1, CZ_PROT_W = 2, CZ_PROT_X = 4,      /* never W and X together */
       CZ_PROT_NC = 8 };          /* memory of cz_dma_alloc(): not cached, as the kernel maps it */

typedef struct cz_uspace cz_uspace_t;
cz_uspace_t *cz_uspace_create(void);      /* NULL: no memory, or too many (255) */
void cz_uspace_destroy(cz_uspace_t *us);  /* not while a thread is in cz_user_run() with it */
/* Map [va, va + size) to the kernel memory at mem (cacheable RAM, or the
 * DMA pool with CZ_PROT_NC and never without), whole pages.
 * -CZ_EINVAL: not aligned, outside the user range, W + X, or already mapped. */
int  cz_uspace_map(cz_uspace_t *us, uintptr_t va, const void *mem, size_t size, int prot);
void cz_uspace_unmap(cz_uspace_t *us, uintptr_t va, size_t size);
/* Make code written to [mem, mem + size) executable at any address it is mapped to. */
void cz_uspace_code_sync(const void *mem, size_t size);

/* CPU state of a thread while it is not in EL0 (layout known to vectors.S). */
typedef struct {
    u64 x[31];
    u64 sp, pc, pstate;                   /* pstate: only NZCV is taken from it */
    u64 esr, far;                         /* of the last exception */
    u64 tpidr;                            /* TPIDR_EL0 */
    u64 ttbr;                             /* cz_user_init() */
    u64 ksp;                              /* private to cz_user_run() */
    u64 fpcr, fpsr, rsv;
    unsigned __int128 q[32];
} cz_uctx_t;

void cz_user_init(cz_uctx_t *c, cz_uspace_t *us, uintptr_t pc, uintptr_t sp, u64 arg);
enum { CZ_UEXIT_SYNC = 0, CZ_UEXIT_IRQ = 1, CZ_UEXIT_FIQ = 2, CZ_UEXIT_SERROR = 3 };
/* Run EL0 code until the next exception.  Interrupts are handled before it
 * returns.  Returns CZ_UEXIT_*. */
int  cz_user_run(cz_uctx_t *c);

#ifdef CZ_POOL_RESIDENT
/* A thread whose EL0 part goes to a worker core while it computes (kernel/core/away.c).  The thread waits meanwhile, so
 * the code is on one core at a time, and system calls and faults are dealt with on core 0 as always.  Where the kernel reads
 * the memory of an app for another of its threads, that app may be changing it at the same moment: look at a copy. */
typedef struct {                          /* one per thread, zero at first */
    cz_resident_t r;
    cz_uctx_t *c;
    cz_timer_t tick;                      /* at home nothing else might interrupt it */
    u64  since, busy;                     /* in EL0 since the last call; since the last one that may block */
    int  why;
    u32  shorts, trips;
    bool keen, armed, away, cancel;
} cz_user_trip_t;

/* Like cz_user_run(), here or on a worker of group g (without a queue).  CZ_UEXIT_IRQ: nothing happened. */
int  cz_user_go(cz_user_trip_t *t, cz_uctx_t *c, cz_group_t *g);
/* Before a system call is served; blocks: others may run meanwhile. */
void cz_user_call(cz_user_trip_t *t, bool blocks, bool sleeps);   /* not sleeps: its timer stays */
/* It comes home at once, and stays there.  Any thread. */
void cz_user_cancel(cz_user_trip_t *t);
bool cz_user_hog(const cz_user_trip_t *t, u32 ms);   /* away, and without a call that may block for so long */
void cz_user_end(cz_user_trip_t *t);      /* the thread, before *t goes */
#endif
