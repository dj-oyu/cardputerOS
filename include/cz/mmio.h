/* MMIO accessors and barriers for BCM2837/RP3A0 (Cortex-A53). */
#pragma once
#include <cz/types.h>

#define CZ_DMB()  __asm__ volatile("dmb sy" ::: "memory")
#define CZ_DSB()  __asm__ volatile("dsb sy" ::: "memory")
#define CZ_ISB()  __asm__ volatile("isb" ::: "memory")
#define CZ_WFI()  __asm__ volatile("wfi" ::: "memory")
#define CZ_WFE()  __asm__ volatile("wfe" ::: "memory")
#define CZ_SEV()  __asm__ volatile("sev" ::: "memory")
#define CZ_COMPILER_BARRIER() __asm__ volatile("" ::: "memory")

static inline u32 mmio_read32(uintptr_t addr) {
    u32 v = *(volatile u32 *)addr;
    return v;
}
static inline void mmio_write32(uintptr_t addr, u32 v) {
    *(volatile u32 *)addr = v;
}
static inline void mmio_set32(uintptr_t addr, u32 bits) { mmio_write32(addr, mmio_read32(addr) | bits); }
static inline void mmio_clr32(uintptr_t addr, u32 bits) { mmio_write32(addr, mmio_read32(addr) & ~bits); }
static inline void mmio_mask32(uintptr_t addr, u32 clear, u32 set) {
    mmio_write32(addr, (mmio_read32(addr) & ~clear) | set);
}
