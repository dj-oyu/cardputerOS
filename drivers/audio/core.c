/* Audio driver core: the cz_audio_ops_t registered with the HAL.
 *
 *  user stream (any rate/ch) --[stereo->mono]--[resampler]--[mono->stereo]--[+beep]--> backend
 *
 * Stream ownership: NONE, USER (cz_audio_open by an app/player) or BEEP (a
 * short internal stream opened by cz_audio_beep while idle).  A user open
 * always wins: a beep stream in progress is taken over and the rest of the
 * beep is mixed into the user's audio.
 * All backend calls are serialised by `lock` (held across blocking writes).
 *
 * Output: the platform backend (es8389 / pv-audio / null), or an external
 * sink set with cz_audio_set_sink() (e.g. Bluetooth A2DP).  A user stream
 * that has not been written for IDLE_SUSPEND_MS stops its backend stream
 * (codec can power down, PM hold released) and restarts it on the next
 * write.                                                                     */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/pv_guest.h>
#include <cz/audio_util.h>
#include <cz/audio_drv.h>
#include <string.h>
#include "audio_priv.h"

enum { OWN_NONE = 0, OWN_USER = 1, OWN_BEEP = 2 };

#define TMP_FRAMES   1024          /* conversion chunk (output frames)       */
#define BEEP_CHUNK   256
#define BEEP_AMP     9000          /* ~ -11 dBFS before volume               */
#define BEEP_RATE    48000
#define USER_IDLE_MS 100           /* user stream open but nobody writing    */
#define SAVE_FRAMES  32768         /* pause: held frames (>= backend buffer) */
#ifndef IDLE_SUSPEND_MS
#define IDLE_SUSPEND_MS 3000       /* stop the backend of an unused stream   */
#endif

static struct {
    const audio_backend_t *be;     /* current output: local_be or sink_be    */
    const audio_backend_t *local_be;
    const cz_audio_ops_t *sink;
    cz_mutex_t lock;
    int  owner;
    u32  rate;  int ch;            /* user format                            */
    u32  orate; int och;           /* backend format                         */
    bool be_open;                  /* backend stream running (any owner)     */
    cz_resampler_t *rs;
    u32  force_rate;               /* debug: force backend rate (0 = auto)   */
    u64  frames_written;           /* frames given to the backend            */
    bool paused;                   /* cz_audio_pause(true)                   */
    i16 *save_buf;                 /* frames held while paused (backend fmt) */
    size_t saved;
    u64  last_write_ms;
    /* beep */
    cz_tone_t beep;
    volatile bool beep_active;
    u32  beep_freq, beep_ms;
    cz_sem_t beep_sem;             /* wakes the worker (beeps, idle check)   */
    cz_thread_t *worker;
} core;

static bool worker_start(void);

static i16 tmp_buf[TMP_FRAMES * 2];
static i16 pre_buf[TMP_FRAMES];

/* ---- helpers ------------------------------------------------------------------ */
static void choose_format(u32 rate, int ch, u32 *orate, int *och)
{
    core.be->choose(rate, ch, orate, och);
    if (core.force_rate && core.be == core.local_be) {   /* debug, local output only */
        *orate = core.force_rate;
        *och = 2;
    }
}

static void beep_retime(u32 rate)
{
    /* re-generate the remainder of an active beep at a new output rate */
    if (!core.beep_active || core.beep.rate == rate)
        return;
    u32 left = core.beep.len > core.beep.pos ? core.beep.len - core.beep.pos : 0;
    u32 left_ms = (u32)((u64)left * 1000 / core.beep.rate);
    cz_tone_init(&core.beep, core.beep_freq, rate, (u32)((u64)left_ms * rate / 1000),
                 BEEP_AMP, rate * 3 / 1000);
}

static void mix_beep(i16 *frames, size_t n, int ch)
{
    if (!core.beep_active)
        return;
    cz_tone_render(&core.beep, frames, n, ch, true);
    if (cz_tone_done(&core.beep))
        core.beep_active = false;
}

void audio_core_mix_beep(i16 *frames, size_t n, int ch) { mix_beep(frames, n, ch); }

static int be_write_all(const i16 *f, size_t n)
{
    size_t done = 0;
    while (done < n) {
        int r = core.be->write(f + done * core.och, n - done);
        if (r < 0)
            return done ? (int)done : r;
        if (r == 0)
            cz_yield();
        done += (size_t)r;
        core.frames_written += (size_t)r;
    }
    return (int)n;
}

/* (re)start the backend in format orate/och; caller holds lock */
static int be_start(u32 orate, int och)
{
    if (core.be_open && core.orate == orate && core.och == och)
        return 0;
    if (core.be_open)
        core.be->drain();
    int r = core.be->open(orate, och);
    if (r < 0) {
        if (core.be_open) {
            core.be_open = false;
            cz_pm_release(CZ_PM_HOLD_CPU);
        }
        return r;
    }
    if (!core.be_open)
        cz_pm_hold(CZ_PM_HOLD_CPU);        /* keep the CPU running while audio plays */
    core.be_open = true;
    core.orate = orate;
    core.och = och;
    beep_retime(orate);
    return 0;
}

static void be_stop(void)
{
    if (!core.be_open)
        return;
    core.be->drain();
    core.be->close();
    core.be_open = false;
    cz_pm_release(CZ_PM_HOLD_CPU);
}

/* drop the backend queue (saving unplayed frames when save != NULL) */
static size_t be_flush(i16 *save, size_t cap)
{
    if (!core.be_open)
        return 0;
    if (core.be->flush)
        return core.be->flush(save, cap);
    core.be->close();                          /* no flush: close without drain, */
    core.be_open = false;                      /* reopened by the next write     */
    cz_pm_release(CZ_PM_HOLD_CPU);
    return 0;
}

static void unpause_discard(void)
{
    core.paused = false;
    core.saved = 0;
}

/* ---- HAL ops --------------------------------------------------------------------- */
static int core_open(u32 rate, int ch)
{
    if (!core.be)
        return -CZ_ENODEV;
    if (rate < 4000 || rate > 192000 || ch < 1 || ch > 2)
        return -CZ_EINVAL;
    cz_mutex_lock(&core.lock);
    unpause_discard();                         /* open ends a pause */
    if (core.owner == OWN_USER && core.rate == rate && core.ch == ch) {
        cz_mutex_unlock(&core.lock);
        return 0;
    }
    u32 orate;
    int och;
    choose_format(rate, ch, &orate, &och);
    /* flush the old converter's tail into the old stream */
    if (core.owner == OWN_USER && core.rs) {
        size_t got;
        int rch = CZ_MIN(core.ch, core.och);
        while ((got = cz_resampler_flush(core.rs, tmp_buf, TMP_FRAMES)) > 0) {
            if (rch == 1 && core.och == 2)
                cz_audio_mono_to_stereo(tmp_buf, tmp_buf, got);
            be_write_all(tmp_buf, got);
        }
    }
    cz_resampler_destroy(core.rs);
    core.rs = NULL;
    int r = be_start(orate, och);
    if (r < 0) {
        core.owner = OWN_NONE;
        cz_mutex_unlock(&core.lock);
        CZ_LOGE(AUDIO_TAG, "backend open %u Hz/%d failed: %d", (unsigned)orate, och, r);
        return r;
    }
    if (rate != orate) {
        core.rs = cz_resampler_create(rate, orate, CZ_MIN(ch, och), CZ_RESAMPLE_SINC);
        if (!core.rs) {
            core.owner = OWN_NONE;
            be_stop();
            cz_mutex_unlock(&core.lock);
            return -CZ_ENOMEM;
        }
    }
    core.rate = rate;
    core.ch = ch;
    core.owner = OWN_USER;
    core.last_write_ms = cz_time_ms();
    cz_mutex_unlock(&core.lock);
    if (worker_start())
        cz_sem_post(&core.beep_sem);           /* arm the idle check */
    CZ_LOGD(AUDIO_TAG, "open %u Hz %dch -> %s %u Hz %dch%s", (unsigned)rate, ch, core.be->name,
            (unsigned)orate, och, core.rs ? " (resampling)" : "");
    return 0;
}

static int core_write_locked(const i16 *f, size_t n)
{
    if (!core.be_open) {                       /* suspended while idle */
        int r = be_start(core.orate, core.och);
        if (r < 0)
            return r;
    }
    const int ch = core.ch, och = core.och;
    size_t done = 0;
    while (done < n) {
        const i16 *src = f + done * ch;
        size_t take = n - done;
        int sch = ch;
        if (ch == 2 && och == 1) {
            take = CZ_MIN(take, (size_t)TMP_FRAMES);
            cz_audio_stereo_to_mono(src, pre_buf, take);
            src = pre_buf;
            sch = 1;
        }
        size_t used, got;
        if (core.rs) {
            used = take;
            got = cz_resampler_process(core.rs, src, &used, tmp_buf, TMP_FRAMES);
        } else if (sch == och && !core.beep_active) {
            int r = be_write_all(src, take);          /* zero copy */
            if (r < 0)
                return done ? (int)done : r;
            done += take;
            continue;
        } else {
            used = got = CZ_MIN(take, (size_t)TMP_FRAMES);
            memcpy(tmp_buf, src, got * sch * sizeof(i16));
        }
        if (sch == 1 && och == 2)
            cz_audio_mono_to_stereo(tmp_buf, tmp_buf, got);
        mix_beep(tmp_buf, got, och);
        if (got) {
            int r = be_write_all(tmp_buf, got);
            if (r < 0)
                return done ? (int)done : r;
        }
        done += used;
    }
    return (int)n;
}

static int core_write(const i16 *f, size_t n)
{
    if (!core.be)
        return -CZ_ENODEV;
    if (core.owner != OWN_USER)
        return -CZ_EINVAL;
    if (!f || !n)
        return 0;
    cz_mutex_lock(&core.lock);
    int r = core.owner != OWN_USER ? -CZ_EINVAL : core.paused ? -CZ_EAGAIN : core_write_locked(f, n);
    core.last_write_ms = cz_time_ms();
    cz_mutex_unlock(&core.lock);
    return r;
}

static size_t core_queued(void)
{
    if (!core.be || (!core.be_open && !core.saved))
        return 0;
    size_t q = (core.be_open ? core.be->queued() : 0) + core.saved;
    if (core.rs && core.orate)            /* report in the user's rate */
        q = (size_t)((u64)q * core.rate / core.orate);
    return q;
}

static void core_close(void)
{
    if (!core.be)
        return;
    cz_mutex_lock(&core.lock);
    if (core.owner != OWN_USER) {
        cz_mutex_unlock(&core.lock);
        return;
    }
    if (core.paused) {                         /* close while paused: drop it */
        unpause_discard();
        be_flush(NULL, 0);
    }
    if (core.rs) {
        size_t got;
        int rch = CZ_MIN(core.ch, core.och);
        while ((got = cz_resampler_flush(core.rs, tmp_buf, TMP_FRAMES)) > 0) {
            if (rch == 1 && core.och == 2)
                cz_audio_mono_to_stereo(tmp_buf, tmp_buf, got);
            mix_beep(tmp_buf, got, core.och);
            be_write_all(tmp_buf, got);
        }
        cz_resampler_destroy(core.rs);
        core.rs = NULL;
    }
    /* finish a beep that was mixed into this stream */
    while (core.beep_active) {
        size_t n = BEEP_CHUNK;
        memset(tmp_buf, 0, n * core.och * sizeof(i16));
        mix_beep(tmp_buf, n, core.och);
        be_write_all(tmp_buf, n);
    }
    core.owner = OWN_NONE;
    be_stop();
    cz_mutex_unlock(&core.lock);
}

static int core_flush(void)
{
    if (!core.be)
        return -CZ_ENODEV;
    cz_mutex_lock(&core.lock);
    if (core.owner == OWN_USER) {              /* (an internal beep stream is left alone) */
        core.saved = 0;                        /* also the frames held by a pause */
        if (core.rs)
            cz_resampler_reset(core.rs);
        be_flush(NULL, 0);
        core.last_write_ms = cz_time_ms();
    }
    cz_mutex_unlock(&core.lock);
    return 0;
}

static int core_pause(bool on)
{
    if (!core.be)
        return -CZ_ENODEV;
    int r = 0;
    cz_mutex_lock(&core.lock);
    if (core.owner != OWN_USER) {
        r = -CZ_EINVAL;
    } else if (on && !core.paused) {
        if (!core.save_buf)
            core.save_buf = cz_malloc(SAVE_FRAMES * 2 * sizeof(i16));
        core.saved = be_flush(core.save_buf, core.save_buf ? SAVE_FRAMES : 0);
        core.paused = true;
    } else if (!on && core.paused) {
        core.paused = false;
        if (core.saved) {                      /* play the held frames first */
            if (!core.be_open)
                r = be_start(core.orate, core.och);
            if (r == 0)
                be_write_all(core.save_buf, core.saved);
            core.saved = 0;
        }
        core.last_write_ms = cz_time_ms();
    }
    cz_mutex_unlock(&core.lock);
    return r < 0 ? r : 0;
}

static void core_set_volume(int p)
{
    if (core.be && core.be->set_volume)
        core.be->set_volume(p);
}

static bool core_headphones(void)
{
    return core.be && core.be->headphones ? core.be->headphones() : false;
}

static cz_audio_ops_t core_ops = {
    .name = "audio",
    .open = core_open,
    .write = core_write,
    .queued = core_queued,
    .close = core_close,
    .set_volume = core_set_volume,
    .headphones = core_headphones,
    .flush = core_flush,
    .pause = core_pause,
};

/* ---- worker: beeps + idle suspend ------------------------------------------------- */
static void idle_check(void)
{
    if (core.owner != OWN_USER || !core.be_open || core.beep_active)
        return;
    if (cz_time_ms() - core.last_write_ms < IDLE_SUSPEND_MS || !cz_mutex_trylock(&core.lock))
        return;
    if (core.owner == OWN_USER && core.be_open && !core.beep_active &&
        cz_time_ms() - core.last_write_ms >= IDLE_SUSPEND_MS && core.be->queued() == 0) {
        CZ_LOGD(AUDIO_TAG, "stream idle for %u ms: output suspended", (unsigned)IDLE_SUSPEND_MS);
        be_stop();
    }
    cz_mutex_unlock(&core.lock);
}

static void worker_thread(void *arg)
{
    static i16 buf[BEEP_CHUNK * 2];
    for (;;) {
        int timeout = core.owner == OWN_USER && core.be_open ? 1000 : -1;
        cz_sem_wait(&core.beep_sem, timeout);
        idle_check();
        cz_mutex_lock(&core.lock);
        if (!core.beep_active) {
            cz_mutex_unlock(&core.lock);
            continue;
        }
        if (core.owner == OWN_NONE) {
            u32 orate;
            int och;
            choose_format(BEEP_RATE, 2, &orate, &och);
            if (be_start(orate, och) < 0) {
                core.beep_active = false;
                cz_mutex_unlock(&core.lock);
                continue;
            }
            core.owner = OWN_BEEP;
        }
        cz_mutex_unlock(&core.lock);
        /* play the beep ourselves while we own the stream, or while the user
         * stream is open but idle (e.g. paused player) */
        for (;;) {
            cz_mutex_lock(&core.lock);
            bool user_idle = core.owner == OWN_USER &&
                             cz_time_ms() - core.last_write_ms > USER_IDLE_MS;
            if (!core.beep_active || (core.owner != OWN_BEEP && !user_idle)) {
                if (core.owner == OWN_BEEP && !core.beep_active) {
                    core.owner = OWN_NONE;
                    be_stop();
                }
                cz_mutex_unlock(&core.lock);
                break;
            }
            if (!core.be_open && be_start(core.orate, core.och) < 0) {
                core.beep_active = false;
                cz_mutex_unlock(&core.lock);
                break;
            }
            memset(buf, 0, sizeof(buf));
            mix_beep(buf, BEEP_CHUNK, core.och);
            be_write_all(buf, BEEP_CHUNK);
            cz_mutex_unlock(&core.lock);
            cz_yield();
        }
    }
}

static bool worker_start(void)
{
    if (!core.worker)
        core.worker = cz_thread_create("audio", worker_thread, NULL, 16 * 1024, CZ_PRIO_HIGH);
    return core.worker != NULL;
}

int cz_audio_beep(u32 freq, u32 ms)
{
    if (!core.be)
        return -CZ_ENODEV;
    if (freq < 50 || freq > 12000 || ms < 1 || ms > 2000)
        return -CZ_EINVAL;
    u32 rate = core.be_open ? core.orate : BEEP_RATE;
    core.beep_freq = freq;
    core.beep_ms = ms;
    cz_tone_init(&core.beep, freq, rate, rate * ms / 1000, BEEP_AMP, rate * 3 / 1000);
    if (!worker_start())
        return -CZ_ENOMEM;
    core.beep_active = true;
    /* user stream actively writing: the beep is mixed in on its write path */
    if (core.owner != OWN_USER || cz_time_ms() - core.last_write_ms > USER_IDLE_MS)
        cz_sem_post(&core.beep_sem);
    return 0;
}

/* ---- status / misc ------------------------------------------------------------- */
bool cz_audio_is_open(void) { return core.owner == OWN_USER; }

int cz_audio_status(cz_audio_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->volume = cz_audio_get_volume();
    if (!core.be)
        return -CZ_ENODEV;
    st->backend = core.be->name;
    st->open = core.owner == OWN_USER;
    st->beeping = core.beep_active;
    st->rate = core.owner == OWN_USER ? core.rate : 0;
    st->channels = core.owner == OWN_USER ? core.ch : 0;
    st->out_rate = core.be_open ? core.orate : 0;
    st->out_channels = core.be_open ? core.och : 0;
    st->resampling = core.rs != NULL;
    st->paused = core.paused;
    st->frames_written = core.frames_written;
    st->queued = core.be_open ? core.be->queued() : 0;
    st->output = CZ_AUDIO_OUT_SPEAKER;
    if (core.be->status)
        core.be->status(st);
    return 0;
}

int cz_audio_tone(u32 freq, u32 ms, int amp_percent)
{
    if (!core.be)
        return -CZ_ENODEV;
    if (freq < 20 || freq > 20000 || ms < 1 || ms > 60000)
        return -CZ_EINVAL;
    if (core.owner != OWN_NONE) {             /* busy: mix like a beep */
        int r = cz_audio_beep(CZ_CLAMP(freq, 50u, 12000u), CZ_MIN(ms, 2000u));
        if (r == 0)
            cz_sleep_ms(CZ_MIN(ms, 2000u));
        return r;
    }
    const u32 rate = 48000;
    int r = cz_audio_open(rate, 2);
    if (r < 0)
        return r;
    cz_tone_t t;
    cz_tone_init(&t, freq, rate, rate * ms / 1000, 32767 * CZ_CLAMP(amp_percent, 1, 100) / 100,
                 rate * 5 / 1000);
    static i16 buf[512 * 2];
    size_t n;
    while ((n = cz_tone_render(&t, buf, 512, 2, false)) > 0) {
        r = cz_audio_write(buf, n);
        if (r < 0)
            break;
    }
    cz_audio_close();
    return r < 0 ? r : 0;
}

void audio_core_force_rate(u32 rate) { core.force_rate = rate; }
u32  audio_core_forced_rate(void) { return core.force_rate; }

/* ---- external sink ------------------------------------------------------------------ */
static void sink_choose(u32 rate, int ch, u32 *orate, int *och) { *orate = rate; *och = ch; }
static int  sink_open(u32 rate, int ch) { return core.sink->open ? core.sink->open(rate, ch) : -CZ_ENODEV; }
static int  sink_write(const i16 *f, size_t n) { return core.sink->write ? core.sink->write(f, n) : -CZ_EIO; }
static size_t sink_queued(void) { return core.sink->queued ? core.sink->queued() : 0; }

static size_t sink_flush(i16 *save, size_t cap)
{
    if (core.sink->flush) {
        core.sink->flush();
    } else {                                   /* no flush op: restart the sink */
        if (core.sink->close)
            core.sink->close();
        if (core.sink->open)
            core.sink->open(core.orate, core.och);
    }
    return 0;
}
static void sink_close(void) { if (core.sink->close) core.sink->close(); }
static void sink_set_volume(int p) { if (core.sink->set_volume) core.sink->set_volume(p); }
static bool sink_headphones(void) { return core.sink->headphones ? core.sink->headphones() : true; }

static void sink_drain(void)
{
    for (int i = 0; i < 300 && sink_queued() > 0; i++)   /* max 3 s */
        cz_sleep_ms(10);
}

static void sink_status(cz_audio_status_t *st)
{
    st->power = core.be_open ? CZ_AUDIO_PWR_ON : CZ_AUDIO_PWR_OFF;
    st->output = CZ_AUDIO_OUT_HEADPHONES;
    if (core.sink->underruns)
        st->underruns = core.sink->underruns();
}

static audio_backend_t sink_be = {
    .name = "sink",
    .choose = sink_choose,
    .open = sink_open,
    .write = sink_write,
    .queued = sink_queued,
    .flush = sink_flush,
    .drain = sink_drain,
    .close = sink_close,
    .set_volume = sink_set_volume,
    .headphones = sink_headphones,
    .status = sink_status,
};

int cz_audio_set_sink(const cz_audio_ops_t *ops)
{
    if (!core.local_be)
        return -CZ_ENODEV;
    if (ops == &core_ops || (ops && !ops->write))
        return -CZ_EINVAL;
    cz_mutex_lock(&core.lock);
    if (ops == core.sink) {
        cz_mutex_unlock(&core.lock);
        return 0;
    }
    if (core.be_open) {                        /* finish on the old output */
        bool user = core.owner == OWN_USER;
        be_stop();
        if (!user)
            core.owner = OWN_NONE;             /* a beep stream: the worker restarts it */
    }
    core.saved = 0;                            /* held frames: old output format */
    core.sink = ops;
    if (ops) {
        sink_be.name = ops->name ? ops->name : "sink";
        core.be = &sink_be;
    } else {
        core.be = core.local_be;
    }
    core_ops.name = core.be->name;
    if (core.be->set_volume)
        core.be->set_volume(cz_audio_get_volume());
    if (core.owner == OWN_USER) {              /* re-plan the conversion chain */
        u32 orate;
        int och;
        choose_format(core.rate, core.ch, &orate, &och);
        cz_resampler_destroy(core.rs);
        core.rs = NULL;
        if (core.rate != orate)
            core.rs = cz_resampler_create(core.rate, orate, CZ_MIN(core.ch, och), CZ_RESAMPLE_SINC);
        core.orate = orate;
        core.och = och;
        if (core.rate != orate && !core.rs)
            core.owner = OWN_NONE;             /* out of memory: writes fail */
    }
    bool beep = core.beep_active;
    cz_mutex_unlock(&core.lock);
    if (beep)
        cz_sem_post(&core.beep_sem);
    CZ_LOGI(AUDIO_TAG, "output -> %s", core.be->name);
    return 0;
}

/* The audio core's HAL ops, for code that temporarily registers its own HAL
 * backend and restores this one later.  Weak so that a HAL-level getter
 * (returning whatever is registered) can replace it. */
__attribute__((weak)) const cz_audio_ops_t *cz_audio_get_backend(void)
{
    return &core_ops;
}

/* ---- registration / init --------------------------------------------------------- */
void audio_core_register(const audio_backend_t *be)
{
    core.be = be;
    core.local_be = be;
    core_ops.name = be->name;
    cz_audio_register_backend(&core_ops);
}

static int audio_init(void)
{
    cz_mutex_init(&core.lock);
    cz_sem_init(&core.beep_sem, 0);
#ifdef CZ_AUDIO_FORCE_RATE
    core.force_rate = CZ_AUDIO_FORCE_RATE;
#endif
    int r;
    cz_platform_t plat = cz_platform();
#ifdef CZ_AUDIO_FORCE_HW
    plat = CZ_PLATFORM_HW;              /* debug: exercise the HW probe path in QEMU */
#endif
    switch (plat) {
    case CZ_PLATFORM_HW:
        r = audio_hw_init();
        break;
    default:
        if (cz_pv_present() && (CZ_PV_HDR->host_features & CZPV_F_AUDIO))
            r = audio_pv_init();
        else
            r = audio_null_init();
        break;
    }
    if (r < 0)
        CZ_LOGE(AUDIO_TAG, "audio backend init failed: %d", r);
    return 0;
}
CZ_INIT(audio_init, CZ_INIT_DRIVER);

/* restore the saved volume once settings are available */
static int audio_settings_init(void)
{
    int v = cz_setting_get_int("audio.volume", cz_audio_get_volume());
    cz_audio_set_volume(v);
    return 0;
}
CZ_INIT(audio_settings_init, CZ_INIT_APP);
