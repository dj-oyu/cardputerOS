/* CHIMERA for CardputerOS: Japanese written in kana with its accents, spoken by rule: how long every sound is and how high
 * every mora. Not in the original. */
#ifndef CH_JA_H
#define CH_JA_H

#include "ch_own.h"

typedef struct {
    enum { CH_JA_CV, CH_JA_N, CH_JA_TSU } kind; /* TSU: the small one */
    const char *onset[2];                       /* IPA, as ch_text.c's kana table */
    uint8_t n_onset, vowel;                     /* vowel 0..4: a i u e o */
    bool accent;    /* the pitch falls after it */
    bool phrase;    /* the last mora of an accent phrase */
    bool question;  /* the pitch rises at its end */
    bool whispered; /* marked so */
    double pause;   /* s, after it; 0: none */
} ch_ja_mora;

/* Kana (hiragana, katakana) and marks -> moras (ch_text.c):
 *   '     after the mora with the accent; a phrase without one stays high
 *   / or a space   between accent phrases
 *   _     before a mora whose vowel is whispered (many are without the mark)
 *   , .   and the Japanese ones: pauses; ?: the pitch rises
 * As VOICEVOX and AquesTalk write it. In hiragana, u after o lengthens it. The number of moras; 0: there is something else
 * in the text (letters, digits, kanji), or too much of it. */
int ch_ja_read(const char *text, ch_ja_mora *out, int max);

/* The sounds with their times and pitches, around f0 (Hz), rate times as fast. The number of sounds; 0: more than max. */
int ch_ja_said(const ch_ja_mora *m, int n, const ch_ja_rules *r, double f0, double rate, ch_said *out, int max);

#endif
