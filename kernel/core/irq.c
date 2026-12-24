/* Interrupt controller: BCM2835 ARM control (GPU IRQs) behind the BCM2836
 * per-core local controller.  All GPU interrupts are routed to core 0.   */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include "../arch/arch.h"

#define ARMCTRL        (CZ_PERIPH_BASE + 0xB200)
#define IRQ_BASIC      (ARMCTRL + 0x00)
#define IRQ_PEND1      (ARMCTRL + 0x04)
#define IRQ_PEND2      (ARMCTRL + 0x08)
#define IRQ_EN1        (ARMCTRL + 0x10)
#define IRQ_EN2        (ARMCTRL + 0x14)
#define IRQ_ENB        (ARMCTRL + 0x18)
#define IRQ_DIS1       (ARMCTRL + 0x1C)
#define IRQ_DIS2       (ARMCTRL + 0x20)
#define IRQ_DISB       (ARMCTRL + 0x24)

#define LOCAL_GPU_ROUTE   (CZ_LOCAL_BASE + 0x0C)
#define LOCAL_TIMER_CTL0  (CZ_LOCAL_BASE + 0x40)
#define LOCAL_MBOX_CTL0   (CZ_LOCAL_BASE + 0x50)
#define LOCAL_IRQ_SRC0    (CZ_LOCAL_BASE + 0x60)

struct irq_slot { cz_irq_handler_t fn; void *arg; };
static struct irq_slot handlers[CZ_IRQ_MAX];
static u32 en_mask[3];   /* bank1, bank2, basic */
static u32 spurious;
static u32 counts[CZ_IRQ_MAX];
static u64 total;

u32 cz_irq_count(int irq) { return irq >= 0 && irq < CZ_IRQ_MAX ? counts[irq] : 0; }
u64 cz_irq_total(void) { return total; }
u32 cz_irq_spurious(void) { return spurious; }

void cz__irq_enter(void);
void cz__irq_exit(void);

void cz_irq_enable(int irq)
{
    if (irq < 0)
        return;
    cz_irqflags_t f = cz_irq_save();
    if (irq < 32) { en_mask[0] |= 1u << irq; mmio_write32(IRQ_EN1, 1u << irq); }
    else if (irq < 64) { en_mask[1] |= 1u << (irq - 32); mmio_write32(IRQ_EN2, 1u << (irq - 32)); }
    else if (irq < 72) { en_mask[2] |= 1u << (irq - 64); mmio_write32(IRQ_ENB, 1u << (irq - 64)); }
    else if (irq >= 96 && irq < 100) mmio_set32(LOCAL_TIMER_CTL0, 1u << (irq - 96));
    else if (irq == CZ_IRQ_LOCAL_MBOX0) mmio_set32(LOCAL_MBOX_CTL0, 1);
    cz_irq_restore(f);
}

void cz_irq_disable(int irq)
{
    if (irq < 0)
        return;
    cz_irqflags_t f = cz_irq_save();
    if (irq < 32) { en_mask[0] &= ~(1u << irq); mmio_write32(IRQ_DIS1, 1u << irq); }
    else if (irq < 64) { en_mask[1] &= ~(1u << (irq - 32)); mmio_write32(IRQ_DIS2, 1u << (irq - 32)); }
    else if (irq < 72) { en_mask[2] &= ~(1u << (irq - 64)); mmio_write32(IRQ_DISB, 1u << (irq - 64)); }
    else if (irq >= 96 && irq < 100) mmio_clr32(LOCAL_TIMER_CTL0, 1u << (irq - 96));
    else if (irq == CZ_IRQ_LOCAL_MBOX0) mmio_clr32(LOCAL_MBOX_CTL0, 1);
    cz_irq_restore(f);
}

int cz_irq_register(int irq, cz_irq_handler_t h, void *arg)
{
    if (irq < 0 || irq >= CZ_IRQ_MAX || !h)
        return -CZ_EINVAL;
    cz_irqflags_t f = cz_irq_save();
    if (handlers[irq].fn && (handlers[irq].fn != h || handlers[irq].arg != arg))
        CZ_LOGW("irq", "irq %d: handler %p replaced by %p", irq, handlers[irq].fn, h);
    handlers[irq].fn = h;
    handlers[irq].arg = arg;
    cz_irq_restore(f);
    cz_irq_enable(irq);
    return 0;
}

void cz_irq_unregister(int irq)
{
    if (irq < 0 || irq >= CZ_IRQ_MAX)
        return;
    cz_irqflags_t f = cz_irq_save();
    cz_irq_disable(irq);
    handlers[irq].fn = NULL;
    handlers[irq].arg = NULL;
    cz_irq_restore(f);
}

static inline void call(int irq)
{
    counts[irq]++;
    total++;
    if (handlers[irq].fn) {
        handlers[irq].fn(irq, handlers[irq].arg);
    } else {
        spurious++;
        cz_irq_disable(irq);
    }
}

void cz_irq_dispatch(void)
{
    cz__irq_enter();
    u32 src = mmio_read32(LOCAL_IRQ_SRC0);
    if (src & (1u << 3))
        call(CZ_IRQ_LOCAL_CNTV);
    if (src & (1u << 4))
        call(CZ_IRQ_LOCAL_MBOX0);
    if (src & (1u << 8)) {
        u32 p1 = mmio_read32(IRQ_PEND1) & en_mask[0];
        u32 p2 = mmio_read32(IRQ_PEND2) & en_mask[1];
        u32 pb = mmio_read32(IRQ_BASIC) & 0xFF & en_mask[2];
        while (p1) { int b = __builtin_ctz(p1); p1 &= p1 - 1; call(b); }
        while (p2) { int b = __builtin_ctz(p2); p2 &= p2 - 1; call(32 + b); }
        while (pb) { int b = __builtin_ctz(pb); pb &= pb - 1; call(64 + b); }
    }
    cz__irq_exit();
}

void cz_fiq_dispatch(struct cz_regs *r)
{
#ifdef CZ_STALLCHECK
    void cz__stallcheck_fiq(struct cz_regs *r);
    cz__stallcheck_fiq(r);
#else
    cz__guard_fiq(r);
#endif
}

void cz_irq_init(void)
{
    mmio_write32(IRQ_DIS1, 0xFFFFFFFF);
    mmio_write32(IRQ_DIS2, 0xFFFFFFFF);
    mmio_write32(IRQ_DISB, 0xFF);
    mmio_write32(LOCAL_GPU_ROUTE, 0);   /* GPU IRQ -> core 0 */
}
