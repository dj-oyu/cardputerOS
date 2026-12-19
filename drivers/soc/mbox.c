/* VideoCore mailbox property interface (channel 8).
 *
 * The message is copied into a buffer in the non-cacheable DMA pool, so the
 * caller's buffer can live anywhere (stack, heap).  Calls are serialised by a
 * mutex.  The firmware answers most tags within tens of microseconds; we spin
 * briefly and then sleep in 100 us steps so long requests (clock / voltage
 * changes take milliseconds) do not burn CPU.  The early polled mailbox in
 * kernel/core/platform.c is only used before this driver runs.            */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <string.h>
#include "soc_priv.h"

#define MBOX_BASE     SOC_PERIPH(0xB880)
#define MBOX0_READ    (MBOX_BASE + 0x00)
#define MBOX0_STATUS  (MBOX_BASE + 0x18)
#define MBOX1_WRITE   (MBOX_BASE + 0x20)
#define MBOX1_STATUS  (MBOX_BASE + 0x38)
#define MBOX_FULL     0x80000000u
#define MBOX_EMPTY    0x40000000u

#define MBOX_BUF_BYTES 1024
#define MBOX_TIMEOUT_US 1000000u
#define MBOX_RESP_OK   0x80000000u

static cz_mutex_t mbox_lock = CZ_MUTEX_INIT(mbox_lock);
static u32 *mbox_buf;
static u32 core_hz_cache;

static void mbox_wait_step(u64 t0)
{
    u64 el = cz_time_us() - t0;
    if (el < 200 || cz_in_irq() || !cz_thread_self())
        cz_delay_us(1);
    else
        cz_sleep_us(100);
}

/* buf must be in the DMA pool (non-cacheable). */
static int mbox_xfer(u32 *buf)
{
    u32 msg = (CZ_PHYS_TO_BUS(buf) & ~0xFu) | CZ_MBOX_CH_PROP;
    u64 t0 = cz_time_us();
    SOC_DSB();
    while (soc_rd(MBOX1_STATUS) & MBOX_FULL) {
        if (cz_time_us() - t0 > MBOX_TIMEOUT_US)
            return -CZ_ETIMEDOUT;
        mbox_wait_step(t0);
    }
    soc_wr(MBOX1_WRITE, msg);
    for (;;) {
        while (soc_rd(MBOX0_STATUS) & MBOX_EMPTY) {
            if (cz_time_us() - t0 > MBOX_TIMEOUT_US) {
                CZ_LOGE("mbox", "timeout (tag 0x%08x)", buf[2]);
                return -CZ_ETIMEDOUT;
            }
            mbox_wait_step(t0);
        }
        u32 v = soc_rd(MBOX0_READ);
        if (v == msg)
            break;
        /* a reply for somebody else (stale early-boot message): drop it */
    }
    SOC_DMB();
    return buf[1] == MBOX_RESP_OK ? 0 : -CZ_EIO;
}

int cz_mbox_property(u32 *buf)
{
    if (!buf)
        return -CZ_EINVAL;
    u32 size = buf[0];
    if (size < 12 || (size & 3) || size > 64 * 1024)
        return -CZ_EINVAL;
    if (cz_in_irq())
        return -CZ_EPERM;
    cz_mutex_lock(&mbox_lock);
    if (!mbox_buf)
        mbox_buf = cz_dma_alloc(MBOX_BUF_BYTES, 64);
    u32 *b = mbox_buf, *tmp = NULL;
    if (size > MBOX_BUF_BYTES)
        b = tmp = cz_dma_alloc(size, 64);
    int r = -CZ_ENOMEM;
    if (b) {
        memcpy(b, buf, size);
        b[1] = 0;                           /* process request */
        r = mbox_xfer(b);
        memcpy(buf, b, size);
    }
    if (tmp)
        cz_dma_free(tmp);
    cz_mutex_unlock(&mbox_lock);
    return r;
}

int cz_mbox_call_tag(u32 tag, void *data, u32 req_len, u32 buf_len)
{
    if (req_len > buf_len || buf_len > 1000 || (buf_len && !data))
        return -CZ_EINVAL;
    u32 vwords = (buf_len + 3) / 4;
    u32 msg[2 + 3 + 256 + 1] CZ_ALIGNED(16);
    u32 total = (2 + 3 + vwords + 1) * 4;
    msg[0] = total;
    msg[1] = 0;
    msg[2] = tag;
    msg[3] = vwords * 4;
    msg[4] = req_len;                       /* request code: bit 31 clear */
    memset(&msg[5], 0, vwords * 4);
    if (req_len)
        memcpy(&msg[5], data, req_len);
    msg[5 + vwords] = 0;                    /* end tag */
    int r = cz_mbox_property(msg);
    if (r < 0)
        return r;
    if (!(msg[4] & 0x80000000u))
        return -CZ_ENOSYS;
    u32 rlen = msg[4] & 0x7FFFFFFFu;
    if (buf_len)
        memcpy(data, &msg[5], rlen < buf_len ? rlen : buf_len);
    return (int)rlen;
}

/* single-tag helper: request words in v[0..nreq), response needs >= need bytes */
static int tag_words(u32 tag, u32 *v, u32 nreq, u32 nbuf, u32 need)
{
    int r = cz_mbox_call_tag(tag, v, nreq * 4, nbuf * 4);
    if (r < 0)
        return r;
    if ((u32)r < need)
        return -CZ_ENOSYS;                  /* firmware (or QEMU) does not know the tag */
    return 0;
}

int cz_mbox_get_firmware_revision(u32 *rev)
{
    u32 v[1] = { 0 };
    int r = tag_words(0x00000001, v, 0, 1, 4);
    if (!r && rev)
        *rev = v[0];
    return r;
}

int cz_mbox_get_board_model(u32 *model)
{
    u32 v[1] = { 0 };
    int r = tag_words(0x00010001, v, 0, 1, 4);
    if (!r && model)
        *model = v[0];
    return r;
}

int cz_mbox_get_board_revision(u32 *rev)
{
    u32 v[1] = { 0 };
    int r = tag_words(0x00010002, v, 0, 1, 4);
    if (!r && rev)
        *rev = v[0];
    return r;
}

int cz_mbox_get_mac(u8 mac[6])
{
    u32 v[2] = { 0, 0 };
    int r = tag_words(0x00010003, v, 0, 2, 6);
    if (!r && mac)
        memcpy(mac, v, 6);
    return r;
}

int cz_mbox_get_board_serial(u64 *serial)
{
    u32 v[2] = { 0, 0 };
    int r = tag_words(0x00010004, v, 0, 2, 8);
    if (!r && serial)
        *serial = (u64)v[0] | ((u64)v[1] << 32);
    return r;
}

int cz_mbox_get_arm_memory(u32 *base, u32 *size)
{
    u32 v[2] = { 0, 0 };
    int r = tag_words(0x00010005, v, 0, 2, 8);
    if (!r) {
        if (base)
            *base = v[0];
        if (size)
            *size = v[1];
    }
    return r;
}

int cz_mbox_get_vc_memory(u32 *base, u32 *size)
{
    u32 v[2] = { 0, 0 };
    int r = tag_words(0x00010006, v, 0, 2, 8);
    if (!r) {
        if (base)
            *base = v[0];
        if (size)
            *size = v[1];
    }
    return r;
}

static int clock_query(u32 tag, u32 clk, u32 *hz)
{
    u32 v[2] = { clk, 0 };
    int r = tag_words(tag, v, 1, 2, 8);
    if (r)
        return r;
    if (hz)
        *hz = v[1];
    return v[1] ? 0 : -CZ_ENODEV;          /* rate 0 = no such clock */
}

int cz_mbox_get_clock_rate(u32 clk, u32 *hz) { return clock_query(0x00030002, clk, hz); }
int cz_mbox_get_clock_rate_measured(u32 clk, u32 *hz) { return clock_query(0x00030047, clk, hz); }
int cz_mbox_get_max_clock_rate(u32 clk, u32 *hz) { return clock_query(0x00030004, clk, hz); }
int cz_mbox_get_min_clock_rate(u32 clk, u32 *hz) { return clock_query(0x00030007, clk, hz); }

int cz_mbox_set_clock_rate(u32 clk, u32 hz, bool skip_turbo)
{
    u32 v[3] = { clk, hz, skip_turbo ? 1u : 0u };
    int r = tag_words(0x00038002, v, 3, 3, 8);
    if (clk == CZ_CLK_CORE)
        soc_core_clock_invalidate();
    if (r)
        return r;
    return v[0] == clk ? 0 : -CZ_ENODEV;
}

int cz_mbox_set_power_state(u32 dev, bool on, bool wait)
{
    u32 v[2] = { dev, (on ? 1u : 0u) | (wait ? 2u : 0u) };
    int r = tag_words(0x00028001, v, 2, 2, 8);
    if (r)
        return r;
    if (v[1] & 2)
        return -CZ_ENODEV;                  /* device does not exist */
    return ((v[1] & 1) != 0) == on ? 0 : -CZ_EIO;
}

int cz_mbox_get_power_state(u32 dev, bool *on)
{
    u32 v[2] = { dev, 0 };
    int r = tag_words(0x00020001, v, 1, 2, 8);
    if (r)
        return r;
    if (v[1] & 2)
        return -CZ_ENODEV;
    if (on)
        *on = v[1] & 1;
    return 0;
}

int cz_mbox_get_temperature(u32 *millicelsius)
{
    u32 v[2] = { 0, 0 };
    int r = tag_words(0x00030006, v, 1, 2, 8);
    if (!r && millicelsius)
        *millicelsius = v[1];
    return r;
}

int cz_mbox_get_max_temperature(u32 *millicelsius)
{
    u32 v[2] = { 0, 0 };
    int r = tag_words(0x0003000A, v, 1, 2, 8);
    if (!r && millicelsius)
        *millicelsius = v[1];
    return r;
}

int cz_mbox_get_throttled(u32 *flags)
{
    u32 v[1] = { 0 };
    int r = tag_words(0x00030046, v, 1, 1, 4);
    if (!r && flags)
        *flags = v[0];
    return r;
}

static u32 exp_gpio(u32 gpio) { return gpio < CZ_MBOX_EXP_GPIO_BASE ? gpio + CZ_MBOX_EXP_GPIO_BASE : gpio; }

int cz_mbox_set_gpio_state(u32 gpio, u32 state)
{
    u32 v[2] = { exp_gpio(gpio), state };
    int r = tag_words(0x00038041, v, 2, 2, 4);
    if (r)
        return r;
    return v[0] == 0 ? 0 : -CZ_EIO;         /* first word = status, 0 = ok */
}

int cz_mbox_get_gpio_state(u32 gpio, u32 *state)
{
    u32 v[2] = { exp_gpio(gpio), 0 };
    int r = tag_words(0x00030041, v, 2, 2, 8);
    if (r)
        return r;
    if (v[0] != 0)
        return -CZ_EIO;
    if (state)
        *state = v[1];
    return 0;
}

int cz_mbox_set_gpio_config(u32 gpio, bool output, u32 state)
{
    /* gpio, direction (1 = out), polarity, term_en, term_pull_up, state */
    u32 v[6] = { exp_gpio(gpio), output ? 1u : 0u, 0, 0, 0, state };
    int r = tag_words(0x00038043, v, 6, 6, 4);
    if (r)
        return r;
    return v[0] == 0 ? 0 : -CZ_EIO;
}

int cz_mbox_set_domain_state(u32 domain, bool on)
{
    u32 v[2] = { domain, on ? 1u : 0u };
    return tag_words(0x00038030, v, 2, 2, 8);
}

int cz_mbox_get_dma_channels(u32 *mask)
{
    u32 v[1] = { 0 };
    int r = tag_words(0x00060001, v, 0, 1, 4);
    if (!r && mask)
        *mask = v[0];
    return r;
}

/* ---- cached core clock (SPI / I2C dividers) ------------------------------ */
void soc_core_clock_invalidate(void) { core_hz_cache = 0; }

u32 cz_soc_core_clock(void)
{
    if (!core_hz_cache) {
        u32 hz = 0;
        if (cz_in_irq() || cz_mbox_get_clock_rate(CZ_CLK_CORE, &hz) < 0 || hz < 1000000)
            return 250000000u;              /* core_freq=250 (config.txt) */
        core_hz_cache = hz;
    }
    return core_hz_cache;
}

static int mbox_init(void)
{
    cz_mutex_lock(&mbox_lock);
    if (!mbox_buf)
        mbox_buf = cz_dma_alloc(MBOX_BUF_BYTES, 64);
    cz_mutex_unlock(&mbox_lock);
    if (!mbox_buf)
        return -CZ_ENOMEM;
    u32 rev = 0;
    int r = cz_mbox_get_board_revision(&rev);
    CZ_LOGD("mbox", "ready, board revision 0x%x (%d), core %u Hz", rev, r, cz_soc_core_clock());
    return r < 0 ? r : 0;
}
CZ_INIT(mbox_init, CZ_INIT_BUS);
