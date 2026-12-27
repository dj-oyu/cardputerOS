/* CHIMERA for CardputerOS: phonemes (IPA) and the planner, from segments to a gestural score.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt).
 *
 * What is ported: English and Japanese kana, spoken and sung, and the beat sounds. Upstream's Mandarin, Korean,
 * Russian, Turkish, Spanish and Finnish front ends, and the marks only they use, are not. */
#ifndef CH_PHON_H
#define CH_PHON_H

#include "ch_score.h"

enum {
    CH_NO_MANNER,
    CH_STOP,
    CH_NASAL,
    CH_FRICATIVE,
    CH_AFFRICATE,
    CH_APPROXIMANT,
    CH_LATERAL_C,
    CH_TAP,
    CH_TRILL,
    CH_GLOTTAL
};

typedef struct {
    const char *ipa;
    uint8_t manner, voiced, place;
    uint32_t dominant; /* the articulators it controls strongly */
    double dur;        /* s */
    const char *release; /* an affricate's fricative */
    uint8_t glottal;
    ch_patch targets;
} ch_phoneme;

/* the generated tables (ch_tables.c) */
typedef struct {
    const char *ipa;
    float v[CH_N_BODY][11];
    uint16_t formant[CH_N_BODY][2]; /* Hz */
} ch_vowel_row;
typedef struct {
    const char *ipa;
    int key;
    float v[CH_N_BODY];
} ch_cal_row;
extern const ch_vowel_row ch_vowel_table[];
extern const int ch_n_vowels;
extern const ch_cal_row ch_cal_table[];
extern const int ch_n_cal;
extern const char *const ch_words[];
extern const int ch_n_words;

static inline bool ch_is(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
/* the static string of a phoneme written as n bytes at s, or NULL */
const char *ch_intern(const char *s, int n);
bool ch_phoneme_get(const char *ipa, int body, ch_phoneme *out);
bool ch_vowel_artic(const char *ipa, int body, ch_patch *out);
/* a voice's own Japanese vowels a i ɯ e o, in place of the tables' (NULL: none); each sets ch_own_keys */
enum { CH_N_OWN = 5, CH_OWN_KEYS = 8 };
extern const uint8_t ch_own_keys[CH_OWN_KEYS];
extern const ch_patch *ch_own_vowels;
/* and its own targets for consonants, over the tables' */
typedef struct {
    char ipa[8];
    ch_patch p;
} ch_own_cons;
extern const ch_own_cons *ch_own_consonants;
extern int ch_n_own_consonants;
/* how far the folds part (cm2, an adult man's) and the velum comes down */
typedef struct {
    double velum, voiced_fricative, voiceless, aspiration, h, affricate, exhale;
    double inset; /* s: they begin to part this much later and close this much earlier in h and voiceless fricatives */
    double into, out_of; /* the part of the gap between two vowels over which the next one comes in, the last one lets go */
} ch_openings;
extern const ch_openings ch_openings_default;
extern ch_openings ch_open;
bool ch_is_vowel(const char *ipa);
/* a diphthong's parts (NULL-terminated), or NULL */
const char *const *ch_expand(const char *ipa);
const char *ch_offglide(const char *ipa);    /* what a held note glides off to, or NULL */
const char *ch_held_vowel(const char *ipa);  /* what it holds */

/* one sound to make; the strings are static (ch_intern) */
typedef struct {
    const char *ipa;
    double dur;   /* s; 0 = by the duration rules */
    double f0;    /* Hz; 0 = by the intonation */
    double vot;   /* voice onset time (s); < 0 = the default */
    double glide; /* reached over this long off the vowel before; < 0 = none */
    int8_t stress;    /* 0..2 */
    int8_t aspirated; /* -1 = by context */
    bool word_end, component_start, palatalized;
} ch_seg;

static inline ch_seg ch_seg_new(const char *ipa)
{
    return (ch_seg){.ipa = ipa, .vot = -1.0, .glide = -1.0, .aspirated = -1};
}

typedef struct {
    ch_seg *s;
    int n, cap;
    bool failed;
} ch_segs;
ch_seg *ch_segs_add(ch_segs *l, ch_seg s);
void ch_segs_free(ch_segs *l);

/* when each sound is made, for the display */
typedef struct {
    const char *ipa;
    float t0, t1;
    bool vowel;
} ch_time;
typedef struct {
    ch_gestures g;
    ch_time *t;
    int n, cap;
    double end;
} ch_plan;
void ch_plan_free(ch_plan *p);

enum { CH_STATEMENT, CH_QUESTION, CH_FLAT };
typedef struct {
    int body;
    double t0, rate, f0, accent;
    int intonation;
    bool open_end; /* a note held until its key is released */
    bool sung;
    bool english; /* English speech's own timing and aspiration */
} ch_plan_opts;
static inline ch_plan_opts ch_plan_defaults(int body, double t0, int intonation)
{
    return (ch_plan_opts){.body = body, .t0 = t0, .rate = 1.0, .f0 = 110.0, .accent = 0.14, .intonation = intonation};
}

/* durations by the Klatt rules, into d */
void ch_durations(const ch_seg *s, int n, int body, bool english, double *d);
/* durations by rule, then the gestures; returns the end of the last segment */
double ch_plan_utterance(ch_plan *p, const ch_seg *s, int n, const ch_plan_opts *o);
/* the durations already set; last: start and end of the last segment (may be NULL) */
double ch_plan_timed(ch_plan *p, const ch_seg *s, int n, const ch_plan_opts *o, double last[2]);
/* the oral gestures of a constriction held from a to b with these targets */
void ch_oral(ch_gestures *out, const ch_phoneme *d, const ch_patch *targets, double a, double b, double speed,
             const char *label);
bool ch_english_onset(const ch_seg *s, int n); /* a cluster that can start an English syllable */
#define CH_EXHALE "exhale" /* the label of the folds parting at the end of a breath */

#endif
