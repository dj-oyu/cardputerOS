/* Audio driver core: the cz_audio_ops_t registered with the HAL, and the
 * streams of cz/audio_stream.h.
 *
 *  stream --[resampler]--[mono->stereo]--[volume]--+--[+beep]--> backend
 *
 * The output is always stereo at 44.1 kHz or more (choose_rate), so that no
 * stream that joins later, or the next track, loses anything.
 *
 * One stream playing (the usual case): its writer hands the converted frames
 * to the backend itself, without a copy when there is nothing to convert.
 *
 * Several playing: each writer fills the ring of its stream, and the "audio"
 * thread mixes them into the backend, which it keeps filled to MIX_TARGET_MS.
 * It wakes up when the queue has run down to 60 % of that.  A stream that plays
 * but has no data yet is waited for until MIX_LOW_MS are left, then left out
 * until it writes again, so a stalled client only loses its own sound.
 * Who writes to the backend is decided anew at each write (alone()): a writer
 * that is alone again first writes what its ring still holds.
 *
 * Locks: `lock` covers all state and all backend calls (it is held across a
 * blocking backend write, at most ~40 ms, and given up between the chunks of a
 * long one).  A writer that waits for room in its ring does not hold it.
 * There is no second lock, so no order to observe; backends and sinks must not
 * call back into the core from their ops.
 *
 * Output rate: changes only while nothing is queued that was converted to the old one,
 * see cz_audio_stream_format().
 *
 * Output: the platform backend (es8389 / pv-audio / null), or an external
 * sink set with cz_audio_set_sink() (e.g. Bluetooth A2DP).  When no stream has
 * been written for IDLE_SUSPEND_MS the backend stream stops (codec can power down,
 * PM hold released); the next write restarts it.                            */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/pv_guest.h>
#include <cz/audio_util.h>
#include <cz/audio_drv.h>
#include <cz/audio_stream.h>
#include <string.h>
#include "audio_priv.h"

#define MAX_STREAMS  8
#define TMP_FRAMES   1024          /* conversion and mixing chunk (output frames) */
#define RING_FRAMES  8192          /* a stream's ring (output frames, a power of 2): 85..185 ms */
#define SAVE_FRAMES  32768         /* pause: held frames (>= backend buffer) */
#define LIVE_MS      300           /* a stream that wrote this recently is playing */
#define MIX_TARGET_MS 100          /* mixing: the backend's queue (a sink: SINK_*) */
#define MIX_LOW_MS   40
#define SINK_TARGET_MS 120
#define SINK_LOW_MS  60
#define GAIN_UP_MS   150           /* ramps, for the full range */
#define GAIN_DOWN_MS 30
#define DUCK_GAIN    16462         /* -12 dB */
#define BEEP_AMP     9000          /* ~ -11 dBFS before volume               */
#define BEEP_RATE    48000
#define USER_IDLE_MS 100           /* a direct writer pauses longer: the thread plays the beep */
#ifndef IDLE_SUSPEND_MS
#define IDLE_SUSPEND_MS 3000       /* stop the backend of unused streams     */
#endif

struct cz_audio_stream {
    bool used, closing;
    bool hal;                      /* opened by cz_audio_open()              */
    bool paused;
    bool fresh;                    /* nothing written since open or flush    */
    bool dry;                      /* mixing goes on without it              */
    char name[16];
    void *owner, *app;             /* thread; its app (CZ_TLS_UI)            */
    u32  seq;                      /* order of opening                       */
    u32  rate; int ch; u32 flags;
    int  volume;
    u32  gain;                     /* Q16, follows the wanted one            */
    cz_resampler_t *rs;
    u32  conv_rate;                /* output rate rs (or its absence) is for, 0: none */
    i16 *ring;                     /* RING_FRAMES stereo frames, output rate */
    u32  rd, wr;
    i16 *save;                     /* frames taken back from the backend by a pause */
    size_t saved, save_pos;
    u64  last_write_ms;
    u64  end_pos;                  /* core.frames_written after its last frame */
    int  busy;                     /* writers inside                         */
    cz_waitq_t wq;                 /* room in the ring, state changes        */
    u64  frames;
    u32  late;
};

static struct {
    const audio_backend_t *be;     /* current output: local_be or sink_be    */
    const audio_backend_t *local_be;
    const cz_audio_ops_t *sink;
    cz_mutex_t lock;
    int  lock_waiters;
    u32  orate;                    /* output rate (also while suspended)     */
    bool be_open;                  /* backend stream running                 */
    u32  force_rate;               /* debug: force backend rate (0 = auto)   */
    u64  frames_written;           /* frames given to the backend            */
    u32  seq;
    bool no_kick;                  /* the thread sleeps until the queue has run down */
    /* beep */
    cz_tone_t beep;
    volatile bool beep_active;
    u32  beep_freq;
    cz_sem_t sem;                  /* wakes the thread                       */
    cz_thread_t *worker;
} core;

static struct cz_audio_stream streams[MAX_STREAMS];
#define FOR_STREAMS(s) for (cz_audio_stream_t *s = streams; s < streams + MAX_STREAMS; s++) if (s->used)

static bool worker_start(void);

static i16 tmp_buf[TMP_FRAMES * 2];     /* under lock, never across an unlock */
static i32 acc_buf[TMP_FRAMES * 2];

static void lock(void)
{
    if (cz_mutex_trylock(&core.lock))
        return;
    core.lock_waiters++;
    cz_mutex_lock(&core.lock);
    core.lock_waiters--;
}
static void unlock(void) { cz_mutex_unlock(&core.lock); }
static void kick(void) { cz_sem_post(&core.sem); }

/* ---- helpers ------------------------------------------------------------------ */
static u32 choose_rate(u32 rate)
{
    if (core.force_rate && core.be == core.local_be)     /* debug, local output only */
        return core.force_rate;
    bool f11k = rate % 11025 == 0;
    if (rate < 44100)
        rate = f11k ? 44100 : 48000;
    else if (rate > 96000)
        rate = f11k ? 88200 : 96000;
    u32 orate = rate;
    int och = 2;
    core.be->choose(rate, 2, &orate, &och);
    return orate;
}

static inline u32 ms_of(size_t frames) { return (u32)((u64)frames * 1000 / core.orate); }

static inline size_t pending(const cz_audio_stream_t *s) { return s->saved - s->save_pos + (s->wr - s->rd); }

/* it plays: something is queued here, or it wrote a moment ago */
static bool active(const cz_audio_stream_t *s)
{
    return s->used && !s->paused &&
           (pending(s) || (!s->fresh && !s->closing && cz_time_ms() - s->last_write_ms < LIVE_MS));
}

/* no stream but s plays: s writes to the backend itself */
static bool alone(const cz_audio_stream_t *s)
{
    FOR_STREAMS(o)
        if (o != s && active(o))
            return false;
    return true;
}

/* no stream but s has anything in the output's present rate */
static bool rate_free(const cz_audio_stream_t *s)
{
    FOR_STREAMS(o)
        if (o != s && (pending(o) || active(o)))
            return false;
    return true;
}

static u32 wanted_gain(const cz_audio_stream_t *s)
{
    u32 g = cz_audio_volume_gain_q16(s->volume);
    if (!(s->flags & CZ_AUDIO_STREAM_DUCK))
        FOR_STREAMS(o)
            if ((o->flags & CZ_AUDIO_STREAM_DUCK) && active(o))
                return (u32)(((u64)g * DUCK_GAIN) >> 16);
    return g;
}
static inline u32 gain_step(u32 ms) { return (u32)(65536ull * 1000 / ((u64)ms * core.orate)) + 1; }

static void beep_retime(u32 rate)
{
    /* re-generate the remainder of an active beep at a new output rate */
    if (!core.beep_active || core.beep.rate == rate)
        return;
    u32 left = core.beep.len > core.beep.pos ? core.beep.len - core.beep.pos : 0;
    cz_tone_init(&core.beep, core.beep_freq, rate, (u32)((u64)left * rate / core.beep.rate),
                 BEEP_AMP, rate * 3 / 1000);
    if (!core.beep.len)
        core.beep_active = false;
}

static void mix_beep(i16 *frames, size_t n)
{
    if (!core.beep_active)
        return;
    cz_tone_render(&core.beep, frames, n, 2, true);
    if (cz_tone_done(&core.beep))
        core.beep_active = false;
}

static int be_write_all(const i16 *f, size_t n)
{
    size_t done = 0;
    while (done < n) {
        int r = core.be->write(f + done * 2, n - done);
        if (r < 0)
            return r;
        if (r == 0)
            cz_yield();
        done += (size_t)r;
        core.frames_written += (size_t)r;
    }
    return (int)n;
}

/* (re)start the backend at orate; caller holds lock */
static int be_start(u32 orate)
{
    if (core.be_open && core.orate == orate)
        return 0;
    if (core.be_open)
        core.be->drain();
    int r = core.be->open(orate, 2);
    if (r < 0) {
        if (core.be_open) {
            core.be_open = false;
            cz_pm_release(CZ_PM_HOLD_CPU);
        }
        CZ_LOGE(AUDIO_TAG, "backend open %u Hz failed: %d", (unsigned)orate, r);
        return r;
    }
    if (!core.be_open)
        cz_pm_hold(CZ_PM_HOLD_CPU);        /* keep the CPU running while audio plays */
    core.be_open = true;
    core.orate = orate;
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

/* frames of s in the backend, not played yet (output rate) */
static size_t in_backend(const cz_audio_stream_t *s)
{
    if (!core.be_open)
        return 0;
    i64 played = (i64)core.frames_written - (i64)core.be->queued();
    i64 left = (i64)s->end_pos - played;
    return s->end_pos && left > 0 ? (size_t)left : 0;
}

/* ---- a stream's frames ----------------------------------------------------------- */
static void drop_pending(cz_audio_stream_t *s)
{
    s->saved = s->save_pos = 0;
    cz_free(s->save);
    s->save = NULL;
    s->rd = s->wr;
}

/* the next queued frames in one piece */
static i16 *peek(cz_audio_stream_t *s, size_t *n)
{
    if (s->save_pos < s->saved) {
        *n = s->saved - s->save_pos;
        return s->save + 2 * s->save_pos;
    }
    u32 at = s->rd % RING_FRAMES;
    *n = CZ_MIN(s->wr - s->rd, RING_FRAMES - at);
    return s->ring ? s->ring + 2 * at : NULL;
}

static void consume(cz_audio_stream_t *s, size_t n)
{
    if (s->save_pos < s->saved) {
        s->save_pos += n;
        if (s->save_pos == s->saved) {
            s->saved = s->save_pos = 0;
            cz_free(s->save);
            s->save = NULL;
        }
    } else {
        s->rd += (u32)n;
    }
}

/* the converter for the present output rate */
static int conv_setup(cz_audio_stream_t *s)
{
    if (s->conv_rate == core.orate)
        return 0;
    cz_resampler_destroy(s->rs);
    s->rs = NULL;
    s->conv_rate = 0;
    if (s->rate != core.orate) {
        s->rs = cz_resampler_create(s->rate, core.orate, s->ch, CZ_RESAMPLE_SINC);
        if (!s->rs)
            return -CZ_ENOMEM;
    }
    s->conv_rate = core.orate;
    return 0;
}

/* Up to n frames of the user's -> stereo frames in tmp_buf; *used of them. */
static size_t convert(cz_audio_stream_t *s, const i16 *f, size_t n, size_t *used)
{
    size_t got;
    *used = n;
    if (s->rs) {
        got = cz_resampler_process(s->rs, f, used, tmp_buf, TMP_FRAMES);
    } else {
        *used = got = CZ_MIN(n, (size_t)TMP_FRAMES);
        memcpy(tmp_buf, f, got * (size_t)s->ch * sizeof(i16));
    }
    if (s->ch == 1)
        cz_audio_mono_to_stereo(tmp_buf, tmp_buf, got);
    return got;
}

/* s is alone: n frames (volume and beep are applied in place) to the backend */
static int put_direct(cz_audio_stream_t *s, i16 *f, size_t n)
{
    u32 want = wanted_gain(s);
    if (want != 65536 || s->gain != want)
        cz_audio_scale_ramp(f, n, &s->gain, want, gain_step(GAIN_UP_MS), gain_step(GAIN_DOWN_MS));
    mix_beep(f, n);
    int r = be_write_all(f, n);
    s->end_pos = core.frames_written;
    return r;
}

static int put_pending(cz_audio_stream_t *s)
{
    size_t n;
    while (pending(s)) {
        i16 *p = peek(s, &n);
        n = CZ_MIN(n, (size_t)TMP_FRAMES);
        int r = put_direct(s, p, n);
        consume(s, n);
        if (r < 0)
            return r;
    }
    return 0;
}

static void put_ring(cz_audio_stream_t *s, const i16 *f, size_t n)
{
    while (n) {
        u32 at = s->wr % RING_FRAMES;
        size_t k = CZ_MIN(n, (size_t)(RING_FRAMES - at));
        memcpy(s->ring + 2 * at, f, k * 4);
        s->wr += (u32)k;
        f += 2 * k;
        n -= k;
    }
    s->dry = false;
    if (!core.no_kick)
        kick();
}

/* Wait until TMP_FRAMES of output can be taken from s.  Returns 1 when it writes to
 * the backend itself, 0 when into its ring, <0 when it cannot (paused, closed).
 * Gives up the lock while it waits. */
static int ready(cz_audio_stream_t *s, bool closing)
{
    for (;;) {
        if (!s->used || (s->closing && !closing))
            return -CZ_EINVAL;
        if (s->paused)
            return -CZ_EAGAIN;
        int r = core.be_open ? 0 : be_start(core.orate);      /* was suspended */
        if (r == 0)
            r = conv_setup(s);
        if (r < 0)
            return r;
        if (alone(s)) {
            r = put_pending(s);
            return r < 0 ? r : 1;
        }
        if (!s->ring) {
            s->ring = cz_malloc(RING_FRAMES * 4);
            if (!s->ring)
                return -CZ_ENOMEM;
        }
        if (RING_FRAMES - (s->wr - s->rd) >= TMP_FRAMES)
            return 0;
        s->busy++;
        unlock();
        cz_waitq_wait(&s->wq, 500);
        lock();
        if (--s->busy == 0 && s->closing)
            cz_waitq_wake_all(&s->wq);
        s->last_write_ms = cz_time_ms();
    }
}

/* the resampler still holds the last frames of the format that ends */
static void put_tail(cz_audio_stream_t *s)
{
    while (s->rs && s->conv_rate == core.orate) {
        int r = ready(s, true);
        if (r < 0 || !s->rs)
            break;
        size_t got = cz_resampler_flush(s->rs, tmp_buf, TMP_FRAMES);
        if (!got)
            break;
        if (s->ch == 1)
            cz_audio_mono_to_stereo(tmp_buf, tmp_buf, got);
        if (r)
            put_direct(s, tmp_buf, got);
        else
            put_ring(s, tmp_buf, got);
    }
    cz_resampler_destroy(s->rs);
    s->rs = NULL;
    s->conv_rate = 0;
}

/* ---- the streams' API ----------------------------------------------------------------- */
static bool format_ok(u32 rate, int ch) { return rate >= 4000 && rate <= 192000 && ch >= 1 && ch <= 2; }

static int stream_open(cz_audio_stream_t **out, const char *name, u32 rate, int ch, u32 flags, bool hal)
{
    *out = NULL;
    if (!core.be)
        return -CZ_ENODEV;
    if (!format_ok(rate, ch))
        return -CZ_EINVAL;
    lock();
    cz_audio_stream_t *s = NULL, *old = NULL;
    for (cz_audio_stream_t *o = streams; o < streams + MAX_STREAMS; o++) {
        if (!o->used) {
            s = o;
            break;
        }
        /* left open by a thread that is gone, probably */
        if (o->hal && !o->closing && !o->busy && !o->paused && !active(o) &&
            cz_time_ms() - o->last_write_ms > 10000 && (!old || o->last_write_ms < old->last_write_ms))
            old = o;
    }
    if (!s && old) {
        drop_pending(old);
        cz_resampler_destroy(old->rs);
        cz_free(old->ring);
        s = old;
    }
    if (!s) {
        unlock();
        return -CZ_EBUSY;
    }
    memset(s, 0, sizeof(*s));
    cz_waitq_init(&s->wq);
    strlcpy(s->name, name && name[0] ? name : "app", sizeof(s->name));
    s->owner = cz_thread_self();
    s->app = cz_thread_local(CZ_TLS_UI);
    s->hal = hal;
    s->rate = rate;
    s->ch = ch;
    s->flags = flags;
    s->volume = 100;
    s->fresh = true;
    s->last_write_ms = cz_time_ms();
    s->seq = ++core.seq;
    u32 orate = core.orate && !rate_free(s) ? core.orate : choose_rate(rate);
    int r = be_start(orate);
    if (r < 0) {
        unlock();
        return r;
    }
    s->used = true;
    s->gain = wanted_gain(s);
    r = conv_setup(s);
    if (r == 0 && !worker_start())
        r = -CZ_ENOMEM;
    if (r < 0) {
        cz_resampler_destroy(s->rs);
        s->used = false;
        unlock();
        return r;
    }
    CZ_LOGD(AUDIO_TAG, "open %s: %u Hz %dch -> %s %u Hz%s", s->name, (unsigned)rate, ch, core.be->name,
            (unsigned)orate, s->rs ? " (resampling)" : "");
    unlock();
    kick();                                    /* arm the idle check */
    *out = s;
    return 0;
}

int cz_audio_stream_open(cz_audio_stream_t **out, const char *name, u32 rate, int channels, u32 flags)
{
    return out ? stream_open(out, name, rate, channels, flags, false) : -CZ_EINVAL;
}

int cz_audio_stream_write(cz_audio_stream_t *s, const i16 *f, size_t n)
{
    if (!s || !s->used || s->closing)
        return -CZ_EINVAL;
    if (!f || !n)
        return 0;
    lock();
    size_t done = 0;
    int r = 0;
    s->last_write_ms = cz_time_ms();
    while (done < n) {
        r = ready(s, false);
        if (r < 0)
            break;
        const i16 *src = f + done * (size_t)s->ch;
        size_t used, got;
        bool plain = r && !s->rs && s->ch == 2 && !core.beep_active && s->gain == 65536 && wanted_gain(s) == 65536;
        s->fresh = false;
        if (plain) {                           /* zero copy */
            used = CZ_MIN(n - done, (size_t)TMP_FRAMES);
            r = be_write_all(src, used);
            s->end_pos = core.frames_written;
        } else {
            got = convert(s, src, n - done, &used);
            if (r)
                r = put_direct(s, tmp_buf, got);
            else
                put_ring(s, tmp_buf, got);
        }
        if (r < 0)
            break;
        done += used;
        s->frames += used;
        if (core.lock_waiters && done < n) {   /* somebody wants to open, pause, ... */
            s->busy++;
            unlock();
            cz_yield();
            lock();
            if (--s->busy == 0 && s->closing)
                cz_waitq_wake_all(&s->wq);
        }
    }
    s->last_write_ms = cz_time_ms();
    unlock();
    return done ? (int)done : r;
}

size_t cz_audio_stream_queued(cz_audio_stream_t *s)
{
    if (!s || !s->used || !core.be || !core.orate)
        return 0;
    size_t q = pending(s) + in_backend(s);
    return s->rate == core.orate ? q : (size_t)((u64)q * s->rate / core.orate);
}

int cz_audio_stream_format(cz_audio_stream_t *s, u32 rate, int ch)
{
    if (!s || !s->used || s->closing || !format_ok(rate, ch))
        return -CZ_EINVAL;
    lock();
    if (s->paused) {                           /* a new format ends a pause */
        s->paused = false;
        drop_pending(s);
        s->fresh = true;
    }
    int r = 0;
    if (s->rate != rate || s->ch != ch) {
        if (!s->fresh)
            put_tail(s);
        cz_resampler_destroy(s->rs);
        s->rs = NULL;
        s->conv_rate = 0;
        s->rate = rate;
        s->ch = ch;
        bool empty = s->fresh || (!pending(s) && !in_backend(s));
        if (empty && rate_free(s)) {
            u32 want = choose_rate(rate);
            if (want != core.orate || !core.be_open)
                r = be_start(want);
        }
        if (r == 0)
            r = conv_setup(s);
        CZ_LOGD(AUDIO_TAG, "%s: now %u Hz %dch -> %u Hz%s", s->name, (unsigned)rate, ch, (unsigned)core.orate,
                empty ? "" : ", gapless");
    }
    s->last_write_ms = cz_time_ms();
    unlock();
    return r;
}

int cz_audio_stream_flush(cz_audio_stream_t *s)
{
    if (!s || !s->used)
        return -CZ_EINVAL;
    lock();
    bool mine = core.be_open && alone(s) && !s->fresh;
    drop_pending(s);
    cz_resampler_reset(s->rs);
    if (mine)
        be_flush(NULL, 0);
    s->end_pos = 0;
    s->fresh = true;
    s->last_write_ms = cz_time_ms();
    unlock();
    cz_waitq_wake_all(&s->wq);
    return 0;
}

int cz_audio_stream_pause(cz_audio_stream_t *s, bool on)
{
    if (!s || !s->used || s->closing)
        return -CZ_EINVAL;
    int r = 0;
    lock();
    if (on && !s->paused) {
        /* alone: take back what the backend has not played.  Else its frames are
         * mixed with the others', and up to MIX_TARGET_MS of them still play. */
        if (alone(s) && core.be_open && s->save_pos == s->saved && in_backend(s)) {
            s->save = cz_malloc(SAVE_FRAMES * 4);
            s->saved = be_flush(s->save, s->save ? SAVE_FRAMES : 0);
            s->save_pos = 0;
            s->end_pos = 0;
            if (!s->saved) {
                cz_free(s->save);
                s->save = NULL;
            }
        }
        s->paused = true;
        cz_waitq_wake_all(&s->wq);
    } else if (!on && s->paused) {
        s->paused = false;
        if (pending(s)) {                      /* play the held frames first */
            if (alone(s)) {
                r = core.be_open ? 0 : be_start(core.orate);
                if (r == 0)
                    r = put_pending(s);
            } else {
                s->dry = false;
                kick();
            }
        }
        s->last_write_ms = cz_time_ms();
    }
    unlock();
    return r < 0 ? r : 0;
}

void cz_audio_stream_set_volume(cz_audio_stream_t *s, int percent)
{
    if (!s || !s->used)
        return;
    s->volume = CZ_CLAMP(percent, 0, 100);
    if (s->fresh)
        s->gain = wanted_gain(s);
}

static void stream_close(cz_audio_stream_t *s, bool drop)
{
    lock();
    if (!s->used || s->closing) {
        unlock();
        return;
    }
    s->closing = true;
    while (s->busy) {                          /* another thread is in a write */
        cz_waitq_wake_all(&s->wq);
        unlock();
        cz_waitq_wait(&s->wq, 100);
        lock();
    }
    if (s->paused || drop) {                   /* close while paused: drop it */
        drop_pending(s);
        s->paused = false;
    } else if (!s->fresh) {
        put_tail(s);
        /* wait for the mixer, unless it stopped moving */
        u32 rd = s->rd - 1;
        while (pending(s) && !alone(s) && (rd != s->rd || s->save_pos < s->saved)) {
            rd = s->rd;
            kick();
            unlock();
            cz_waitq_wait(&s->wq, 500);
            lock();
        }
        if (pending(s) && core.be_open && alone(s))
            put_pending(s);
        /* wait for our end without the lock, others may open or go on meanwhile
         * (alone, be_stop() drains the last few ms) */
        u32 ms = ms_of(in_backend(s)), rest = alone(s) ? 15 : 0;
        if (ms > rest) {
            unlock();
            cz_sleep_ms(ms - rest);
            lock();
        }
    }
    drop_pending(s);
    cz_resampler_destroy(s->rs);
    cz_free(s->ring);
    s->rs = NULL;
    s->ring = NULL;
    s->used = false;
    if (alone(s) && !core.beep_active)         /* nobody plays: also when others are open */
        be_stop();
    unlock();
    kick();                                    /* a beep that is still to play */
}

void cz_audio_stream_close(cz_audio_stream_t *s)
{
    if (s)
        stream_close(s, false);
}

int cz_audio_stream_close_thread(void *t)
{
    int n = 0;
    FOR_STREAMS(s)
        if (s->owner == t) {
            stream_close(s, true);
            n++;
        }
    return n;
}

int cz_audio_stream_list(cz_audio_stream_info_t *v, int max)
{
    int n = 0;
    FOR_STREAMS(s) {
        if (n < max) {
            cz_audio_stream_info_t *i = &v[n];
            memset(i, 0, sizeof(*i));
            strlcpy(i->name, s->name, sizeof(i->name));
            i->rate = s->rate;
            i->channels = s->ch;
            i->flags = s->flags;
            i->volume = s->volume;
            i->playing = active(s);
            i->paused = s->paused;
            i->resampling = s->rs != NULL;
            i->queued = cz_audio_stream_queued(s);
            i->frames = s->frames;
            i->late = s->late;
        }
        n++;
    }
    return n;
}

/* ---- HAL ops: one stream per thread ------------------------------------------------------ */
/* The calling thread's stream; else (exact false) the latest of its app, else the
 * latest: an app may open in one thread and write in another. */
static cz_audio_stream_t *hal_stream(bool exact)
{
    cz_audio_stream_t *best = NULL;
    int bs = 0;
    void *self = cz_thread_self(), *app = cz_thread_local(CZ_TLS_UI);
    FOR_STREAMS(s) {
        if (!s->hal || s->closing)
            continue;
        int score = s->owner == self ? 3 : app && s->app == app ? 2 : 1;
        if (exact && score < 3)
            continue;
        if (score > bs || (score == bs && s->seq > best->seq)) {
            best = s;
            bs = score;
        }
    }
    return best;
}

static int core_open(u32 rate, int ch)
{
    cz_audio_stream_t *s = hal_stream(true);
    if (s)
        return cz_audio_stream_format(s, rate, ch);
    return stream_open(&s, cz_thread_name(cz_thread_self()), rate, ch, 0, true);
}

static int core_write(const i16 *f, size_t n)
{
    return core.be ? cz_audio_stream_write(hal_stream(false), f, n) : -CZ_ENODEV;
}

static size_t core_queued(void) { return cz_audio_stream_queued(hal_stream(false)); }
static void core_close(void) { cz_audio_stream_close(hal_stream(false)); }

static int core_flush(void)
{
    if (!core.be)
        return -CZ_ENODEV;
    cz_audio_stream_t *s = hal_stream(false);
    return s ? cz_audio_stream_flush(s) : 0;
}

static int core_pause(bool on)
{
    return core.be ? cz_audio_stream_pause(hal_stream(false), on) : -CZ_ENODEV;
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

/* ---- the thread: mixing, beeps, idle suspend ------------------------------------------- */
/* n frames of every stream that has any (and the beep) to the backend */
static int mix_block(size_t n)
{
    const u32 up = gain_step(GAIN_UP_MS), down = gain_step(GAIN_DOWN_MS);
    memset(acc_buf, 0, n * 2 * sizeof(i32));
    u32 used = 0;
    FOR_STREAMS(s) {
        if (s->paused || !pending(s))
            continue;
        u32 want = wanted_gain(s);
        used |= 1u << (s - streams);
        for (size_t at = 0; at < n && pending(s);) {
            size_t k;
            const i16 *p = peek(s, &k);
            k = CZ_MIN(k, n - at);
            cz_audio_mix_ramp(acc_buf + 2 * at, p, k, &s->gain, want, up, down);
            consume(s, k);
            at += k;
        }
    }
    cz_audio_sat_block(tmp_buf, acc_buf, n * 2);
    mix_beep(tmp_buf, n);
    int r = be_write_all(tmp_buf, n);
    FOR_STREAMS(s) {
        if (!(used & (1u << (s - streams))))
            continue;
        s->end_pos = core.frames_written;
        if (s->busy || s->closing)
            cz_waitq_wake_all(&s->wq);
    }
    return r;
}

/* No sound to make: stop the output when nobody has it open, or after a while.
 * Returns the time to the next look, -1: nothing to do. */
static int idle_step(void)
{
    if (!core.be_open)
        return -1;
    bool open = false;
    u64 last = 0;
    FOR_STREAMS(s) {
        open = true;
        last = CZ_MAX(last, s->last_write_ms);
    }
    if (!open) {                               /* the end of a beep */
        be_stop();
        return -1;
    }
    u64 idle = cz_time_ms() - last;
    if (idle < IDLE_SUSPEND_MS)
        return (int)(IDLE_SUSPEND_MS - idle);
    if (core.be->queued())
        return 1000;
    CZ_LOGD(AUDIO_TAG, "idle for %u ms: output suspended", (unsigned)IDLE_SUSPEND_MS);
    be_stop();
    return -1;
}

/* One round under the lock; returns how long to sleep (-1: until a kick). */
static int mix_step(void)
{
    core.no_kick = false;
    bool have = false;
    u64 now = cz_time_ms(), direct = 0;
    FOR_STREAMS(s) {
        if (s->paused)
            continue;
        if (pending(s))
            have = true;
        else if (active(s))
            direct = CZ_MAX(direct, s->last_write_ms);
    }
    if (!have) {
        if (!core.beep_active)
            return idle_step();
        if (direct && now - direct <= USER_IDLE_MS)       /* mixed in by the writer */
            return (int)(USER_IDLE_MS - (now - direct)) + 1;
    }
    if (!core.be_open && be_start(core.orate && have ? core.orate : choose_rate(BEEP_RATE)) < 0) {
        core.beep_active = false;
        FOR_STREAMS(s) {
            if (!s->paused)
                drop_pending(s);
            cz_waitq_wake_all(&s->wq);
        }
        return -1;
    }
    const bool sink = core.be != core.local_be;
    cz_audio_status_t st = { 0 };
    if (core.be->status)
        core.be->status(&st);
    size_t target = (size_t)core.orate * (sink ? SINK_TARGET_MS : MIX_TARGET_MS) / 1000;
    if (st.buffer_frames)
        target = CZ_MIN(target, (size_t)st.buffer_frames * 3 / 4);
    const size_t refill = target * 6 / 10;
    const size_t low = CZ_MIN((size_t)core.orate * (sink ? SINK_LOW_MS : MIX_LOW_MS) / 1000, refill);
    size_t q = core.be->queued();
    if (q > refill) {
        core.no_kick = true;
        return (int)ms_of(q - refill) + 1;
    }
    while (q < target) {
        size_t n = TMP_FRAMES;
        bool any = false, waiting = false;
        FOR_STREAMS(s) {
            if (s->paused)
                continue;
            size_t k = pending(s);
            if (k) {
                any = true;
                n = CZ_MIN(n, k);
            } else if (active(s) && !s->dry) {
                waiting = true;
            }
        }
        if (!any && !core.beep_active)
            break;
        if (waiting && q > low)
            return (int)ms_of(q - low) + 1;    /* its next write wakes us sooner */
        if (waiting)
            FOR_STREAMS(s)
                if (active(s) && !pending(s) && !s->dry) {
                    s->dry = true;             /* late: go on without it */
                    s->late++;
                }
        if (!any)
            n = CZ_MIN(n, (size_t)(core.beep.len - core.beep.pos));
        if (mix_block(n) < 0) {
            core.beep_active = false;
            FOR_STREAMS(s)
                if (!s->paused)
                    drop_pending(s);
            break;
        }
        q += n;
    }
    FOR_STREAMS(s)
        if (!s->paused && pending(s))
            have = false;
    if (!have || core.beep_active) {           /* more to come */
        core.no_kick = q > refill;
        return q > refill ? (int)ms_of(q - refill) + 1 : 1;
    }
    return idle_step();
}

static void worker_thread(void *arg)
{
    int timeout = 0;
    for (;;) {
        cz_sem_wait(&core.sem, timeout);
        while (cz_sem_wait(&core.sem, 0) == 0)
            ;                                  /* several kicks, one round */
        lock();
        timeout = mix_step();
        unlock();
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
    cz_tone_init(&core.beep, freq, rate, rate * ms / 1000, BEEP_AMP, rate * 3 / 1000);
    if (!worker_start())
        return -CZ_ENOMEM;
    core.beep_active = true;
    core.no_kick = false;
    kick();
    return 0;
}

/* ---- status / misc ------------------------------------------------------------- */
bool cz_audio_is_open(void)
{
    FOR_STREAMS(s)
        return true;
    return false;
}

/* the stream the status describes: one that plays, else the first */
static cz_audio_stream_t *main_stream(void)
{
    cz_audio_stream_t *first = NULL;
    FOR_STREAMS(s) {
        if (active(s))
            return s;
        if (!first)
            first = s;
    }
    return first;
}

int cz_audio_status(cz_audio_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->volume = cz_audio_get_volume();
    if (!core.be)
        return -CZ_ENODEV;
    const cz_audio_stream_t *s = main_stream();
    st->backend = core.be->name;
    st->beeping = core.beep_active;
    if (s) {
        st->open = true;
        st->rate = s->rate;
        st->channels = s->ch;
        st->resampling = s->rs != NULL;
        st->paused = s->paused;
    }
    st->out_rate = core.be_open ? core.orate : 0;
    st->out_channels = core.be_open ? 2 : 0;
    st->frames_written = core.frames_written;
    st->queued = core.be_open ? core.be->queued() : 0;
    st->output = CZ_AUDIO_OUT_SPEAKER;
    if (core.be->status)
        core.be->status(st);
    return 0;
}

int cz_audio_tone(u32 freq, u32 ms, int amp_percent) { return audio_core_tone(freq, ms, amp_percent, 100, 0); }

int audio_core_tone(u32 freq, u32 ms, int amp_percent, int volume, u32 flags)
{
    if (!core.be)
        return -CZ_ENODEV;
    if (freq < 20 || freq > 20000 || ms < 1 || ms > 60000)
        return -CZ_EINVAL;
    const u32 rate = 48000;
    cz_audio_stream_t *s;
    int r = cz_audio_stream_open(&s, "tone", rate, 2, flags);
    if (r < 0)
        return r;
    cz_audio_stream_set_volume(s, volume);
    cz_tone_t t;
    cz_tone_init(&t, freq, rate, (u32)((u64)rate * ms / 1000), 32767 * CZ_CLAMP(amp_percent, 1, 100) / 100,
                 rate * 5 / 1000);
    i16 buf[256 * 2];
    size_t n;
    while ((n = cz_tone_render(&t, buf, 256, 2, false)) > 0) {
        r = cz_audio_stream_write(s, buf, n);
        if (r < 0)
            break;
    }
    cz_audio_stream_close(s);
    return r < 0 ? r : 0;
}

void audio_core_force_rate(u32 rate) { core.force_rate = rate; }
u32  audio_core_forced_rate(void) { return core.force_rate; }

/* ---- external sink ------------------------------------------------------------------ */
static void sink_choose(u32 rate, int ch, u32 *orate, int *och)
{
    /* Bluetooth runs at 44.1 or 48 kHz: come down to that with our own filter */
    *orate = rate <= 48000 ? rate : rate % 11025 == 0 ? 44100 : 48000;
    *och = ch;
}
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
            core.sink->open(core.orate, 2);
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
    lock();
    if (ops == core.sink) {
        unlock();
        return 0;
    }
    be_stop();                                 /* finish on the old output */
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
    /* the rate for the new output; frames converted to another one are lost */
    int n = 0;
    cz_audio_stream_t *one = NULL;
    FOR_STREAMS(s) {
        s->end_pos = 0;
        one = s;
        n++;
    }
    if (n) {
        u32 orate = choose_rate(n == 1 ? one->rate : core.orate);
        if (orate != core.orate)
            FOR_STREAMS(s)
                drop_pending(s);
        core.orate = orate;
    }
    unlock();
    kick();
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
    cz_sem_init(&core.sem, 0);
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
