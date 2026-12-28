/* Hardware audio backend "es8389" (real Cardputer Zero only).
 *
 *   PCM/I2S master + DMA (bcm_pcm.c)  ->  ES8389 DAC (es8389.c)  ->  HPOL/HPOR
 *        headphone jack <- HPOL/HPOR      speaker amp (EN = GPIO24) <- HPOL
 *
 * Power states: OFF (codec not initialised) -> STANDBY (vendor idle state,
 * clocks stopped) <-> ON (PCM clock + DMA running, codec powered, unmuted).
 * After the last stream closes the codec stays ON (playing silence) for a
 * grace period (2 s default) so consecutive tracks/beeps do not pop; then:
 * amp off -> DAC mute -> codec standby -> DMA, PCM block and clock off.
 * BCLK is the codec's MCLK, so it runs during every codec transition (also
 * on a rate change: standby first, then the clock is changed).  A shutdown
 * hook switches the amp off and powers the codec down before power off.
 *
 * Outputs: headphones present (GPIO17, debounced 150 ms) -> speaker amp off,
 * stereo; absent -> amp on while ON and volume > 0, and (L+R)/2 on both
 * channels because the speaker amplifier is fed from HPOL only.
 * Work that sleeps (codec init, power down, jack debounce) runs in the
 * "audio-hw" thread so the boot and the timer thread are never blocked.     */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/hal.h>
#include <cz/audio_drv.h>
#include <cz/audio_in.h>
#include <cz/board_ioe.h>
#include <cz/services.h>
#include <cz/power_pm.h>
#include "audio_priv.h"
#include "bcm_pcm.h"
#include "es8389.h"
#include <string.h>

/* hp-det-gpios = <&gpio 17 0> (GPIO_ACTIVE_HIGH) with pull-up in the DT:
 * the jack switch pulls the line low while nothing is plugged in. */
#ifndef CZ_AUDIO_HP_ACTIVE_HIGH
#define CZ_AUDIO_HP_ACTIVE_HIGH 1
#endif
#define HP_DEBOUNCE_MS 150
#define HP_POLL_MS     300          /* only if the GPIO IRQ is unavailable */
#define AMP_SETTLE_MS  20
#define CSM_READY_MS   1000         /* the codec needs ~0.4 s to play after power on */

enum { HW_OFF = 0, HW_STANDBY = 1, HW_ON = 2 };

static struct {
    int  state;
    bool probed, codec_ok, init_done;
    cz_mutex_t lock;
    cz_sem_t sem;
    cz_waitq_t init_wq;
    bool streaming;
    u64  off_deadline;              /* ms, 0 = none */
    u32  grace_ms;
    int  volume;
    bool hp;
    volatile bool hp_event;
    bool hp_irq;
    bool amp;
    u32  bclk_fs;                   /* bit clocks per frame (32/64), next power up */
    int  mic;                       /* CZ_MIC_* capturing now, 0 = none */
    int  mic_gain;
} hw = { .grace_ms = 2000, .volume = 50, .bclk_fs = CZ_AUDIO_BCLK_FS };

static bool hp_read(void)
{
    bool v = cz_gpio_read(CZ_GPIO_HP_DET);
    return CZ_AUDIO_HP_ACTIVE_HIGH ? v : !v;
}

static void amp_set(bool on)
{
    if (hw.amp == on)
        return;
    hw.amp = on;
    cz_gpio_write(CZ_GPIO_SPK_EN, on);
    CZ_LOGD(AUDIO_TAG, "speaker amp %s", on ? "on" : "off");
}

static void update_amp(bool settle)
{
    /* on only for the microphone: the speaker has nothing to play */
    bool want = hw.state == HW_ON && !hw.hp && hw.volume > 0 && (!hw.mic || hw.streaming);
    if (want && !hw.amp && settle)
        cz_sleep_ms(AMP_SETTLE_MS);
    amp_set(want);
}

/* ---- power transitions (hw.lock held) --------------------------------------- */
static int power_up(u32 rate)
{
    hw.hp = hp_read();                             /* not tracked while off w/o IRQ */
    int r = pcm_start(rate, hw.bclk_fs);           /* SCLK = codec MCLK first */
    if (r < 0)
        return r;
    r = es8389_hw_params(rate, hw.bclk_fs);
    if (r == 0)
        r = es8389_power_on();
    if (r == 0)
        r = es8389_set_volume(hw.volume);
    if (r == 0)
        r = es8389_mute(false);
    if (r < 0) {
        pcm_stop();
        CZ_LOGE(AUDIO_TAG, "codec power up failed: %d", r);
        return r;
    }
    hw.state = HW_ON;
    /* The codec's state machine reaches "normal" about 0.4 s after power on
     * (0x04 "transition" until then, measured on the device in run 38), and
     * what is sent before that is not heard: a key click from standby (4 ms)
     * or the first 0.3 s of a track.  Wait for it here, so the first sample
     * of every stream plays.  Bounded, 10 ms steps: the codec has no
     * interrupt for its state, and this runs only while powering up. */
    u8 csm = 0;
    u64 t0 = cz_time_ms();
    while (es8389_read(ES8389_CSM_STATE1, &csm) == 0 && (csm & ES8389_STATE_MASK) != ES8389_STATE_ON &&
           cz_time_ms() - t0 < CSM_READY_MS)
        cz_sleep_ms(10);
    if ((csm & ES8389_STATE_MASK) != ES8389_STATE_ON)
        CZ_LOGW(AUDIO_TAG, "es8389 CSM state 0x%02x %u ms after power on, not normal (13): "
                "is BCLK reaching the codec?", csm, (unsigned)(cz_time_ms() - t0));
    else
        CZ_LOGD(AUDIO_TAG, "es8389 normal %u ms after power on", (unsigned)(cz_time_ms() - t0));
    if (hw.mic) {                                  /* capture went through a rate change */
        es8389_mic_on(hw.mic == CZ_MIC_HEADSET ? 2 : 1, hw.mic_gain);
        pcm_rx_quiet(false);
    }
    update_amp(true);
    CZ_LOGI(AUDIO_TAG, "on: %u Hz, %u fs, %s", (unsigned)rate, (unsigned)hw.bclk_fs,
            hw.hp ? "headphones" : "speaker");
    return 0;
}

/* amp off -> DAC mute -> codec standby (BCLK still running: it is the
 * codec's MCLK and the CSM needs it to ramp down) -> DMA/PCM/clock off */
static void codec_down(void)
{
    if (hw.mic)
        pcm_rx_quiet(true);
    amp_set(false);
    cz_sleep_ms(10);
    es8389_mute(true);
    es8389_standby();
    pcm_stop();
    hw.state = HW_STANDBY;
}

static void power_down(void)
{
    if (hw.state != HW_ON)
        return;
    codec_down();
    CZ_LOGI(AUDIO_TAG, "standby");
}

/* Rate change: the same STANDBY -> ON path as a first open.  (Stopping BCLK
 * under a running codec relies on its MCLK-loss auto standby, CSM_JUMP bit 2,
 * and then rewrites the clock tree while the CSM is in transition.) */
static int reconfigure(u32 rate)
{
    codec_down();
    int r = power_up(rate);
    if (r == 0)
        CZ_LOGI(AUDIO_TAG, "rate %u Hz", (unsigned)rate);
    return r;
}

/* ---- worker ----------------------------------------------------------------- */
static void hp_irq_cb(unsigned pin, void *arg)
{
    hw.hp_event = true;
    cz_sem_post(&hw.sem);
}

static void hp_update(void)
{
    bool hp = hp_read();
    if (hp == hw.hp)
        return;
    cz_mutex_lock(&hw.lock);
    hw.hp = hp;
    CZ_LOGI(AUDIO_TAG, "headphones %s", hp ? "plugged in" : "removed");
    update_amp(true);
    cz_mutex_unlock(&hw.lock);
}

static void hw_worker(void *arg)
{
    int r = es8389_init();                         /* ends in standby (~80 ms) */
    cz_mutex_lock(&hw.lock);
    hw.codec_ok = r == 0;
    hw.state = r == 0 ? HW_STANDBY : HW_OFF;
    hw.init_done = true;
    cz_mutex_unlock(&hw.lock);
    cz_waitq_wake_all(&hw.init_wq);
    CZ_LOGI(AUDIO_TAG, "es8389 %s, %s", r == 0 ? "ready (standby)" : "init failed",
            hw.hp ? "headphones" : "speaker");
    for (;;) {
        int timeout = -1;
        u64 now = cz_time_ms();
        if (hw.off_deadline)
            timeout = hw.off_deadline > now ? (int)(hw.off_deadline - now) : 1;
        if (hw.state == HW_ON && !hw.hp_irq)
            timeout = timeout < 0 ? HP_POLL_MS : CZ_MIN(timeout, HP_POLL_MS);
        cz_sem_wait(&hw.sem, timeout);
        if (hw.hp_event) {
            hw.hp_event = false;
            cz_sleep_ms(HP_DEBOUNCE_MS);
            hw.hp_event = false;
            hp_update();
        } else if (!hw.hp_irq && hw.state == HW_ON) {
            hp_update();
        }
        if (hw.off_deadline && cz_time_ms() >= hw.off_deadline) {
            cz_mutex_lock(&hw.lock);
            if (!hw.streaming && hw.off_deadline && cz_time_ms() >= hw.off_deadline) {
                hw.off_deadline = 0;
                if (hw.mic)
                    update_amp(false);
                else
                    power_down();
            }
            cz_mutex_unlock(&hw.lock);
        }
    }
}

/* ---- backend ops -------------------------------------------------------------- */
static void hw_choose(u32 rate, int ch, u32 *orate, int *och)
{
    *och = 2;                                      /* PCM always runs 2 channels */
    if (hw.mic && hw.state == HW_ON && pcm_rate() >= 44100) {
        *orate = pcm_rate();                       /* no codec restart under a recording */
        return;
    }
    if (es8389_rate_supported(rate, hw.bclk_fs))
        *orate = rate;
    else if (rate % 11025 == 0)
        *orate = 44100;                            /* 11025/22050/88200 */
    else
        *orate = 48000;
}

static int hw_open(u32 rate, int ch)
{
    cz_wait_event(&hw.init_wq, hw.init_done, 2000);
    cz_mutex_lock(&hw.lock);
    int r;
    if (!hw.codec_ok) {
        r = -CZ_ENODEV;
    } else {
        hw.off_deadline = 0;
        if (hw.state != HW_ON)
            r = power_up(rate);
        else
            r = pcm_rate() == rate ? 0 : reconfigure(rate);
    }
    if (r == 0) {
        hw.streaming = true;
        pcm_set_streaming(true);
        update_amp(true);
    }
    cz_mutex_unlock(&hw.lock);
    return r;
}

static int hw_write(const i16 *frames, size_t n)
{
    if (hw.state != HW_ON || !pcm_running())
        return -CZ_EIO;
    return pcm_write(frames, n, !hw.hp);
}

static size_t hw_queued(void) { return pcm_queued(); }

static size_t hw_flush(i16 *save, size_t cap)
{
    cz_mutex_lock(&hw.lock);
    size_t n = hw.state == HW_ON ? pcm_flush(save, cap) : 0;
    cz_mutex_unlock(&hw.lock);
    return n;
}
static void hw_drain(void) { pcm_drain(); }

static void hw_close(void)
{
    cz_mutex_lock(&hw.lock);
    hw.streaming = false;
    pcm_set_streaming(false);
    hw.off_deadline = cz_time_ms() + hw.grace_ms;
    cz_mutex_unlock(&hw.lock);
    cz_sem_post(&hw.sem);
}

static void hw_set_volume(int p)
{
    cz_mutex_lock(&hw.lock);
    hw.volume = CZ_CLAMP(p, 0, 100);
    if (hw.state == HW_ON) {
        es8389_set_volume(hw.volume);
        update_amp(false);
    }
    cz_mutex_unlock(&hw.lock);
}

static bool hw_headphones(void) { return hw.hp; }

static void hw_status(cz_audio_status_t *st)
{
    st->power = hw.state == HW_ON ? CZ_AUDIO_PWR_ON : hw.state == HW_STANDBY ? CZ_AUDIO_PWR_STANDBY
                                                                            : CZ_AUDIO_PWR_OFF;
    st->output = hw.hp ? CZ_AUDIO_OUT_HEADPHONES : CZ_AUDIO_OUT_SPEAKER;
    st->underruns = pcm_underruns();
    st->buffer_frames = (PCM_PERIODS - 1) * PCM_PERIOD_FRAMES;
}

static const audio_backend_t hw_backend = {
    .name = "es8389",
    .choose = hw_choose,
    .open = hw_open,
    .write = hw_write,
    .queued = hw_queued,
    .flush = hw_flush,
    .drain = hw_drain,
    .close = hw_close,
    .set_volume = hw_set_volume,
    .headphones = hw_headphones,
    .status = hw_status,
};

/* ---- microphones --------------------------------------------------------------- */
static bool hw_mic_available(int source)
{
    return hw.probed && (source == CZ_MIC_BUILTIN || (source == CZ_MIC_HEADSET && hp_read()));
}

static int hw_mic_start(int source, u32 rate, int gain_db)
{
    cz_wait_event(&hw.init_wq, hw.init_done, 2000);
    cz_mutex_lock(&hw.lock);
    int r = hw.codec_ok ? 0 : -CZ_ENODEV;
    if (r == 0 && source == CZ_MIC_HEADSET) {
        /* the switch on the jack: low = CTIA (the sleeve is the microphone, most
         * headsets), high = OMTP; pulled low on the board */
        bool omtp = !strcmp(cz_setting_get("audio.headset", "ctia"), "omtp");
        if (cz_ioe_gpio_write(CZ_IOE_MIC_SW, omtp) == 0)
            cz_ioe_gpio_dir(CZ_IOE_MIC_SW, true);
    }
    hw.mic_gain = gain_db;
    if (r == 0) {
        if (hw.state != HW_ON) {
            u32 orate;
            int och;
            hw_choose(rate, 1, &orate, &och);
            hw.mic = source;
            r = power_up(orate);                   /* switches the ADC on too */
        } else {
            r = es8389_mic_on(source == CZ_MIC_HEADSET ? 2 : 1, gain_db);
            hw.mic = source;
        }
    }
    if (r == 0)
        r = pcm_rx_start();
    if (r < 0) {
        hw.mic = 0;
        if (hw.state == HW_ON && !hw.streaming)
            hw.off_deadline = cz_time_ms() + hw.grace_ms;
    }
    cz_mutex_unlock(&hw.lock);
    cz_sem_post(&hw.sem);
    return r < 0 ? r : (int)pcm_rate();
}

static void hw_mic_stop(void)
{
    pcm_rx_stop();
    cz_mutex_lock(&hw.lock);
    hw.mic = 0;
    if (hw.state == HW_ON) {
        es8389_mic_off();
        if (!hw.streaming)
            hw.off_deadline = cz_time_ms() + hw.grace_ms;
    }
    cz_mutex_unlock(&hw.lock);
    cz_sem_post(&hw.sem);
}

static void hw_mic_gain(int db)
{
    cz_mutex_lock(&hw.lock);
    hw.mic_gain = db;
    if (hw.mic && hw.state == HW_ON)
        es8389_mic_on(hw.mic == CZ_MIC_HEADSET ? 2 : 1, db);
    cz_mutex_unlock(&hw.lock);
}

static const audio_mic_t hw_mic = {
    .available = hw_mic_available, .start = hw_mic_start, .read = pcm_rx_read, .rate = pcm_rate,
    .stop = hw_mic_stop, .set_gain = hw_mic_gain, .overruns = pcm_rx_overruns,
};

void cz_audio_set_powerdown_delay_ms(u32 ms)
{
    hw.grace_ms = CZ_MIN(ms, 600000u);
}

/* ---- shutdown / debug ------------------------------------------------------ */
extern __typeof__(cz_pm_add_shutdown_hook) cz_pm_add_shutdown_hook __attribute__((weak));

static void hw_shutdown(int reason)
{
    (void)reason;
    cz_mutex_lock(&hw.lock);
    amp_set(false);                                /* no speaker pop when the rails drop */
    if (hw.state == HW_ON)
        codec_down();                              /* ~100 ms */
    hw.off_deadline = 0;
    cz_mutex_unlock(&hw.lock);
}

bool audio_hw_present(void) { return hw.probed; }

int audio_hw_set_bclk_fs(u32 fs)
{
    if (fs != 32 && fs != 64)
        return -CZ_EINVAL;
    if (!hw.probed)
        return -CZ_ENODEV;
    cz_mutex_lock(&hw.lock);
    int r = hw.state == HW_ON ? -CZ_EBUSY : 0;     /* applies at the next power up */
    if (r == 0)
        hw.bclk_fs = fs;
    cz_mutex_unlock(&hw.lock);
    return r;
}

void audio_hw_get_info(audio_hw_info_t *in)
{
    in->state = hw.state;
    in->codec_ok = hw.codec_ok;
    in->amp = hw.amp;
    in->hp = hw.hp;
    in->hp_raw = cz_gpio_read(CZ_GPIO_HP_DET);
    in->hp_irq = hw.hp_irq;
    in->bclk_fs = hw.bclk_fs;
}

int audio_hw_codec_reg(u8 reg, int val, u8 *out)
{
    if (!hw.probed)
        return -CZ_ENODEV;
    cz_mutex_lock(&hw.lock);
    int r = val >= 0 ? es8389_write(reg, (u8)val) : 0;
    if (r == 0 && out)
        r = es8389_read(reg, out);
    cz_mutex_unlock(&hw.lock);
    return r;
}

int audio_hw_init(void)
{
    cz_gpio_write(CZ_GPIO_SPK_EN, 0);              /* latch low first: no glitch after a warm reboot */
    cz_gpio_fsel(CZ_GPIO_SPK_EN, CZ_GPIO_OUT);     /* amp off before anything else */
    cz_gpio_fsel(CZ_GPIO_HP_DET, CZ_GPIO_IN);
    cz_gpio_pull(CZ_GPIO_HP_DET, CZ_PULL_UP);
    u8 id0 = 0, id1 = 0;
    int r = es8389_probe(&id0, &id1);
    if (r < 0) {
        CZ_LOGE(AUDIO_TAG, "es8389 not responding on i2c 0x%02x (%d)", CZ_I2C_ADDR_ES8389, r);
        return audio_null_init();
    }
    CZ_LOGI(AUDIO_TAG, "es8389 chip id %02x %02x", id0, id1);
    r = pcm_init();
    if (r < 0)
        return audio_null_init();
    cz_mutex_init(&hw.lock);
    cz_sem_init(&hw.sem, 0);
    cz_waitq_init(&hw.init_wq);
    hw.probed = true;
    hw.hp = hp_read();
    hw.hp_irq = cz_gpio_irq(CZ_GPIO_HP_DET, CZ_EDGE_BOTH, hp_irq_cb, NULL) == 0;
    if (!cz_thread_create("audio-hw", hw_worker, NULL, 16 * 1024, CZ_PRIO_HIGH)) {
        CZ_LOGE(AUDIO_TAG, "no memory for audio thread");
        return audio_null_init();
    }
    if (cz_pm_add_shutdown_hook)
        cz_pm_add_shutdown_hook(hw_shutdown);
    audio_core_register(&hw_backend);
    audio_mic_register(&hw_mic);
    return 0;
}
