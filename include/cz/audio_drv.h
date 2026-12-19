/* Audio driver status / extensions (owner: drivers/audio).
 *
 * Playback itself goes through the HAL (include/cz/hal.h):
 *     cz_audio_open(rate, channels)   any rate 8000..96000, 1 or 2 channels (S16LE)
 *     cz_audio_write(frames, n)       blocks while the buffer is full (~150 ms)
 *     cz_audio_queued()               frames buffered but not yet audible
 *     cz_audio_close()                drains, then powers down after a 2 s grace
 * Calling cz_audio_open() again while open is allowed (format change between
 * tracks): pending audio is drained first, no power cycle in between.
 *
 * Backends (selected at boot by platform):
 *   "es8389"   real hardware: BCM PCM/I2S master + DMA, ES8389 codec, speaker amp,
 *              headphone detect.  Native rates 8k/16k/44.1k/48k/96k; anything else
 *              and mono are converted by the driver core.
 *   "pv-audio" emulator: S16LE ring in the PV window (cz/pv.h struct czpv_audio).
 *   "null"     plain QEMU without bridge: discards audio at real-time pace.
 */
#pragma once
#include <cz/types.h>
#include <cz/hal.h>

enum { CZ_AUDIO_PWR_OFF = 0, CZ_AUDIO_PWR_STANDBY = 1, CZ_AUDIO_PWR_ON = 2 };
enum { CZ_AUDIO_OUT_NONE = 0, CZ_AUDIO_OUT_SPEAKER = 1, CZ_AUDIO_OUT_HEADPHONES = 2 };

typedef struct {
    const char *backend;     /* "es8389", "pv-audio", "null" or NULL           */
    bool  open;              /* a user stream is open                          */
    bool  beeping;           /* a beep is playing / pending                    */
    u32   rate;              /* stream format as opened                        */
    int   channels;
    u32   out_rate;          /* what the backend actually runs                 */
    int   out_channels;
    bool  resampling;        /* rate conversion active                         */
    int   volume;            /* 0..100                                         */
    int   output;            /* CZ_AUDIO_OUT_*                                 */
    int   power;             /* CZ_AUDIO_PWR_* (codec/clock state)             */
    u32   underruns;         /* backend buffer underruns since boot            */
    u64   frames_written;    /* frames accepted by the backend since boot      */
    u32   buffer_frames;     /* backend buffering in out_rate frames           */
    size_t queued;           /* frames currently queued                        */
    bool  paused;            /* cz_audio_pause(true) in effect                 */
} cz_audio_status_t;
int  cz_audio_status(cz_audio_status_t *st);
bool cz_audio_is_open(void);

/* Mono/stereo play helper used by the shell `audio tone` command and tests:
 * blocking sine tone through the HAL (opens/closes a stream when idle, else
 * mixes like cz_audio_beep).  amp_percent 1..100 of full scale. */
int  cz_audio_tone(u32 freq, u32 ms, int amp_percent);

/* Grace period before the codec/amp/clock are powered down after close
 * (default 2000 ms, avoids pops between tracks). */
void cz_audio_set_powerdown_delay_ms(u32 ms);

/* Route the audio output (all streams and beeps, after format conversion)
 * to an external sink such as Bluetooth A2DP instead of the local codec;
 * NULL restores the local output.  The audio core stays the HAL backend, so
 * apps keep their open stream; it is drained on the old output and reopened
 * on the new one with the user's format (the sink sees the stream's own rate
 * and channel count; open() may fail with <0 to refuse).  The sink's write()
 * should block for pacing like a device would; queued() is used for drain.
 * Thread context.  Returns 0, -CZ_EINVAL or -CZ_ENODEV. */
int  cz_audio_set_sink(const cz_audio_ops_t *ops);

/* The audio core's own cz_audio_ops_t (what the HAL has registered unless
 * something replaced it with cz_audio_register_backend()). */
const cz_audio_ops_t *cz_audio_get_backend(void);
