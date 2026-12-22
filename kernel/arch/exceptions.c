/* Fatal exception reporting. */
#include <cz/kernel.h>
#include <cz/elfapp.h>
#include <stdio.h>
#include "arch.h"

static const char *const kind_names[] = {
    "SYNC (thread)", "IRQ?", "FIQ?", "SERROR (thread)",
    "SYNC (in handler)", "IRQ (in handler)", "FIQ (in handler)", "SERROR (in handler)", "lower-EL vector",
};

static const char *ec_name(u32 ec)
{
    switch (ec) {
    case 0x00: return "unknown/undefined instruction";
    case 0x07: return "FP/SIMD access trap";
    case 0x0e: return "illegal execution state";
    case 0x15: return "SVC";
    case 0x18: return "MSR/MRS trap";
    case 0x20: case 0x21: return "instruction abort";
    case 0x22: return "PC alignment fault";
    case 0x24: case 0x25: return "data abort";
    case 0x26: return "SP alignment fault";
    case 0x2c: return "FP exception";
    case 0x2f: return "SError";
    case 0x3c: return "BRK";
    default: return "?";
    }
}

/* registers and backtrace to the console */
void cz_dump_regs(const struct cz_regs *r)
{
    u32 ec = (u32)(r->esr >> 26) & 0x3f;
    cz_printk("ESR=%016llx (%s)  FAR=%016llx\n", (unsigned long long)r->esr, ec_name(ec),
              (unsigned long long)r->far);
    cz_printk("ELR=%016llx  SPSR=%016llx  SP_EL0=%016llx\n", (unsigned long long)r->elr,
              (unsigned long long)r->spsr, (unsigned long long)r->sp_el0);
    for (int i = 0; i < 31; i += 2) {
        if (i == 30)
            cz_printk("x30=%016llx\n", (unsigned long long)r->x[30]);
        else
            cz_printk("x%-2d=%016llx  x%-2d=%016llx\n", i, (unsigned long long)r->x[i], i + 1,
                      (unsigned long long)r->x[i + 1]);
    }
    /* frame-pointer backtrace (threads are compiled with frame pointers) */
    u64 bt[18];
    int nbt = 0;
    bt[nbt++] = r->elr;
    bt[nbt++] = r->x[30];                  /* the caller, if the fault is in a leaf function */
    cz_printk("backtrace: %016llx", (unsigned long long)r->elr);
    const u64 *fp = (const u64 *)r->x[29];
    for (int i = 0; i < 16 && ((u64)fp & 7) == 0 && (u64)fp >= 0x1000 && (u64)fp < 0x1FFFFFF0ULL; i++) {
        cz_printk(" %016llx", (unsigned long long)fp[1]);
        bt[nbt++] = fp[1];
        fp = (const u64 *)fp[0];
    }
    cz_printk("\n");
    /* code of an ELF app from /sd/apps: its offset in FILE.debug.elf (addr2line) */
    char where[48];
    for (int i = 0; i < nbt; i++)
        if (cz_elfapp_where((uintptr_t)bt[i], where, sizeof where))
            cz_printk("%s %016llx = %s\n", i == 0 ? "pc " : i == 1 ? "x30" : "   ", (unsigned long long)bt[i], where);
}

void cz_exception_fatal(struct cz_regs *r, int kind)
{
    u32 ec = (u32)(r->esr >> 26) & 0x3f;
    char where[48], pc_app[64] = "";
    cz_printk("\n\n*** CPU EXCEPTION: %s ***\n", kind < 9 ? kind_names[kind] : "?");
    cz_dump_regs(r);
    if (kind == 0 && cz__guard_contain(r))
        return;                             /* only the app ends */
    if (cz_elfapp_where((uintptr_t)r->elr, where, sizeof where))
        snprintf(pc_app, sizeof pc_app, " (%s)", where);
    cz_thread_t *t = cz_thread_self();
    const char *what = ec_name(ec);
    if ((ec == 0x24 || ec == 0x25 || ec == 0x20 || ec == 0x21) && r->far < 0x1000)
        what = ec >= 0x24 ? "NULL pointer access" : "call through NULL / unresolved symbol";
    cz_panic("CPU exception %s: %s at PC=%llx%s FAR=%llx in thread '%s'",
             kind < 9 ? kind_names[kind] : "?", what, (unsigned long long)r->elr, pc_app,
             (unsigned long long)r->far, t ? cz_thread_name(t) : "?");
}
