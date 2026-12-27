/* Phonemes with pitch -> speech.  The model is chibi-tts (https://github.com/simulacra-inc/chibi-tts, Apache-2.0; the
 * file chibi-tts-int4.gguf of its release), run by lib/nn; its input is what cz_yomi_read gives.  docs/modules/nn.md.
 *
 * Portable like cz/nn.h.  The kernel also keeps one model for everybody (the last part of this file).
 *
 *     cz_tts_speech *s;
 *     if (cz_tts_begin(t, &job, sentence->symbols, sentence->pitch, sentence->n_symbols, &s) == 0) {   // the network
 *         for (int b = 0; b < cz_tts_blocks(s); b += 4)                                                // the sound
 *             write(pcm, cz_tts_render(s, &job.env, b, 4, pcm));
 *         cz_tts_end(s);
 *     }
 */
#pragma once
#include <cz/nn.h>

#define CZ_TTS_RATE       24000                           /* mono, 16 bits */
#define CZ_TTS_HOP        256                             /* samples of a frame */
#define CZ_TTS_BLOCK      (16 * CZ_TTS_HOP)               /* samples cz_tts_render makes at a time (0.17 s) */
#define CZ_TTS_MAX_TOKENS 512                             /* symbols of a sentence */
#define CZ_TTS_MAX_FRAMES 3000                            /* 32 s */

#define CZ_TTS_ENOMEM    (-12)                            /* = -CZ_ENOMEM */
#define CZ_TTS_EINVAL    (-22)                            /* = -CZ_EINVAL: not symbols from <bos> to <eos> with a pitch each */
#define CZ_TTS_E2BIG     (-7)                             /* the sentence is too long: cut the text */
#define CZ_TTS_ECANCELED (-125)                           /* = -CZ_ECANCELED */

typedef struct cz_tts cz_tts;
typedef struct cz_tts_speech cz_tts_speech;

/* The model's file, which is copied: the caller may free it right away.  Nothing in it is trusted.
 * NULL: not such a file, or no memory.  Never written to after this: any number of threads may speak with it. */
cz_tts *cz_tts_open(const void *gguf, size_t size);
void cz_tts_close(cz_tts *t);
size_t cz_tts_bytes(const cz_tts *t);                     /* the memory it holds */
int cz_tts_voices(const cz_tts *t);
const char *cz_tts_voice(const cz_tts *t, int i);         /* its name; NULL: no such voice */

/* How to speak: all zero is fine. */
typedef struct cz_tts_job {
    cz_nn_env env;
    int voice;
    float speed;                     /* 0.25 .. 4; 0: 1 */
    float pitch;                     /* added to the logarithm of the frequency: 0.058 is about a semitone */
    uint32_t seed;                   /* of the noise */
    bool fine;                       /* 16-bit inputs to every layer (about twice the time) */
} cz_tts_job;

/* The network: how long each symbol lasts, its melody and its timbre.  symbols: CZ_YOMI_* (cz/yomi.h), pitch: 0 .. 3.
 * 0, or CZ_TTS_E*.  Memory while it runs: about 5 KB a frame (94 frames a second) + 0.2 MB a core. */
int cz_tts_begin(const cz_tts *t, const cz_tts_job *job, const uint8_t *symbols, const uint8_t *pitch, int n, cz_tts_speech **out);
void cz_tts_end(cz_tts_speech *s);

int cz_tts_samples(const cz_tts_speech *s);
int cz_tts_blocks(const cz_tts_speech *s);
/* Blocks at .. at + n - 1 -> pcm (n * CZ_TTS_BLOCK samples; the last block of a sentence may be shorter).  The samples
 * written, or CZ_TTS_E*.  Any block may be made at any time: the same samples come out. */
int cz_tts_render(const cz_tts_speech *s, const cz_nn_env *env, int at, int n, int16_t *pcm);

/* For tests and measuring. */
typedef struct cz_tts_info {
    int symbols, frames;
    uint32_t us[4];                  /* time: symbols, melody, timbre, all of cz_tts_begin (0 without env.now_us) */
    uint32_t check;                  /* a sum over the network's results: the same on every machine */
    const uint16_t *lasts;           /* [symbols]: frames of each */
    const float *lf0;                /* [frames]: the logarithm of the frequency in Hz */
} cz_tts_info;
void cz_tts_describe(const cz_tts_speech *s, cz_tts_info *info);

/* ---- in the kernel only (lib/nn/tts_sys.c) -------------------------------- */

/* The model of the card, read when the first user asks for it: the setting tts.model, else
 * /sd/system/models/chibi-tts-int4.gguf.  0, or -CZ_ENOENT, -CZ_EINVAL (not a model), -CZ_ENOMEM.  Thread context. */
int cz_tts_acquire(const cz_tts **t);
/* The last user frees the model's memory (3 MB). */
void cz_tts_release(void);
