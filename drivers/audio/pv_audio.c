/* Paravirtual audio backend (emulator): S16LE interleaved frames go into the
 * 1 MiB PCM ring of struct czpv_audio (include/cz/pv.h); the host bridge
 * plays it and advances read_pos.
 *
 * Buffering: at most PV_BUFFER_MS of audio is queued in the ring; write()
 * sleeps while it is full.  Pacing: the guest also never runs more than
 * PV_BUFFER_MS ahead of a real-time clock that may run up to 1% fast to follow
 * the host's audio clock.  A host that drains instantly (headless czrun) thus
 * still sees real-time playback; a host that stops consuming (no audio
 * device, paused emulator) is detected after PV_STALL_MS and audio is then
 * dropped at real-time pace so players never hang.                          */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include <cz/audio_in.h>
#include <string.h>
#include "audio_priv.h"

#define PV_BUFFER_MS 150
#define PV_STALL_MS  400

static struct {
    bool open;
    u32  rate;
    int  ch;
    u32  fbytes;          /* bytes per frame */
    u32  limit;           /* max queued bytes */
    u32  last_read;       /* host read_pos at last check */
    u64  host_frames;     /* frames consumed by the host since open */
    u64  written;         /* frames written since open */
    u64  clock_fus;       /* paced "played" position in frame-microseconds */
    u64  clock_us;        /* time of the last clock update */
    u64  progress_ms;     /* last time the host consumed something */
    bool stalled;
    u32  underruns_base;
    int  volume;
} pv;

static inline volatile struct czpv_audio *A(void) { return CZ_PV_AUDIO; }

static void pv_choose(u32 rate, int ch, u32 *orate, int *och)
{
    *orate = rate;          /* the host converts whatever we send */
    *och = ch;
}

/* update host progress + pacing clock; returns frames we may still queue */
static u64 pv_room(void)
{
    volatile struct czpv_audio *a = A();
    u32 rd = a->read_pos;
    u64 now_us = cz_time_us();
    if (rd != pv.last_read) {
        pv.host_frames += (u32)(rd - pv.last_read) / pv.fbytes;
        pv.last_read = rd;
        pv.progress_ms = now_us / 1000;
        pv.stalled = false;
    } else if (rd == a->write_pos) {
        pv.progress_ms = now_us / 1000;          /* nothing pending: not a stall */
    }
    /* pacing clock: real time, +1% while behind the host, never ahead of it */
    u64 dt = now_us - pv.clock_us;
    pv.clock_us = now_us;
    u64 host_fus = pv.host_frames * 1000000ULL;
    pv.clock_fus += dt * pv.rate;
    if (pv.clock_fus < host_fus)
        pv.clock_fus += CZ_MIN(dt * pv.rate / 100, host_fus - pv.clock_fus);
    if (pv.clock_fus > host_fus)
        pv.clock_fus = host_fus;
    u64 limit_frames = pv.limit / pv.fbytes;
    u64 played = pv.clock_fus / 1000000ULL;             /* <= host_frames */
    u64 queued = pv.written - played;
    return queued >= limit_frames ? 0 : limit_frames - queued;
}

static int pv_open(u32 rate, int ch)
{
    volatile struct czpv_audio *a = A();
    if (a->enabled) {
        a->enabled = 0;
        CZ_DMB();
    }
    pv.rate = rate;
    pv.ch = ch;
    pv.fbytes = (u32)ch * 2;
    pv.limit = rate * PV_BUFFER_MS / 1000 * pv.fbytes;
    if (pv.limit > CZPV_AUDIO_RING_BYTES / 2)
        pv.limit = CZPV_AUDIO_RING_BYTES / 2 / pv.fbytes * pv.fbytes;
    a->format = 0;
    a->ring_offset = CZPV_OFF_AUDIO_RING;
    a->ring_bytes = CZPV_AUDIO_RING_BYTES;
    a->sample_rate = rate;
    a->channels = (u32)ch;
    a->volume = (u32)pv.volume;
    a->write_pos = a->read_pos;           /* host is not consuming: enabled == 0 */
    pv.last_read = a->read_pos;
    pv.host_frames = pv.written = 0;
    pv.clock_fus = 0;
    pv.clock_us = cz_time_us();
    pv.progress_ms = cz_time_ms();
    pv.stalled = false;
    CZ_DMB();
    a->enabled = 1;
    pv.open = true;
    return 0;
}

static void ring_copy(u32 pos, const u8 *src, u32 n)
{
    u8 *ring = (u8 *)(uintptr_t)(CZPV_PHYS_BASE + CZPV_OFF_AUDIO_RING);  /* Normal NC */
    u32 off = pos % CZPV_AUDIO_RING_BYTES;
    u32 first = CZ_MIN(n, CZPV_AUDIO_RING_BYTES - off);
    memcpy(ring + off, src, first);
    if (first < n)
        memcpy(ring, src + first, n - first);
}

static void ring_read(u32 pos, u8 *dst, u32 n)
{
    const u8 *ring = (const u8 *)(uintptr_t)(CZPV_PHYS_BASE + CZPV_OFF_AUDIO_RING);
    u32 off = pos % CZPV_AUDIO_RING_BYTES;
    u32 first = CZ_MIN(n, CZPV_AUDIO_RING_BYTES - off);
    memcpy(dst, ring + off, first);
    if (first < n)
        memcpy(dst + first, ring, n - first);
}

/* Drop the queue: the host owns read_pos, so stop it (enabled = 0), let an
 * in-flight host read finish, keep what it has not consumed, then restart
 * the ring empty (write_pos = read_pos) exactly like open(). */
static size_t pv_flush(i16 *save, size_t cap)
{
    if (!pv.open)
        return 0;
    volatile struct czpv_audio *a = A();
    a->enabled = 0;
    CZ_DMB();
    cz_sleep_ms(2);
    u32 rd = a->read_pos, fill = a->write_pos - rd;
    size_t saved = 0;
    if (save && fill && fill <= CZPV_AUDIO_RING_BYTES) {
        saved = CZ_MIN((size_t)(fill / pv.fbytes), cap);
        ring_read(rd, (u8 *)save, (u32)saved * pv.fbytes);
    }
    pv_open(pv.rate, pv.ch);
    return saved;
}

static int pv_write(const i16 *frames, size_t n)
{
    if (!pv.open)
        return -CZ_EINVAL;
    volatile struct czpv_audio *a = A();
    const u8 *src = (const u8 *)frames;
    size_t left = n;
    while (left) {
        u64 room = pv_room();
        u32 fill = a->write_pos - a->read_pos;
        if (fill > CZPV_AUDIO_RING_BYTES) {          /* host read past us: resync */
            CZ_LOGW(AUDIO_TAG, "pv: read_pos ahead of write_pos, resync");
            a->write_pos = a->read_pos;
            pv.last_read = a->read_pos;
            continue;
        }
        if (room > (pv.limit - CZ_MIN(fill, pv.limit)) / pv.fbytes)
            room = (pv.limit - CZ_MIN(fill, pv.limit)) / pv.fbytes;
        if (room) {
            u32 chunk = (u32)CZ_MIN((u64)left, room);
            u32 w = a->write_pos;
            ring_copy(w, src, chunk * pv.fbytes);
            CZ_DMB();
            a->write_pos = w + chunk * pv.fbytes;
            src += chunk * pv.fbytes;
            left -= chunk;
            pv.written += chunk;
            continue;
        }
        if (cz_time_ms() - pv.progress_ms > PV_STALL_MS && fill) {
            if (!pv.stalled)
                CZ_LOGW(AUDIO_TAG, "pv: host does not consume audio, dropping");
            pv.stalled = true;
        }
        if (pv.stalled) {
            /* drop at real-time pace */
            u32 ms = (u32)((u64)left * 1000 / pv.rate);
            cz_sleep_ms(CZ_MAX(ms, 1u));
            return (int)n;
        }
        /* sleep until roughly a quarter of the buffer is free again */
        cz_sleep_ms(CZ_CLAMP(PV_BUFFER_MS / 4, 5, 40));
    }
    return (int)n;
}

static size_t pv_queued(void)
{
    if (!pv.open)
        return 0;
    volatile struct czpv_audio *a = A();
    u32 fill = a->write_pos - a->read_pos;
    if (fill > CZPV_AUDIO_RING_BYTES)
        return 0;
    size_t q = fill / pv.fbytes;
    /* a host that drains instantly: report the paced amount instead */
    pv_room();
    u64 played = pv.clock_fus / 1000000ULL;
    if (pv.written > played && pv.written - played > q)
        q = (size_t)(pv.written - played);
    return q;
}

static void pv_drain(void)
{
    if (!pv.open)
        return;
    volatile struct czpv_audio *a = A();
    u64 deadline = cz_time_ms() + PV_BUFFER_MS + 500;
    while (cz_time_ms() < deadline) {
        u32 fill = a->write_pos - a->read_pos;
        pv_room();
        u64 played = pv.clock_fus / 1000000ULL;
        if ((fill == 0 || fill > CZPV_AUDIO_RING_BYTES) && played >= pv.written)
            break;
        if (pv.stalled)
            break;
        cz_sleep_ms(10);
    }
}

static void pv_close(void)
{
    if (!pv.open)
        return;
    A()->enabled = 0;
    CZ_DMB();
    pv.open = false;
}

static void pv_set_volume(int p)
{
    pv.volume = CZ_CLAMP(p, 0, 100);
    A()->volume = (u32)pv.volume;
}

static bool pv_headphones(void) { return A()->headphones != 0; }

static void pv_status(cz_audio_status_t *st)
{
    st->power = pv.open ? CZ_AUDIO_PWR_ON : CZ_AUDIO_PWR_OFF;
    st->output = pv_headphones() ? CZ_AUDIO_OUT_HEADPHONES : CZ_AUDIO_OUT_SPEAKER;
    st->underruns = A()->underruns;
    st->buffer_frames = pv.fbytes ? pv.limit / pv.fbytes : 0;
}

static const audio_backend_t pv_backend = {
    .name = "pv-audio",
    .choose = pv_choose,
    .open = pv_open,
    .write = pv_write,
    .queued = pv_queued,
    .flush = pv_flush,
    .drain = pv_drain,
    .close = pv_close,
    .set_volume = pv_set_volume,
    .headphones = pv_headphones,
    .status = pv_status,
};

/* ---- microphone: the host fills a ring at the rate we ask for ---------------------- */
static u32 pv_mic_over;

static bool pv_mic_available(int source)
{
    return source == CZ_MIC_BUILTIN || (source == CZ_MIC_HEADSET && pv_headphones());
}

static int pv_mic_start(int source, u32 rate, int gain_db)
{
    volatile struct czpv_audio *a = A();
    a->mic_source = 0;
    CZ_DMB();
    a->mic_rate = rate;
    a->mic_read = a->mic_write;
    pv_mic_over = 0;
    CZ_DMB();
    a->mic_source = (u32)source;
    return (int)rate;
}

static int pv_mic_read(i16 *out, size_t n, int timeout_ms)
{
    volatile struct czpv_audio *a = A();
    const u8 *ring = (const u8 *)(uintptr_t)(CZPV_PHYS_BASE + CZPV_OFF_MIC_RING);
    u64 end = cz_time_ms() + (u64)CZ_MAX(timeout_ms, 0);
    for (;;) {
        u32 rd = a->mic_read, fill = a->mic_write - rd;
        if (fill > CZPV_MIC_RING_BYTES) {
            pv_mic_over++;
            a->mic_read = a->mic_write;
            fill = 0;
        }
        if (fill >= 2) {
            CZ_DMB();
            u32 off = rd % CZPV_MIC_RING_BYTES;
            u32 k = CZ_MIN(CZ_MIN(fill & ~1u, (u32)n * 2), CZPV_MIC_RING_BYTES - off);
            memcpy(out, ring + off, k);
            CZ_DMB();
            a->mic_read = rd + k;
            return (int)(k / 2);
        }
        if (!a->mic_source)
            return -CZ_EIO;
        if (timeout_ms >= 0 && cz_time_ms() >= end)
            return 0;
        cz_sleep_ms(20);
    }
}

static u32  pv_mic_rate(void) { return A()->mic_rate; }
static void pv_mic_stop(void) { A()->mic_source = 0; }
static u32  pv_mic_overruns(void) { return pv_mic_over; }

static const audio_mic_t pv_mic = {
    .available = pv_mic_available, .start = pv_mic_start, .read = pv_mic_read, .rate = pv_mic_rate,
    .stop = pv_mic_stop, .overruns = pv_mic_overruns,
};

int audio_pv_init(void)
{
    volatile struct czpv_audio *a = A();
    a->enabled = 0;
    a->format = 0;
    a->ring_offset = CZPV_OFF_AUDIO_RING;
    a->ring_bytes = CZPV_AUDIO_RING_BYTES;
    a->sample_rate = 48000;
    a->channels = 2;
    pv.volume = 50;
    cz_pv_set_feature(CZPV_F_AUDIO);
    audio_core_register(&pv_backend);
    a->mic_source = 0;
    if (CZ_PV_HDR->host_features & CZPV_F_MIC) {
        cz_pv_set_feature(CZPV_F_MIC);
        audio_mic_register(&pv_mic);
    }
    return 0;
}
