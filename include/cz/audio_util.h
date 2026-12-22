/* Audio helpers (owner: drivers/audio).
 *
 * Portable DSP code: drivers/audio/util.c builds for the kernel AND for the
 * host (tests/host/audio).  All functions are thread context, reentrant, and
 * work on S16 interleaved samples ("frames" = one sample per channel).
 *
 * Quick use (e.g. a player feeding 22050 Hz mono into a 48000 Hz stereo sink):
 *     cz_resampler_t *rs = cz_resampler_create(22050, 48000, 1, CZ_RESAMPLE_SINC);
 *     size_t used = n;   // in: frames available, out: frames consumed
 *     size_t got = cz_resampler_process(rs, in, &used, tmp, tmp_cap);
 *     cz_audio_mono_to_stereo(tmp, out, got);
 * You normally do NOT need this for playback: cz_audio_open() accepts any rate
 * (8000..96000) and 1 or 2 channels and the driver converts when the hardware
 * cannot run the stream natively (see include/cz/audio_drv.h).
 */
#pragma once
#include <cz/types.h>

/* ======================= sample rate conversion ========================== */
enum {
    CZ_RESAMPLE_LINEAR = 0,   /* 2-point, cheapest, audible aliasing        */
    CZ_RESAMPLE_CUBIC  = 1,   /* 4-point Catmull-Rom; fine for speech/UI     */
    CZ_RESAMPLE_SINC   = 2,   /* 64-tap Kaiser windowed sinc, > 90 dB; music  */
};
typedef struct cz_resampler cz_resampler_t;

/* in_rate/out_rate 1000..192000, channels 1..2.  Returns NULL on bad args/OOM. */
cz_resampler_t *cz_resampler_create(u32 in_rate, u32 out_rate, int channels, int quality);
void   cz_resampler_destroy(cz_resampler_t *r);
void   cz_resampler_reset(cz_resampler_t *r);          /* forget history (seek) */
/* Convert.  *in_frames: frames available in `in` on entry, frames consumed on
 * return.  Produces at most out_cap frames; returns frames produced.  Call
 * again with the remaining input when the output buffer filled up.  Always
 * makes progress if in_frames > 0 and out_cap > 0. Streaming: the result does
 * not depend on how the input is split into calls. */
size_t cz_resampler_process(cz_resampler_t *r, const i16 *in, size_t *in_frames,
                            i16 *out, size_t out_cap);
/* End of stream: emit the frames still held in the filter history. */
size_t cz_resampler_flush(cz_resampler_t *r, i16 *out, size_t out_cap);
/* Upper bound of frames produced for in_frames more input frames. */
size_t cz_resampler_max_out(const cz_resampler_t *r, size_t in_frames);
u32    cz_resampler_in_rate(const cz_resampler_t *r);
u32    cz_resampler_out_rate(const cz_resampler_t *r);

/* ======================= channels ========================================= */
/* out may equal in (in-place expansion works back to front). */
void cz_audio_mono_to_stereo(const i16 *in, i16 *out, size_t frames);
/* (L+R)/2.  out may equal in. */
void cz_audio_stereo_to_mono(const i16 *in, i16 *out, size_t frames);
/* In place: L = R = (L+R)/2 (single speaker fed from the left channel). */
void cz_audio_downmix_stereo(i16 *buf, size_t frames);

/* ======================= volume / mixing ================================== */
/* Perceptual volume curve shared with the codec: 0 = mute, 1..100 maps to
 * -49.5 dB .. 0 dB in 0.5 dB steps.  Returns gain in Q16 (65536 = unity). */
u32  cz_audio_volume_gain_q16(int percent);
int  cz_audio_volume_db_x2(int percent);              /* dB*2 (-99..0), -1000 = mute */
void cz_audio_scale(i16 *buf, size_t samples, u32 gain_q16);          /* saturating */
void cz_audio_apply_volume(i16 *buf, size_t samples, int percent);
/* dst = sat(dst + src * gain).  gain_q16 65536 = unity. */
void cz_audio_mix(i16 *dst, const i16 *src, size_t samples, u32 gain_q16);
/* Gain that moves from *gain towards target by at most up / down per frame
 * (Q16 values): no clicks when a volume changes.  buf: stereo frames. */
void cz_audio_scale_ramp(i16 *buf, size_t frames, u32 *gain, u32 target, u32 up, u32 down);
/* The mixer's sum: acc += src * gain (ramped like above, stereo frames), saturated at the
 * end once for all of them by cz_audio_sat_block(). */
void cz_audio_mix_ramp(i32 *acc, const i16 *src, size_t frames, u32 *gain, u32 target, u32 up, u32 down);
void cz_audio_sat_block(i16 *dst, const i32 *acc, size_t samples);
static inline i16 cz_audio_sat16(i32 v) { return (i16)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

/* ======================= tone generator =================================== */
/* Sine oscillator with linear fade in/out (no clicks).  len_frames 0 = endless. */
typedef struct {
    u32 phase, step;       /* 32-bit phase accumulator                        */
    u32 rate;
    i32 amp;               /* peak amplitude 0..32767                         */
    u32 pos, len, fade;    /* frames done / total / fade length               */
} cz_tone_t;
void   cz_tone_init(cz_tone_t *t, u32 freq, u32 rate, u32 len_frames, int amp, u32 fade_frames);
/* Write (mix=false) or add (mix=true) up to `frames` frames of `channels`.
 * Returns frames rendered; less than `frames` once the tone has ended. */
size_t cz_tone_render(cz_tone_t *t, i16 *out, size_t frames, int channels, bool mix);
static inline bool cz_tone_done(const cz_tone_t *t) { return t->len && t->pos >= t->len; }
/* sin(2*pi*phase/2^32) in Q15, table + linear interpolation (~ -100 dB error). */
i32 cz_audio_sin_q15(u32 phase);

/* ======================= UI feedback ===================================== */
/* Short beep for UI feedback (kernel only, implemented in drivers/audio/core.c).
 * Non-blocking.  If no stream is open it opens a short one; if a stream is
 * playing the beep is mixed into it.  freq 50..12000 Hz, ms 1..2000.
 * Returns 0 or -CZ_ENODEV (no audio backend) / -CZ_EINVAL.                  */
int  cz_audio_beep(u32 freq, u32 ms);
