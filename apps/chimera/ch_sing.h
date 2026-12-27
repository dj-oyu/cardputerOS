/* CHIMERA for CardputerOS: singing (whole songs and live notes), and reading text.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#ifndef CH_SING_H
#define CH_SING_H

#include "ch_phon.h"
#include "ch_voice.h"

#define CH_CLUSTER 6
typedef struct {
    char text[24]; /* its part of the word as written; "~" holds the vowel before */
    ch_seg onset[CH_CLUSTER], nucleus, coda[CH_CLUSTER];
    uint8_t n_onset, n_coda;
    bool melisma; /* goes on with the vowel before, at a new pitch */
    bool word_end, phrase_end;
    double nasal_lead; /* the share of the vowel that is nasal before a nasal coda */
    double closing;    /* the vowel moves into its ending over this long (s); 0 = no */
} ch_syl;

typedef struct {
    ch_syl *s;
    int n, cap;
    bool failed;
} ch_syls;
ch_syl *ch_syls_add(ch_syls *l); /* a cleared one */
void ch_syls_free(ch_syls *l);

/* ---- text (ch_text.c) */
/* A whole CMUdict ("word<tab>phones" lines), kept by the caller; NULL: only the built-in words, then rules. */
void ch_text_dict(const char *text);
/* one lower-case English word; reduce: the weak form of a function word, as in speech */
void ch_word(const char *w, int n, bool reduce, ch_segs *out);
/* text -> syllables: English words and kana; "-" or "~" alone holds the vowel; punctuation ends a phrase */
void ch_lyrics(const char *text, ch_syls *out);
/* text -> spoken phrases (English and kana), planned from t = 0 */
void ch_speak(const char *text, int body, double f0, double rate, ch_plan *out);

/* Hepburn or Kunrei romaji -> hiragana, for a keyboard without kana; other characters stay */
void ch_romaji(const char *in, char *out, int size);

/* ---- a melody */
typedef struct {
    double midi, beats;
} ch_note;
/* the notes sing the syllables one by one, from the first; t0: the first beat (s) */
void ch_plan_song(ch_plan *out, const ch_note *notes, const ch_syl *syl, int n, int body, double bpm, double t0,
                  double vibrato);

/* ---- live notes: each sings the next syllable */
typedef struct {
    const ch_syl *syl;
    int n, cursor, sung; /* the next syllable; the one sounding, -1 = none */
    int body;
    double vibrato; /* cents */
    uint8_t keys[16];
    int n_keys;
    bool sounding;
    int midi, tag;
    ch_syl now;
    int next_tag, tails[8], n_tails;
    bool exhales;
} ch_singer;
void ch_singer_init(ch_singer *s, int body);
void ch_singer_lyrics(ch_singer *s, const ch_syl *syl, int n); /* kept by the caller; n = 0 sings "ah" */
void ch_singer_on(ch_singer *s, ch_voice *v, int midi, int velocity);
void ch_singer_off(ch_singer *s, ch_voice *v, int midi);
void ch_singer_stop(ch_singer *s, ch_voice *v);

#endif
