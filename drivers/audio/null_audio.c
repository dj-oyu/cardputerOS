/* "null" audio backend: plain QEMU without the emulator bridge (or a bridge
 * without audio).  Accepts any format and discards the audio at real-time
 * pace with NULL_BUFFER_MS of virtual buffering, so players behave exactly
 * as on hardware (position, blocking) without producing sound. */
#include <cz/kernel.h>
#include <cz/hal.h>
#include "audio_priv.h"

#define NULL_BUFFER_MS 150

static struct {
    bool open;
    u32  rate;
    u64  written;        /* frames since open */
    u64  start_us;
} nb;

static void null_choose(u32 rate, int ch, u32 *orate, int *och) { *orate = rate; *och = ch; }

static u64 null_played(void)
{
    return (cz_time_us() - nb.start_us) * nb.rate / 1000000ULL;
}

static int null_open(u32 rate, int ch)
{
    nb.open = true;
    nb.rate = rate;
    nb.written = 0;
    nb.start_us = cz_time_us();
    return 0;
}

static int null_write(const i16 *frames, size_t n)
{
    if (!nb.open)
        return -CZ_EINVAL;
    u64 limit = (u64)nb.rate * NULL_BUFFER_MS / 1000;
    u64 played = null_played();
    if (played > nb.written) {            /* underrun: restart the clock */
        nb.start_us = cz_time_us();
        nb.written = 0;
        played = 0;
    }
    nb.written += n;
    if (nb.written - played > limit) {
        u64 excess = nb.written - played - limit;
        cz_sleep_ms((u32)(excess * 1000 / nb.rate) + 1);
    }
    return (int)n;
}

static size_t null_queued(void)
{
    if (!nb.open)
        return 0;
    u64 played = null_played();
    return nb.written > played ? (size_t)(nb.written - played) : 0;
}

static void null_drain(void)
{
    size_t q = null_queued();
    if (q)
        cz_sleep_ms((u32)((u64)q * 1000 / nb.rate) + 1);
}

static size_t null_flush(i16 *save, size_t cap)
{
    nb.written = 0;                       /* nothing queued any more */
    nb.start_us = cz_time_us();
    return 0;
}

static void null_close(void) { nb.open = false; }

static void null_status(cz_audio_status_t *st)
{
    st->power = nb.open ? CZ_AUDIO_PWR_ON : CZ_AUDIO_PWR_OFF;
    st->output = CZ_AUDIO_OUT_NONE;
    st->buffer_frames = nb.rate * NULL_BUFFER_MS / 1000;
}

static const audio_backend_t null_backend = {
    .name = "null",
    .choose = null_choose,
    .open = null_open,
    .write = null_write,
    .queued = null_queued,
    .flush = null_flush,
    .drain = null_drain,
    .close = null_close,
    .status = null_status,
};

int audio_null_init(void)
{
    audio_core_register(&null_backend);
    return 0;
}
