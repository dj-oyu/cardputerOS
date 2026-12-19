/* BCM2837 DMA controller (channels 0-14 at 0x3F007000).
 *
 * - Channel allocator honouring the firmware's mask (mailbox tag 0x00060001).
 * - Per-channel completion interrupt: channels 0-10 have IRQ 16+ch, channels
 *   11-14 share IRQ 27.  The handler acks INT and calls the channel callback.
 * - Idle test = CONBLK_AD != 0 && CS.ACTIVE (the ACTIVE flag alone is not
 *   reliable, see Linux bcm2835-dma).
 * - Abort: pause (ACTIVE=0), wait for outstanding writes, RESET.          */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <string.h>
#include "soc_priv.h"

#define DMA_BASE        SOC_PERIPH(0x7000)
#define DMA_CHAN(n)     (DMA_BASE + (uintptr_t)(n) * 0x100)
#define DMA_CS(n)       (DMA_CHAN(n) + 0x00)
#define DMA_CONBLK(n)   (DMA_CHAN(n) + 0x04)
#define DMA_DEBUG(n)    (DMA_CHAN(n) + 0x20)
#define DMA_INT_STATUS  (DMA_BASE + 0xFE0)
#define DMA_ENABLE      (DMA_BASE + 0xFF0)

#define CS_ACTIVE        (1u << 0)
#define CS_END           (1u << 1)
#define CS_INT           (1u << 2)
#define CS_WAITING_WR    (1u << 6)
#define CS_ERROR         (1u << 8)
#define CS_PRIORITY(x)   ((u32)(x) << 16)
#define CS_PANIC_PRIO(x) ((u32)(x) << 20)
#define CS_WAIT_WRITES   (1u << 28)
#define CS_DISDEBUG      (1u << 29)
#define CS_RESET         (1u << 31)
#define CS_RW_KEEP       (CS_ACTIVE | 0x00FF0000u | CS_WAIT_WRITES | CS_DISDEBUG)
#define DEBUG_ERRORS     0x7u     /* read-last-not-set, fifo, read error */
#define DEBUG_LITE       (1u << 28)

#define NCHAN           15
#define IRQ_SHARED      27        /* channels 11-14 */
#define HW_DEFAULT_MASK 0x7F35u   /* Pi firmware default if the mailbox fails */

static struct {
    bool          inited;
    u32           fw_mask, used;
    cz_dma_irq_fn fn[NCHAN];
    void         *arg[NCHAN];
    cz_waitq_t    wq[NCHAN];
    u32           irqs[NCHAN];
    int           shared_users;
} d;

static cz_mutex_t memcpy_lock = CZ_MUTEX_INIT(memcpy_lock);
static int memcpy_ch = -1;
static cz_dma_cb_t *memcpy_cb;

static bool valid(int ch) { return ch >= 0 && ch < NCHAN; }
static int ch_irq(int ch) { return ch <= 10 ? CZ_IRQ_DMA(ch) : IRQ_SHARED; }

static void dma_ensure_init(void)
{
    if (d.inited)
        return;
    for (int i = 0; i < NCHAN; i++)
        cz_waitq_init(&d.wq[i]);
    u32 mask = 0;
    if (cz_in_irq() || cz_mbox_get_dma_channels(&mask) < 0 || !mask)
        mask = cz_platform() == CZ_PLATFORM_HW ? HW_DEFAULT_MASK : 0x003Cu;
    d.fw_mask = mask & 0x7FFFu;            /* channel 15 lives elsewhere */
    d.inited = true;
}

static void handle(int ch)
{
    u32 cs = soc_rd(DMA_CS(ch));
    if (!(cs & CS_INT))
        return;
    /* ack INT; keep ACTIVE/priorities so a chained/cyclic transfer goes on */
    soc_wr(DMA_CS(ch), CS_INT | (cs & CS_RW_KEEP));
    d.irqs[ch]++;
    if (d.fn[ch])
        d.fn[ch](ch, d.arg[ch]);
    cz_waitq_wake_all(&d.wq[ch]);
}

static void dma_isr(int irq, void *arg)
{
    if (irq == IRQ_SHARED) {
        for (int ch = 11; ch < NCHAN; ch++)
            if (d.used & (1u << ch))
                handle(ch);
    } else {
        handle((int)(uintptr_t)arg);
    }
}

/* DEBUG error bits are write-1-to-clear on hardware (QEMU stores the value,
 * so only touch the register on hardware). */
static void clear_debug(int ch)
{
    if (cz_platform() == CZ_PLATFORM_HW)
        soc_wr(DMA_DEBUG(ch), DEBUG_ERRORS);
}

static void chan_reset(int ch)
{
    soc_wr(DMA_CS(ch), CS_RESET);
    cz_delay_us(1);
    soc_wr(DMA_CS(ch), CS_INT | CS_END);
    clear_debug(ch);
    soc_wr(DMA_CONBLK(ch), 0);
}

int cz_dma_channel_alloc(void)
{
    dma_ensure_init();
    cz_irqflags_t f = cz_irq_save();
    int ch = -1;
    u32 avail = d.fw_mask & ~d.used;
    /* prefer channels with a private IRQ (0-10), lowest first (full channels) */
    for (int i = 0; i < NCHAN && ch < 0; i++)
        if (avail & (1u << i))
            ch = i;
    if (ch >= 0) {
        d.used |= 1u << ch;
        d.fn[ch] = NULL;
        d.arg[ch] = NULL;
    }
    cz_irq_restore(f);
    if (ch < 0)
        return -CZ_EBUSY;
    chan_reset(ch);
    soc_wr(DMA_ENABLE, soc_rd(DMA_ENABLE) | (1u << ch));
    if (ch <= 10) {
        cz_irq_register(ch_irq(ch), dma_isr, (void *)(uintptr_t)ch);
    } else if (d.shared_users++ == 0) {
        cz_irq_register(IRQ_SHARED, dma_isr, NULL);
    }
    return ch;
}

void cz_dma_channel_free(int ch)
{
    if (!valid(ch) || !(d.used & (1u << ch)))
        return;
    cz_dma_stop(ch);
    if (ch <= 10)
        cz_irq_unregister(ch_irq(ch));
    else if (--d.shared_users == 0)
        cz_irq_unregister(IRQ_SHARED);
    cz_irqflags_t f = cz_irq_save();
    d.used &= ~(1u << ch);
    d.fn[ch] = NULL;
    cz_irq_restore(f);
    cz_waitq_wake_all(&d.wq[ch]);
}

int cz_dma_set_callback(int ch, cz_dma_irq_fn fn, void *arg)
{
    if (!valid(ch) || !(d.used & (1u << ch)))
        return -CZ_EINVAL;
    cz_irqflags_t f = cz_irq_save();
    d.fn[ch] = fn;
    d.arg[ch] = arg;
    cz_irq_restore(f);
    return 0;
}

void cz_dma_start(int ch, cz_dma_cb_t *first_cb)
{
    if (!valid(ch) || !first_cb)
        return;
    if (!soc_is_dma_pool(first_cb))
        cz_dcache_clean(first_cb, sizeof(*first_cb));
    SOC_DSB();                               /* CBs visible before the engine fetches them */
    soc_wr(DMA_CS(ch), CS_INT | CS_END);
    clear_debug(ch);
    soc_wr(DMA_CONBLK(ch), CZ_PHYS_TO_BUS(first_cb));
    /* DISDEBUG: keep DMA running when a debugger pauses the ARM (Linux sets it
     * for SDHOST via dmas = <&dma (13|(1<<29))>; harmless for every channel). */
    soc_wr(DMA_CS(ch), CS_ACTIVE | CS_WAIT_WRITES | CS_PRIORITY(8) | CS_PANIC_PRIO(15) | CS_DISDEBUG);
}

void cz_dma_stop(int ch)
{
    if (!valid(ch))
        return;
    if (soc_rd(DMA_CONBLK(ch)) != 0) {
        soc_wr(DMA_CS(ch), 0);                /* pause */
        for (int i = 0; i < 1000 && (soc_rd(DMA_CS(ch)) & CS_WAITING_WR); i++)
            cz_delay_us(1);
        chan_reset(ch);
    } else {
        soc_wr(DMA_CS(ch), CS_INT | CS_END);
    }
    SOC_DMB();
}

bool cz_dma_active(int ch)
{
    if (!valid(ch))
        return false;
    return (soc_rd(DMA_CS(ch)) & CS_ACTIVE) && soc_rd(DMA_CONBLK(ch)) != 0;
}

u32 cz_dma_current_cb(int ch)
{
    return valid(ch) ? soc_rd(DMA_CONBLK(ch)) : 0;
}

bool cz_dma_error(int ch)
{
    if (!valid(ch))
        return false;
    /* CS.ERROR mirrors the DEBUG error flags */
    return (soc_rd(DMA_CS(ch)) & CS_ERROR) != 0;
}

bool cz_dma_is_lite(int ch)
{
    if (!valid(ch))
        return false;
    if (cz_platform() != CZ_PLATFORM_HW)
        return ch >= 7;                      /* QEMU does not report LITE */
    return (soc_rd(DMA_DEBUG(ch)) & DEBUG_LITE) != 0;
}

u32 cz_dma_max_len(int ch)
{
    return cz_dma_is_lite(ch) ? 65532u : 0x3FFFFFFCu;
}

u32 cz_dma_channel_mask(void)
{
    dma_ensure_init();
    return d.fw_mask & ~d.used;
}

int cz_dma_wait(int ch, int timeout_ms)
{
    if (!valid(ch))
        return -CZ_EINVAL;
    u64 dl = timeout_ms < 0 ? ~0ULL : cz_time_us() + (u64)timeout_ms * 1000u;
    for (;;) {
        if (!cz_dma_active(ch))
            break;
        if (cz_time_us() >= dl)
            return -CZ_ETIMEDOUT;
        /* woken by the completion IRQ; 2 ms slices cover CBs without INTEN */
        cz_wait_event(&d.wq[ch], !cz_dma_active(ch), 2);
    }
    SOC_DMB();
    return cz_dma_error(ch) ? -CZ_EIO : 0;
}

/* ---- memcpy ------------------------------------------------------------------ */
static int dma_copy(void *dst, const void *src, size_t len)
{
    u32 max = cz_dma_max_len(memcpy_ch);
    while (len) {
        u32 n = len > max ? max : (u32)len;
        cz_dma_cb_setup(memcpy_cb, CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_INC | CZ_DMA_TI_WAIT_RESP |
                        CZ_DMA_TI_INTEN | CZ_DMA_TI_BURST(4),
                        CZ_PHYS_TO_BUS(src), CZ_PHYS_TO_BUS(dst), n, NULL);
        cz_dma_start(memcpy_ch, memcpy_cb);
        int r = cz_dma_wait(memcpy_ch, 1000);
        if (r < 0) {
            cz_dma_stop(memcpy_ch);
            return r;
        }
        dst = (u8 *)dst + n;
        src = (const u8 *)src + n;
        len -= n;
    }
    return 0;
}

int cz_dma_memcpy(void *dst, const void *src, size_t len)
{
    if (!len)
        return 0;
    if (!dst || !src || cz_in_irq())
        return -CZ_EINVAL;
    cz_mutex_lock(&memcpy_lock);
    if (memcpy_ch < 0) {
        if (!memcpy_cb)
            memcpy_cb = cz_dma_alloc(sizeof(cz_dma_cb_t), 32);
        if (memcpy_cb)
            memcpy_ch = cz_dma_channel_alloc();
    }
    if (memcpy_ch < 0) {
        cz_mutex_unlock(&memcpy_lock);
        memcpy(dst, src, len);               /* no DMA available: CPU copy */
        return 0;
    }
    u8 *d8 = dst;
    const u8 *s8 = src;
    size_t head = 0, body;
    bool cached = soc_is_cacheable(dst);
    if (cached) {
        /* only whole cache lines of dst may be invalidated: copy partial
         * lines at both ends with the CPU */
        head = (64 - ((uintptr_t)d8 & 63)) & 63;
        if (head > len)
            head = len;
        body = (len - head) & ~(size_t)63;
    } else {
        body = len & ~(size_t)3;
    }
    if (((uintptr_t)(s8 + head) | (uintptr_t)(d8 + head)) & 3)
        body = 0;                            /* misaligned words: CPU copy */
    size_t tail = len - head - body;
    int r = 0;
    if (body) {
        if (soc_is_cacheable(s8 + head))
            cz_dcache_clean(s8 + head, body);
        if (cached)
            cz_dcache_clean_invalidate(d8 + head, body);
        r = dma_copy(d8 + head, s8 + head, body);
        if (cached)
            cz_dcache_invalidate(d8 + head, body);
    }
    if (head)
        memcpy(d8, s8, head);
    if (tail)
        memcpy(d8 + head + body, s8 + head + body, tail);
    cz_mutex_unlock(&memcpy_lock);
    return r;
}

/* statistics for hwinfo */
u32 soc_dma_irq_count(int ch) { return valid(ch) ? d.irqs[ch] : 0; }
u32 soc_dma_used_mask(void) { return d.used; }

static int dma_init(void)
{
    dma_ensure_init();
    CZ_LOGD("dma", "firmware channel mask 0x%04x", d.fw_mask);
    return 0;
}
CZ_INIT(dma_init, CZ_INIT_BUS);
