/* BCM2837 GPIO: function select, pulls (GPPUD/GPPUDCLK sequence), level
 * read/write and edge/level detect interrupts dispatched to per-pin
 * callbacks.  Bank interrupts: 49 (pins 0-27), 50 (28-45), 51 (46-53).   */
#include <cz/kernel.h>
#include <cz/soc.h>
#include "soc_priv.h"

#define GPIO_BASE       SOC_PERIPH(0x200000)
#define GPFSEL(n)       (GPIO_BASE + 0x00 + (n) * 4)
#define GPSET(n)        (GPIO_BASE + 0x1C + (n) * 4)
#define GPCLR(n)        (GPIO_BASE + 0x28 + (n) * 4)
#define GPLEV(n)        (GPIO_BASE + 0x34 + (n) * 4)
#define GPEDS(n)        (GPIO_BASE + 0x40 + (n) * 4)
#define GPREN(n)        (GPIO_BASE + 0x4C + (n) * 4)
#define GPFEN(n)        (GPIO_BASE + 0x58 + (n) * 4)
#define GPHEN(n)        (GPIO_BASE + 0x64 + (n) * 4)
#define GPLEN(n)        (GPIO_BASE + 0x70 + (n) * 4)
#define GPPUD           (GPIO_BASE + 0x94)
#define GPPUDCLK(n)     (GPIO_BASE + 0x98 + (n) * 4)

#define NPINS 54
#define IRQ_BANK2 51

static struct {
    cz_gpio_cb_t cb[NPINS];
    void        *arg[NPINS];
    u8           mode[NPINS];       /* CZ_EDGE_* / CZ_LEVEL_* bits */
    u32          enabled[2];        /* pins with a detect configured */
    bool         irq_registered[3];
    u32          irq_count;
} g;

void cz_gpio_fsel(unsigned pin, unsigned fn)
{
    if (pin >= NPINS)
        return;
    uintptr_t reg = GPFSEL(pin / 10);
    unsigned shift = (pin % 10) * 3;
    cz_irqflags_t f = cz_irq_save();
    u32 v = soc_rd(reg);
    v = (v & ~(7u << shift)) | ((fn & 7u) << shift);
    soc_wr(reg, v);
    cz_irq_restore(f);
}

unsigned cz_gpio_get_fsel(unsigned pin)
{
    if (pin >= NPINS)
        return 0;
    return (soc_rd(GPFSEL(pin / 10)) >> ((pin % 10) * 3)) & 7u;
}

void cz_gpio_pull(unsigned pin, unsigned pull)
{
    if (pin >= NPINS || pull > CZ_PULL_UP)
        return;
    /* BCM2835/2837 sequence: write GPPUD, wait 150 cycles, clock it into the
     * pin with GPPUDCLK, wait 150 cycles, remove both. (1 us >> 150 cycles) */
    cz_irqflags_t f = cz_irq_save();
    soc_wr(GPPUD, pull);
    cz_delay_us(2);
    soc_wr(GPPUDCLK(pin / 32), 1u << (pin % 32));
    cz_delay_us(2);
    soc_wr(GPPUD, 0);
    soc_wr(GPPUDCLK(pin / 32), 0);
    cz_irq_restore(f);
}

void cz_gpio_write(unsigned pin, bool v)
{
    if (pin >= NPINS)
        return;
    if (v)
        soc_wr(GPSET(pin / 32), 1u << (pin % 32));
    else
        soc_wr(GPCLR(pin / 32), 1u << (pin % 32));
}

bool cz_gpio_read(unsigned pin)
{
    if (pin >= NPINS)
        return false;
    return (soc_rd(GPLEV(pin / 32)) >> (pin % 32)) & 1u;
}

/* Program the detect enables of one pin. IRQs must be masked. */
static void set_detect(unsigned pin, unsigned mode)
{
    unsigned r = pin / 32;
    u32 bit = 1u << (pin % 32);
    struct { uintptr_t reg; unsigned flag; } map[] = {
        { GPREN(r), CZ_EDGE_RISING }, { GPFEN(r), CZ_EDGE_FALLING },
        { GPHEN(r), CZ_LEVEL_HIGH },  { GPLEN(r), CZ_LEVEL_LOW },
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(map); i++) {
        u32 v = soc_rd(map[i].reg);
        u32 nv = (mode & map[i].flag) ? (v | bit) : (v & ~bit);
        if (nv != v)
            soc_wr(map[i].reg, nv);
    }
}

static void gpio_isr(int irq, void *arg)
{
    (void)irq; (void)arg;
    g.irq_count++;
    for (unsigned r = 0; r < 2; r++) {
        u32 ev = soc_rd(GPEDS(r)) & g.enabled[r];
        if (!ev)
            continue;
        /* one-shot level triggers: stop the detector before acking */
        for (u32 m = ev; m; m &= m - 1) {
            unsigned pin = r * 32 + (unsigned)__builtin_ctz(m);
            if (g.mode[pin] & (CZ_LEVEL_HIGH | CZ_LEVEL_LOW))
                set_detect(pin, g.mode[pin] & CZ_EDGE_BOTH);
        }
        soc_wr(GPEDS(r), ev);
        for (u32 m = ev; m; m &= m - 1) {
            unsigned pin = r * 32 + (unsigned)__builtin_ctz(m);
            if (g.cb[pin])
                g.cb[pin](pin, g.arg[pin]);
        }
    }
}

static int bank_irq(unsigned pin) { return pin < 28 ? CZ_IRQ_GPIO0 : pin < 46 ? CZ_IRQ_GPIO1 : IRQ_BANK2; }
static int bank_idx(unsigned pin) { return pin < 28 ? 0 : pin < 46 ? 1 : 2; }

int cz_gpio_irq(unsigned pin, unsigned edge, cz_gpio_cb_t cb, void *arg)
{
    if (pin >= NPINS)
        return -CZ_EINVAL;
    edge &= CZ_EDGE_BOTH | CZ_LEVEL_HIGH | CZ_LEVEL_LOW;
    if (edge && !cb)
        return -CZ_EINVAL;
    unsigned r = pin / 32;
    u32 bit = 1u << (pin % 32);
    cz_irqflags_t f = cz_irq_save();
    set_detect(pin, 0);
    soc_wr(GPEDS(r), bit);                  /* drop stale events */
    g.mode[pin] = (u8)edge;
    g.cb[pin] = edge ? cb : NULL;
    g.arg[pin] = arg;
    if (edge) {
        g.enabled[r] |= bit;
        set_detect(pin, edge);
    } else {
        g.enabled[r] &= ~bit;
    }
    cz_irq_restore(f);
    int b = bank_idx(pin);
    if (edge && !g.irq_registered[b]) {
        int rr = cz_irq_register(bank_irq(pin), gpio_isr, NULL);
        if (rr < 0)
            return rr;
        g.irq_registered[b] = true;
    }
    return 0;
}

void cz_gpio_irq_rearm(unsigned pin)
{
    if (pin >= NPINS)
        return;
    cz_irqflags_t f = cz_irq_save();
    if (g.cb[pin] && (g.mode[pin] & (CZ_LEVEL_HIGH | CZ_LEVEL_LOW)))
        set_detect(pin, g.mode[pin]);
    cz_irq_restore(f);
}

#ifdef CZ_SOC_HOST_TEST
void soc_gpio_test_isr(void) { gpio_isr(0, NULL); }
#endif
