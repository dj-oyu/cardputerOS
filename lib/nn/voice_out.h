/* Speech on its way to the speaker: up to 8 s wait here, so that the next sentence is computed while this one plays.
 * lib/nn/speak.c; used by cz_speak and `say`. */
#pragma once
#include <cz/types.h>

#define VOICE_MODEL "/sd/system/models/chibi-tts-int4.gguf" /* unless the setting tts.model names another */

typedef struct voice_out voice_out;

int  voice_open(voice_out **out, const char *name); /* 0 or an error of cz_audio_stream_open */
/* Waits while 8 s are queued.  n, or -CZ_ECLOSED after voice_abort or when the output is gone. */
int  voice_write(voice_out *o, const i16 *pcm, int n);
void voice_abort(voice_out *o);                     /* silence; any thread, does not wait */
/* Wait until all of it has been played (or voice_abort), then free it.  stop (may be NULL) is asked a few times a second.
 * Returns how often the speaker had to wait for more. */
int  voice_close(voice_out *o, bool (*stop)(void));
/* A voice by name, else by the setting tts.voice, else 0. */
struct cz_tts;
int  voice_find(const struct cz_tts *t, const char *name);
