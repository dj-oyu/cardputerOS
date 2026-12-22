/* Audio streams: several sounds at once (owner: drivers/audio, core.c).
 *
 * Every stream has its own format (4000..192000 Hz, 1 or 2 channels, S16LE)
 * and volume; the audio core converts and mixes them into the one output
 * (codec, emulator or Bluetooth headphones).
 *
 *     cz_audio_stream_t *s;
 *     if (cz_audio_stream_open(&s, "game", 22050, 1, 0) == 0) {
 *         cz_audio_stream_write(s, pcm, frames);    // blocks while its buffer is full
 *         cz_audio_stream_close(s);                 // plays the rest, then closes
 *     }
 *
 * cz_audio_open() / cz_audio_write() (cz/hal.h) are the same thing with one
 * stream per calling thread; a second app that opens the audio is mixed too.
 *
 * A stream that has nothing to play costs nothing: while a single one is
 * playing its frames go straight to the output.  A client that writes too late
 * is silent for that time and does not hold up the others.  The output stops
 * after 3 s without a write and starts again with the next one.
 *
 * All calls are for threads, not for interrupts. */
#pragma once
#include <cz/types.h>

typedef struct cz_audio_stream cz_audio_stream_t;

enum {
    CZ_AUDIO_STREAM_DUCK = 1,      /* while this one plays, the others go down by 12 dB */
};

/* Up to 8 streams.  Returns 0, -CZ_EINVAL (format), -CZ_EBUSY (too many),
 * -CZ_ENODEV, -CZ_ENOMEM or the output's error.  name: for `audio`. */
int  cz_audio_stream_open(cz_audio_stream_t **out, const char *name, u32 rate, int channels, u32 flags);
/* Queue frames; blocks while the buffer is full.  Returns the frames taken: n,
 * or fewer when the stream is paused or closed meanwhile; -CZ_EAGAIN while it is
 * paused, -CZ_EINVAL when it is closed. */
int  cz_audio_stream_write(cz_audio_stream_t *s, const i16 *frames, size_t n);
/* Frames written and not played yet (in the stream's rate).  A program that must not
 * block writes only while this is small, 100 ms say. */
size_t cz_audio_stream_queued(cz_audio_stream_t *s);
/* Another format from the next write on.  With audio still queued the change is
 * gapless: the output keeps its rate and the new frames are converted.  With
 * nothing queued (after a flush) and no other stream in need of it, the output
 * changes to the new rate. */
int  cz_audio_stream_format(cz_audio_stream_t *s, u32 rate, int channels);
/* Drop what is queued.  Heard at once, or after up to 0.1 s while other streams play. */
int  cz_audio_stream_flush(cz_audio_stream_t *s);
/* Hold and resume; what was queued plays first on resume. */
int  cz_audio_stream_pause(cz_audio_stream_t *s, bool pause);
/* 0..100 (default 100), on the curve of the main volume; changes are ramped. */
void cz_audio_stream_set_volume(cz_audio_stream_t *s, int percent);
/* Play what is queued, then close.  Invalidates s. */
void cz_audio_stream_close(cz_audio_stream_t *s);
/* Close every stream thread t opened, dropping what they have queued (for whoever ends a
 * thread that cannot do it itself).  Returns how many. */
int  cz_audio_stream_close_thread(void *t);

typedef struct {
    char   name[16];
    u32    rate;
    int    channels;
    u32    flags;
    int    volume;                 /* 0..100 */
    bool   playing;                /* has audio queued or wrote a moment ago */
    bool   paused;
    bool   resampling;
    size_t queued;                 /* frames, in the stream's rate */
    u64    frames;                 /* written since it was opened */
    u32    late;                   /* times it had nothing while others were mixed */
} cz_audio_stream_info_t;
/* The open streams, oldest slot first; returns their number (at most max filled in). */
int  cz_audio_stream_list(cz_audio_stream_info_t *v, int max);
