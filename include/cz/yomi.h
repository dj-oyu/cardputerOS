/* Japanese text -> how it is read: kana, where the pitch falls, and the phonemes with a pitch each that chibi-tts
 * takes.  The model is chibi-yomi (https://github.com/simulacra-inc/chibi-yomi, Apache-2.0; the file
 * chibi-yomi-int4.gguf of its release), run by lib/nn.  docs/modules/nn.md.
 *
 * Portable like cz/nn.h: the kernel, ELF apps and the host tests compile the same lib/nn/yomi.c.  The kernel also keeps
 * one model for everybody (the last part of this file).
 *
 *     const cz_yomi *y;
 *     if (cz_yomi_acquire(&y) == 0) {
 *         cz_yomi_job job = {0};
 *         cz_yomi_kernel_env(&job.env);                 // cores 1-3 help, the caller yields
 *         cz_yomi_sentence *s = malloc(sizeof(*s));
 *         for (const char *p = text; cz_yomi_read(y, &job, &p, s) > 0;)
 *             speak(s->symbols, s->pitch, s->n_symbols);  // a sentence at a time: the first can sound while the next is read
 *         cz_yomi_release();
 *     }
 */
#pragma once
#include <cz/nn.h>

#define CZ_YOMI_MAX_CHARS   160                           /* of a piece of text read at once (the model's limit) */
#define CZ_YOMI_MAX_MORAE   512
#define CZ_YOMI_MAX_SYMBOLS (CZ_YOMI_MAX_MORAE * 3 + 4)
#define CZ_YOMI_KANA        (CZ_YOMI_MAX_MORAE * 12)      /* bytes */

#define CZ_YOMI_ENOMEM    (-12)                           /* = -CZ_ENOMEM: no memory, or no room in the result */
#define CZ_YOMI_ECANCELED (-125)                          /* = -CZ_ECANCELED */

/* The symbols of layer 1 of the layout ja-l1-1, numbered as chibi-tts numbers them in its own source.  A voice model
 * names its symbols in its file (chibi-tts.input.symbols): match by cz_yomi_symbol_name, not by number. */
enum {
    CZ_YOMI_PAD, CZ_YOMI_BOS, CZ_YOMI_EOS, CZ_YOMI_SP /* between accent phrases */, CZ_YOMI_UNK, CZ_YOMI_PAUSE /* "_" */,
    CZ_YOMI_ASK /* "?" */, CZ_YOMI_EXCLAIM /* "!" */, CZ_YOMI_A, CZ_YOMI_I, CZ_YOMI_U, CZ_YOMI_E, CZ_YOMI_O,
    CZ_YOMI_N = 35, CZ_YOMI_CL = 36, CZ_YOMI_SYMBOLS = 53
};
const char *cz_yomi_symbol_name(int symbol);

typedef struct cz_yomi cz_yomi;

/* The model's file and, if there is one, words.tsv (English words and their kana; NULL: none), NUL-terminated.  Both are
 * copied: the caller may free them right away.  The file comes from a card: nothing in it is trusted.
 * NULL: not such a file, or no memory.  A model is never written to after this: any number of threads may read with it. */
cz_yomi *cz_yomi_open(const void *gguf, size_t size, const char *words);
void cz_yomi_close(cz_yomi *y);
size_t cz_yomi_bytes(const cz_yomi *y);                   /* the memory it holds */

/* What one piece of text (a sentence) reads as. */
typedef struct cz_yomi_sentence {
    int chars;                       /* characters the model read */
    int unknown;                     /* of them, and of the pieces without a reading before them: not known to the model */
    int morae;
    char end;                        /* how the piece ended: '.' a full stop, a line or the text, '?', '!', ',' cut by length */
    int n_symbols;                   /* layer 1: <bos> ... <eos> */
    uint8_t symbols[CZ_YOMI_MAX_SYMBOLS];
    uint8_t pitch[CZ_YOMI_MAX_SYMBOLS]; /* 0: not a phoneme, 1: low, 2: high, 3: high and the pitch falls after it */
    /* Katakana with marks, as CHIMERA takes them: ' after the mora the pitch falls after (the first of a phrase only),
     * / between accent phrases, 、 where there is a pause, ー for a long vowel, _ before a whispered ス. */
    char kana[CZ_YOMI_KANA];
    uint32_t us[4];                  /* time: characters, slots, accents, all of it (0 without env.now_us) */
    uint32_t check;                  /* a sum over the network's results: the same on every machine */
} cz_yomi_sentence;

/* How to run: all zero is fine (one core, memory from malloc for each sentence). */
typedef struct cz_yomi_job {
    cz_nn_env env;
    void *work;                      /* work memory that is reused, or NULL; a piece that needs more uses malloc */
    size_t work_size;
    int max_chars;                   /* cut pieces longer than this; 0: CZ_YOMI_MAX_CHARS */
    bool fine;                       /* 16-bit inputs to every layer: as the float reference reads, 1.4-1.9 times the time */
} cz_yomi_job;

/* Work memory for pieces of up to `chars` characters on `cores` cores: about 37 KB a character + 0.2 MB a core. */
size_t cz_yomi_work_size(int chars, int cores);

/* Reads the next piece of *text that has a reading (up to a 。 ? ! outside brackets, a line break, or max_chars) and
 * moves *text behind it.  1: out is filled; 0: the text is over (only out->unknown counts); CZ_YOMI_E*.
 * Time on one core of the device: about 9 ms a character up to 25 characters, 0.8 s for 60, 2.5 s for 134 (the square
 * of the length takes over). */
int cz_yomi_read(const cz_yomi *y, const cz_yomi_job *job, const char **text, cz_yomi_sentence *out);

/* All of text as kana with marks, each piece closed by 。 ？ or 、 (cut).  Returns the number of unknown characters, or
 * CZ_YOMI_E*.  one: memory for a sentence (they are large), or NULL for malloc. */
int cz_yomi_kana(const cz_yomi *y, const cz_yomi_job *job, const char *text, char *out, size_t size, cz_yomi_sentence *one);

/* ---- in the kernel only (lib/nn/yomi_sys.c) ------------------------------- */

/* The model of the card, read when the first user asks for it: the setting yomi.model, else
 * /sd/system/models/chibi-yomi-int4.gguf, else CHIMERA's copy in /sd/apps/data/chimera; words.tsv from the same folder.
 * 0, or -CZ_ENOENT, -CZ_EINVAL (not a model), -CZ_ENOMEM.  Thread context. */
int cz_yomi_acquire(const cz_yomi **y);
/* The last user frees the model's memory (7.9 MB). */
void cz_yomi_release(void);
/* cz_parallel_for, cz_yield and the clock. */
void cz_yomi_kernel_env(cz_nn_env *env);
