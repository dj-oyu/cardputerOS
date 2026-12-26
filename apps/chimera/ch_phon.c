/* CHIMERA for CardputerOS: phonemes and the planner (see ch_phon.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). Upstream's sources
 * (crates/chimera/src/phonetics) give the measurements behind the numbers here. */
#include "ch_phon.h"

#include <stdlib.h>

/* ================================================================ inventory */

enum {
    PL_BILABIAL, PL_LABIODENTAL, PL_DENTAL, PL_ALVEOLAR, PL_POSTALVEOLAR, PL_RETROFLEX, PL_PALATAL, PL_VELAR,
    PL_UVULAR, /* front to back up to here */
    PL_PHARYNGEAL, PL_GLOTTAL, PL_ALVEOLO_PALATAL, PL_LABIAL_VELAR, PL_LABIAL_PALATAL
};
enum { CH_GLOTTAL_OPEN = 1, CH_GLOTTAL_STOP, CH_GLOTTAL_BREATHY };

#define K(k) (1u << CH_##k)
#define LIPS K(LIP_AP)
#define TIP (K(TTX) | K(TTY))
#define TIP_CURL (TIP | K(CURL))
#define BODY (K(TBX) | K(TBY))

typedef struct {
    const char *ipa;
    uint8_t manner, voiced, place;
    uint32_t dominant;
    float dur;
    const char *release;
    uint8_t glottal, n;
    struct {
        uint8_t k;
        float x;
    } t[8];
} cons_row;

/* clang-format off */
static const cons_row CONS[] = {
    {"p", CH_STOP, 0, PL_BILABIAL, LIPS, 0.085, NULL, 0, 1, {{CH_LIP_AP, -0.25}}},
    {"b", CH_STOP, 1, PL_BILABIAL, LIPS, 0.07, NULL, 0, 1, {{CH_LIP_AP, -0.25}}},
    {"t", CH_STOP, 0, PL_ALVEOLAR, TIP, 0.075, NULL, 0, 2, {{CH_TTX, 6.25}, {CH_TTY, 9.68}}},
    {"t̪", CH_STOP, 0, PL_DENTAL, TIP, 0.075, NULL, 0, 2, {{CH_TTX, 6.85}, {CH_TTY, 9.0}}},
    {"d", CH_STOP, 1, PL_ALVEOLAR, TIP, 0.06, NULL, 0, 2, {{CH_TTX, 6.25}, {CH_TTY, 9.68}}},
    {"ʈ", CH_STOP, 0, PL_RETROFLEX, TIP_CURL, 0.075, NULL, 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 10.05}, {CH_CURL, 0.95}}},
    {"ɖ", CH_STOP, 1, PL_RETROFLEX, TIP_CURL, 0.065, NULL, 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 10.05}, {CH_CURL, 0.95}}},
    {"c", CH_STOP, 0, PL_PALATAL, BODY, 0.08, NULL, 0, 2, {{CH_TBX, 3.75}, {CH_TBY, 8.45}}},
    {"ɟ", CH_STOP, 1, PL_PALATAL, BODY, 0.07, NULL, 0, 2, {{CH_TBX, 3.75}, {CH_TBY, 8.45}}},
    {"k", CH_STOP, 0, PL_VELAR, K(TBY), 0.08, NULL, 0, 3, {{CH_TBX, 2.3}, {CH_TBY, 8.35}, {CH_JAW, 0.7}}},
    {"g", CH_STOP, 1, PL_VELAR, K(TBY), 0.07, NULL, 0, 3, {{CH_TBX, 2.3}, {CH_TBY, 8.35}, {CH_JAW, 0.7}}},
    {"q", CH_STOP, 0, PL_UVULAR, BODY, 0.085, NULL, 0, 2, {{CH_TBX, 1.55}, {CH_TBY, 7.6}}},
    {"ɢ", CH_STOP, 1, PL_UVULAR, BODY, 0.075, NULL, 0, 2, {{CH_TBX, 1.55}, {CH_TBY, 7.6}}},
    {"ʔ", CH_GLOTTAL, 0, PL_GLOTTAL, 0, 0.06, NULL, CH_GLOTTAL_STOP, 0, {{0}}},
    {"m", CH_NASAL, 1, PL_BILABIAL, LIPS, 0.075, NULL, 0, 1, {{CH_LIP_AP, -0.25}}},
    {"ɱ", CH_NASAL, 1, PL_LABIODENTAL, K(LABIODENTAL) | K(LIP_AP), 0.075, NULL, 0, 2, {{CH_LABIODENTAL, 1.0}, {CH_LIP_AP, -0.1}}},
    {"n", CH_NASAL, 1, PL_ALVEOLAR, TIP, 0.07, NULL, 0, 2, {{CH_TTX, 6.25}, {CH_TTY, 9.68}}},
    {"ɳ", CH_NASAL, 1, PL_RETROFLEX, TIP_CURL, 0.07, NULL, 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 10.05}, {CH_CURL, 0.95}}},
    {"ɲ", CH_NASAL, 1, PL_PALATAL, BODY, 0.075, NULL, 0, 2, {{CH_TBX, 3.75}, {CH_TBY, 8.45}}},
    {"ŋ", CH_NASAL, 1, PL_VELAR, K(TBY), 0.08, NULL, 0, 3, {{CH_TBX, 2.3}, {CH_TBY, 8.35}, {CH_JAW, 0.7}}},
    {"ɴ", CH_NASAL, 1, PL_UVULAR, BODY, 0.08, NULL, 0, 2, {{CH_TBX, 1.55}, {CH_TBY, 7.6}}},
    {"ɸ", CH_FRICATIVE, 0, PL_BILABIAL, LIPS, 0.11, NULL, 0, 1, {{CH_LIP_AP, 0.08}}},
    {"β", CH_FRICATIVE, 1, PL_BILABIAL, LIPS, 0.09, NULL, 0, 1, {{CH_LIP_AP, 0.1}}},
    {"f", CH_FRICATIVE, 0, PL_LABIODENTAL, K(LABIODENTAL) | K(LIP_AP), 0.11, NULL, 0, 2, {{CH_LABIODENTAL, 1.0}, {CH_LIP_AP, 0.05}}},
    {"v", CH_FRICATIVE, 1, PL_LABIODENTAL, K(LABIODENTAL) | K(LIP_AP), 0.08, NULL, 0, 2, {{CH_LABIODENTAL, 1.0}, {CH_LIP_AP, 0.06}}},
    {"θ", CH_FRICATIVE, 0, PL_DENTAL, TIP, 0.11, NULL, 0, 2, {{CH_TTX, 6.85}, {CH_TTY, 8.5}}},
    {"ð", CH_FRICATIVE, 1, PL_DENTAL, TIP, 0.07, NULL, 0, 2, {{CH_TTX, 6.85}, {CH_TTY, 8.5}}},
    {"s", CH_FRICATIVE, 0, PL_ALVEOLAR, K(TTX) | K(TTY) | K(JAW), 0.12, NULL, 0, 3, {{CH_TTX, 6.6}, {CH_TTY, 8.8}, {CH_JAW, 0.3}}},
    {"z", CH_FRICATIVE, 1, PL_ALVEOLAR, K(TTX) | K(TTY) | K(JAW), 0.09, NULL, 0, 3, {{CH_TTX, 6.6}, {CH_TTY, 8.8}, {CH_JAW, 0.3}}},
    {"ʃ", CH_FRICATIVE, 0, PL_POSTALVEOLAR, K(TTX) | K(TTY) | K(JAW) | K(LIP_PROT) | K(LIP_WIDTH), 0.12, NULL, 0, 5, {{CH_TTX, 5.7}, {CH_TTY, 9.5}, {CH_JAW, 0.35}, {CH_LIP_PROT, 0.75}, {CH_LIP_WIDTH, 0.2}}},
    {"ʒ", CH_FRICATIVE, 1, PL_POSTALVEOLAR, K(TTX) | K(TTY) | K(JAW) | K(LIP_PROT) | K(LIP_WIDTH), 0.09, NULL, 0, 5, {{CH_TTX, 5.7}, {CH_TTY, 9.5}, {CH_JAW, 0.35}, {CH_LIP_PROT, 0.75}, {CH_LIP_WIDTH, 0.2}}},
    {"ʂ", CH_FRICATIVE, 0, PL_RETROFLEX, TIP_CURL, 0.12, NULL, 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 9.7}, {CH_CURL, 0.9}}},
    {"ʐ", CH_FRICATIVE, 1, PL_RETROFLEX, TIP_CURL, 0.09, NULL, 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 9.7}, {CH_CURL, 0.9}}},
    {"ç", CH_FRICATIVE, 0, PL_PALATAL, BODY, 0.12, NULL, 0, 2, {{CH_TBX, 3.75}, {CH_TBY, 8.25}}},
    {"ʝ", CH_FRICATIVE, 1, PL_PALATAL, BODY, 0.09, NULL, 0, 2, {{CH_TBX, 3.75}, {CH_TBY, 8.25}}},
    {"x", CH_FRICATIVE, 0, PL_VELAR, K(TBY), 0.12, NULL, 0, 2, {{CH_TBX, 2.3}, {CH_TBY, 7.7}}},
    {"ɣ", CH_FRICATIVE, 1, PL_VELAR, K(TBY), 0.09, NULL, 0, 2, {{CH_TBX, 2.3}, {CH_TBY, 7.7}}},
    {"χ", CH_FRICATIVE, 0, PL_UVULAR, BODY, 0.12, NULL, 0, 2, {{CH_TBX, 1.55}, {CH_TBY, 7.6}}},
    {"ʁ", CH_FRICATIVE, 1, PL_UVULAR, BODY, 0.09, NULL, 0, 2, {{CH_TBX, 1.55}, {CH_TBY, 7.6}}},
    {"ħ", CH_FRICATIVE, 0, PL_PHARYNGEAL, K(ROOT) | K(TBX) | K(TBY), 0.12, NULL, 0, 3, {{CH_ROOT, -0.95}, {CH_TBX, 1.3}, {CH_TBY, 6.2}}},
    {"ʕ", CH_FRICATIVE, 1, PL_PHARYNGEAL, K(ROOT) | K(TBX) | K(TBY), 0.09, NULL, 0, 3, {{CH_ROOT, -0.95}, {CH_TBX, 1.3}, {CH_TBY, 6.2}}},
    {"h", CH_GLOTTAL, 0, PL_GLOTTAL, 0, 0.09, NULL, CH_GLOTTAL_OPEN, 0, {{0}}},
    {"ɦ", CH_GLOTTAL, 1, PL_GLOTTAL, 0, 0.08, NULL, CH_GLOTTAL_BREATHY, 0, {{0}}},
    {"ɬ", CH_FRICATIVE, 0, PL_ALVEOLAR, K(TTX) | K(TTY) | K(LATERAL), 0.12, NULL, 0, 3, {{CH_TTX, 6.25}, {CH_TTY, 9.68}, {CH_LATERAL, 0.35}}},
    {"ɮ", CH_FRICATIVE, 1, PL_ALVEOLAR, K(TTX) | K(TTY) | K(LATERAL), 0.09, NULL, 0, 3, {{CH_TTX, 6.25}, {CH_TTY, 9.68}, {CH_LATERAL, 0.45}}},
    {"ts", CH_AFFRICATE, 0, PL_ALVEOLAR, TIP, 0.14, "s", 0, 2, {{CH_TTX, 6.25}, {CH_TTY, 9.68}}},
    {"dz", CH_AFFRICATE, 1, PL_ALVEOLAR, TIP, 0.12, "z", 0, 2, {{CH_TTX, 6.25}, {CH_TTY, 9.68}}},
    {"tʃ", CH_AFFRICATE, 0, PL_POSTALVEOLAR, K(TTX) | K(TTY) | K(LIP_PROT) | K(LIP_WIDTH), 0.15, "ʃ", 0, 4, {{CH_TTX, 5.75}, {CH_TTY, 10.0}, {CH_LIP_PROT, 0.75}, {CH_LIP_WIDTH, 0.2}}},
    {"dʒ", CH_AFFRICATE, 1, PL_POSTALVEOLAR, K(TTX) | K(TTY) | K(LIP_PROT) | K(LIP_WIDTH), 0.13, "ʒ", 0, 4, {{CH_TTX, 5.75}, {CH_TTY, 10.0}, {CH_LIP_PROT, 0.75}, {CH_LIP_WIDTH, 0.2}}},
    {"ɕ", CH_FRICATIVE, 0, PL_ALVEOLO_PALATAL, K(TTX) | K(TTY) | K(TBX) | K(TBY) | K(JAW) | K(LIP_PROT) | K(LIP_WIDTH), 0.12, NULL, 0, 7, {{CH_TTX, 5.85}, {CH_TTY, 9.5}, {CH_TBX, 3.6}, {CH_TBY, 7.75}, {CH_JAW, 0.3}, {CH_LIP_PROT, 0.0}, {CH_LIP_WIDTH, 0.7}}},
    {"ʑ", CH_FRICATIVE, 1, PL_ALVEOLO_PALATAL, K(TTX) | K(TTY) | K(TBX) | K(TBY) | K(JAW) | K(LIP_PROT) | K(LIP_WIDTH), 0.09, NULL, 0, 7, {{CH_TTX, 5.85}, {CH_TTY, 9.5}, {CH_TBX, 3.6}, {CH_TBY, 7.75}, {CH_JAW, 0.3}, {CH_LIP_PROT, 0.0}, {CH_LIP_WIDTH, 0.7}}},
    {"tɕ", CH_AFFRICATE, 0, PL_ALVEOLO_PALATAL, K(TTX) | K(TTY) | K(TBX) | K(TBY) | K(LIP_PROT) | K(LIP_WIDTH), 0.14, "ɕ", 0, 6, {{CH_TTX, 5.85}, {CH_TTY, 10.0}, {CH_TBX, 3.6}, {CH_TBY, 8.1}, {CH_LIP_PROT, 0.0}, {CH_LIP_WIDTH, 0.7}}},
    {"dʑ", CH_AFFRICATE, 1, PL_ALVEOLO_PALATAL, K(TTX) | K(TTY) | K(TBX) | K(TBY) | K(LIP_PROT) | K(LIP_WIDTH), 0.12, "ʑ", 0, 6, {{CH_TTX, 5.85}, {CH_TTY, 10.0}, {CH_TBX, 3.6}, {CH_TBY, 8.1}, {CH_LIP_PROT, 0.0}, {CH_LIP_WIDTH, 0.7}}},
    {"tʂ", CH_AFFRICATE, 0, PL_RETROFLEX, TIP_CURL, 0.14, "ʂ", 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 10.05}, {CH_CURL, 0.95}}},
    {"dʐ", CH_AFFRICATE, 1, PL_RETROFLEX, TIP_CURL, 0.12, "ʐ", 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 10.05}, {CH_CURL, 0.95}}},
    {"pf", CH_AFFRICATE, 0, PL_LABIODENTAL, LIPS, 0.14, "f", 0, 1, {{CH_LIP_AP, -0.25}}},
    {"w", CH_APPROXIMANT, 1, PL_LABIAL_VELAR, K(LIP_AP) | K(LIP_PROT) | K(LIP_WIDTH) | K(TBX) | K(TBY), 0.06, NULL, 0, 5, {{CH_LIP_AP, 0.28}, {CH_LIP_PROT, 1.0}, {CH_LIP_WIDTH, 0.05}, {CH_TBX, 2.45}, {CH_TBY, 7.45}}},
    {"ʋ", CH_APPROXIMANT, 1, PL_LABIODENTAL, K(LABIODENTAL) | K(LIP_AP), 0.06, NULL, 0, 2, {{CH_LABIODENTAL, 0.9}, {CH_LIP_AP, 0.25}}},
    {"ɹ", CH_APPROXIMANT, 1, PL_POSTALVEOLAR, K(TTX) | K(TTY) | K(CURL) | K(LIP_PROT) | K(LIP_WIDTH) | K(ROOT), 0.065, NULL, 0, 8, {{CH_TTX, 5.35}, {CH_TTY, 9.35}, {CH_CURL, 0.85}, {CH_LIP_PROT, 0.5}, {CH_LIP_WIDTH, 0.3}, {CH_ROOT, -0.6}, {CH_TBX, 2.3}, {CH_TBY, 7.1}}},
    {"ɻ", CH_APPROXIMANT, 1, PL_RETROFLEX, TIP_CURL, 0.065, NULL, 0, 3, {{CH_TTX, 5.4}, {CH_TTY, 9.55}, {CH_CURL, 1.0}}},
    {"j", CH_APPROXIMANT, 1, PL_PALATAL, BODY, 0.055, NULL, 0, 3, {{CH_TBX, 3.8}, {CH_TBY, 7.95}, {CH_JAW, 0.25}}},
    {"ɥ", CH_APPROXIMANT, 1, PL_LABIAL_PALATAL, K(TBX) | K(TBY) | K(JAW) | K(LIP_AP) | K(LIP_PROT) | K(LIP_WIDTH), 0.055, NULL, 0, 6, {{CH_TBX, 3.8}, {CH_TBY, 7.95}, {CH_JAW, 0.25}, {CH_LIP_AP, 0.28}, {CH_LIP_PROT, 1.0}, {CH_LIP_WIDTH, 0.05}}},
    {"ɰ", CH_APPROXIMANT, 1, PL_VELAR, BODY, 0.06, NULL, 0, 2, {{CH_TBX, 2.35}, {CH_TBY, 7.45}}},
    {"l", CH_LATERAL_C, 1, PL_ALVEOLAR, K(TTX) | K(TTY) | K(LATERAL), 0.065, NULL, 0, 3, {{CH_TTX, 6.25}, {CH_TTY, 9.68}, {CH_LATERAL, 1.0}}},
    {"l̪", CH_LATERAL_C, 1, PL_DENTAL, K(TTX) | K(TTY) | K(LATERAL), 0.075, NULL, 0, 5, {{CH_TTX, 6.25}, {CH_TTY, 9.68}, {CH_LATERAL, 1.0}, {CH_TBX, 2.35}, {CH_TBY, 6.7}}},
    {"ɫ", CH_LATERAL_C, 1, PL_ALVEOLAR, K(TTX) | K(TTY) | K(LATERAL) | K(TBX) | K(TBY), 0.075, NULL, 0, 5, {{CH_TTX, 6.25}, {CH_TTY, 9.68}, {CH_LATERAL, 1.0}, {CH_TBX, 1.9}, {CH_TBY, 6.8}}},
    {"ɭ", CH_LATERAL_C, 1, PL_RETROFLEX, K(TTX) | K(TTY) | K(CURL) | K(LATERAL), 0.065, NULL, 0, 4, {{CH_TTX, 5.45}, {CH_TTY, 10.05}, {CH_CURL, 0.95}, {CH_LATERAL, 1.0}}},
    {"ʎ", CH_LATERAL_C, 1, PL_PALATAL, K(TBX) | K(TBY) | K(LATERAL), 0.07, NULL, 0, 3, {{CH_TBX, 3.75}, {CH_TBY, 8.45}, {CH_LATERAL, 1.0}}},
    {"ɾ", CH_TAP, 1, PL_ALVEOLAR, TIP, 0.025, NULL, 0, 2, {{CH_TTX, 6.25}, {CH_TTY, 9.68}}},
    {"ɽ", CH_TAP, 1, PL_RETROFLEX, TIP_CURL, 0.03, NULL, 0, 3, {{CH_TTX, 5.45}, {CH_TTY, 10.05}, {CH_CURL, 0.95}}},
    {"r", CH_TRILL, 1, PL_ALVEOLAR, TIP, 0.11, NULL, 0, 2, {{CH_TTX, 6.25}, {CH_TTY, 9.68}}},
    {"ʀ", CH_TRILL, 1, PL_UVULAR, BODY, 0.11, NULL, 0, 2, {{CH_TBX, 1.55}, {CH_TBY, 7.85}}},
    {"ʙ", CH_TRILL, 1, PL_BILABIAL, LIPS, 0.12, NULL, 0, 1, {{CH_LIP_AP, 0.02}}},
};
/* clang-format on */

/* A diphthong or r-coloured vowel is made as a sequence of vowels. */
static const char *const DIPHTHONGS[][3] = {
    {"aɪ", "a", "ɪ"}, {"aʊ", "a", "ʊ"}, {"ɔɪ", "ɔ", "ɪ"}, {"eɪ", "e", "i"}, {"oʊ", "o", "u"}, {"ɚ", "ɝ", NULL},
};

static const cons_row *cons_find(const char *ipa)
{
    for (int i = 0; i < CH_COUNT(CONS); i++)
        if (ch_is(CONS[i].ipa, ipa))
            return &CONS[i];
    return NULL;
}

const char *ch_intern(const char *s, int n)
{
#define TRY(x)                                                                                                         \
    if ((int)strlen(x) == n && !memcmp(x, s, (size_t)n))                                                               \
    return x
    for (int i = 0; i < CH_COUNT(CONS); i++)
        TRY(CONS[i].ipa);
    for (int i = 0; i < ch_n_vowels; i++)
        TRY(ch_vowel_table[i].ipa);
    for (int i = 0; i < CH_COUNT(DIPHTHONGS); i++)
        TRY(DIPHTHONGS[i][0]);
#undef TRY
    return NULL;
}

static void merge(ch_patch *to, const ch_patch *from)
{
    for (int k = 0; k < CH_N_ARTIC; k++)
        if (ch_patch_has(from, k))
            ch_patch_set(to, k, from->v[k]);
}

bool ch_phoneme_get(const char *ipa, int body, ch_phoneme *out)
{
    const cons_row *c = cons_find(ipa);
    memset(out, 0, sizeof(*out));
    if (!c)
        return false;
    out->ipa = c->ipa;
    out->manner = c->manner;
    out->voiced = c->voiced;
    out->place = c->place;
    out->dominant = c->dominant;
    out->dur = c->dur;
    out->release = c->release;
    out->glottal = c->glottal;
    for (int i = 0; i < c->n; i++)
        ch_patch_set(&out->targets, c->t[i].k, c->t[i].x);
    for (int i = 0; i < ch_n_cal; i++)
        if (ch_is(ch_cal_table[i].ipa, ipa))
            ch_patch_set(&out->targets, ch_cal_table[i].key, ch_cal_table[i].v[body]);
    for (int i = 0; i < ch_n_own_consonants; i++)
        if (ch_is(ch_own_consonants[i].ipa, ipa))
            merge(&out->targets, &ch_own_consonants[i].p);
    return true;
}

const uint8_t ch_own_keys[CH_OWN_KEYS] = {CH_TBX,      CH_TBY,       CH_JAW,  CH_LIP_AP,
                                          CH_LIP_PROT, CH_LIP_WIDTH, CH_ROOT, CH_LARYNX};
const ch_patch *ch_own_vowels;
const ch_own_cons *ch_own_consonants;
int ch_n_own_consonants;
const ch_openings ch_openings_default = {0.45, 0.09, 0.3, 0.36, 0.33, 0.36, 0.22, 0.0, 0.75, 0.4};
ch_openings ch_open = {0.45, 0.09, 0.3, 0.36, 0.33, 0.36, 0.22, 0.0, 0.75, 0.4};

bool ch_vowel_artic(const char *ipa, int body, ch_patch *out)
{
    static const char *const OWN[CH_N_OWN] = {"a", "i", "ɯ", "e", "o"};
    static const uint8_t keys[11] = {CH_TBX,  CH_TBY,    CH_JAW,  CH_LIP_AP, CH_LIP_PROT, CH_LIP_WIDTH,
                                     CH_ROOT, CH_LARYNX, CH_CURL, CH_TTX,    CH_TTY};
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < ch_n_vowels; i++) {
        if (!ch_is(ch_vowel_table[i].ipa, ipa))
            continue;
        const float *v = ch_vowel_table[i].v[body];
        /* the tip is part of a rhotic or apical vowel; in the others it rests behind the teeth */
        int n = v[8] > 0.05f || ch_is(ipa, "ɿ") ? 11 : 9;
        for (int k = 0; k < n; k++)
            ch_patch_set(out, keys[k], v[k]);
        for (int w = 0; ch_own_vowels && w < CH_N_OWN; w++)
            if (ch_is(OWN[w], ipa))
                for (int k = 0; k < CH_OWN_KEYS; k++)
                    ch_patch_set(out, ch_own_keys[k], ch_own_vowels[w].v[ch_own_keys[k]]);
        return true;
    }
    return false;
}

const char *const *ch_expand(const char *ipa)
{
    for (int i = 0; i < CH_COUNT(DIPHTHONGS); i++)
        if (ch_is(DIPHTHONGS[i][0], ipa))
            return &DIPHTHONGS[i][1];
    return NULL;
}

bool ch_is_vowel(const char *ipa)
{
    ch_patch p;
    return ch_expand(ipa) || ch_vowel_artic(ipa, CH_MALE, &p);
}

const char *ch_offglide(const char *ipa)
{
    const char *const *p = ch_expand(ipa);
    return p ? p[1] : NULL;
}

const char *ch_held_vowel(const char *ipa)
{
    const char *const *p = ch_expand(ipa);
    return p && p[1] ? p[0] : ipa;
}

/* ================================================================ lists */

ch_seg *ch_segs_add(ch_segs *l, ch_seg s)
{
    static ch_seg sink;
    if (l->n == l->cap && !l->failed) {
        int cap = l->cap ? l->cap * 2 : 64;
        ch_seg *p = realloc(l->s, (size_t)cap * sizeof(*p));
        if (p) {
            l->s = p;
            l->cap = cap;
        } else {
            l->failed = true;
        }
    }
    ch_seg *o = l->n < l->cap ? &l->s[l->n++] : &sink;
    *o = s;
    return o;
}

void ch_segs_free(ch_segs *l)
{
    free(l->s);
    memset(l, 0, sizeof(*l));
}

static void add_time(ch_plan *p, const char *ipa, double t0, double t1, bool vowel)
{
    if (p->n == p->cap) {
        int cap = p->cap ? p->cap * 2 : 64;
        ch_time *t = realloc(p->t, (size_t)cap * sizeof(*t));
        if (!t)
            return;
        p->t = t;
        p->cap = cap;
    }
    p->t[p->n++] = (ch_time){ipa, (float)t0, (float)t1, vowel};
}

void ch_plan_free(ch_plan *p)
{
    ch_gestures_free(&p->g);
    free(p->t);
    memset(p, 0, sizeof(*p));
}

/* ================================================================ durations */

/* Klatt's inherent and minimum durations (ms) */
static const struct {
    const char *ipa;
    uint16_t inh, min;
} KLATT[] = {
    {"i", 155, 55},   {"ɪ", 135, 40},   {"e", 190, 70},   {"eɪ", 190, 70},  {"ɛ", 150, 70},   {"æ", 230, 80},
    {"a", 230, 80},   {"ɑ", 240, 100},  {"ɒ", 240, 100},  {"ɔ", 240, 100},  {"o", 220, 80},   {"oʊ", 220, 80},
    {"ʊ", 160, 60},   {"u", 210, 70},   {"ʌ", 140, 60},   {"ə", 120, 60},   {"ɚ", 180, 80},   {"ɝ", 180, 80},
    {"aɪ", 250, 150}, {"aʊ", 240, 100}, {"ɔɪ", 280, 150}, {"ɨ", 110, 40},   {"y", 155, 55},   {"ø", 190, 70},
    {"ɯ", 135, 40},   {"p", 85, 50},    {"t", 75, 50},    {"t̪", 75, 50},    {"k", 80, 60},    {"b", 85, 60},
    {"d", 75, 50},    {"g", 80, 60},    {"ʔ", 40, 30},    {"tʃ", 125, 88},  {"dʒ", 100, 60},  {"f", 100, 80},
    {"v", 60, 40},    {"θ", 90, 60},    {"ð", 50, 30},    {"s", 105, 60},   {"z", 75, 40},    {"ʃ", 105, 80},
    {"ʒ", 70, 40},    {"h", 80, 20},    {"m", 70, 60},    {"n", 60, 50},    {"ŋ", 95, 45},    {"l", 80, 40},
    {"l̪", 80, 45},    {"ɫ", 80, 40},    {"ɹ", 80, 30},    {"w", 80, 60},    {"j", 80, 40},    {"ɾ", 20, 20},
};
#define BETWEEN_STOPS_MIN_MS 100.0 /* an unstressed English vowel between voiceless stops */
#define NUCLEUS_VOWEL_MIN 0.04     /* what is left of a vowel before its own r (s) */

static void klatt(const char *ipa, double dur, double *inh, double *min)
{
    *inh = 1000.0 * dur;
    *min = 600.0 * dur;
    for (int i = 0; i < CH_COUNT(KLATT); i++)
        if (ch_is(KLATT[i].ipa, ipa)) {
            *inh = KLATT[i].inh;
            *min = KLATT[i].min;
        }
}

static bool stop_like(const ch_phoneme *d)
{
    return d->manner == CH_STOP || d->manner == CH_AFFRICATE;
}

void ch_durations(const ch_seg *s, int n, int body, bool english, double *d)
{
    int last_vowel = -1;
    for (int i = 0; i < n; i++)
        if (ch_is_vowel(s[i].ipa))
            last_vowel = i;
    int w0 = 0, w1 = 0, vowels = 0, word_last = -1; /* the word around i: [w0, w1) */
    for (int i = 0; i < n; i++) {
        if (i == w1) {
            w0 = i;
            vowels = 0;
            word_last = -1;
            do {
                if (ch_is_vowel(s[w1].ipa)) {
                    vowels++;
                    word_last = w1;
                }
                w1++;
            } while (w1 < n && !s[w1 - 1].word_end);
        }
        if (s[i].dur > 0.0) {
            d[i] = s[i].dur;
            continue;
        }
        ch_phoneme me, nx, pv;
        bool vowel = ch_is_vowel(s[i].ipa), known = !vowel && ch_phoneme_get(s[i].ipa, body, &me);
        bool nv = i + 1 < n && ch_is_vowel(s[i + 1].ipa), pvv = i > 0 && ch_is_vowel(s[i - 1].ipa);
        bool nc = i + 1 < n && !nv, pc = i > 0 && !pvv;
        memset(&nx, 0, sizeof(nx));
        memset(&pv, 0, sizeof(pv));
        if (nc)
            ch_phoneme_get(s[i + 1].ipa, body, &nx);
        if (pc)
            ch_phoneme_get(s[i - 1].ipa, body, &pv);
        double inh, min, p = 1.0;
        klatt(s[i].ipa, known ? me.dur : 0.08, &inh, &min);
        if (vowel) {
            bool final = i == last_vowel;
            p *= final ? 1.4 : 0.6;
            if (word_last != i)
                p *= 0.85;
            if (vowels > 1)
                p *= 0.8;
            if (s[i].stress == 0) {
                min *= 0.5;
                p *= 0.7;
            }
            if (nc && i + 1 < w1) { /* the consonant after it in the word */
                double f = 1.0;
                if (nx.manner == CH_FRICATIVE)
                    f = nx.voiced ? 1.6 : 1.0;
                else if (stop_like(&nx))
                    f = nx.voiced ? 1.2 : 0.7;
                else if (nx.manner == CH_NASAL)
                    f = 0.85;
                p *= final ? f : 0.7 + 0.3 * f;
            }
            if (nv)
                p *= 1.2;
            if (pvv)
                p *= 0.7;
            double ms = min + (inh - min) * p;
            if (s[i].stress > 0 && pc && pv.manner == CH_STOP && !pv.voiced)
                ms += 20.0;
            if (english && s[i].stress == 0 && pc && stop_like(&pv) && !pv.voiced && nc && stop_like(&nx))
                ms = ch_max(ms, BETWEEN_STOPS_MIN_MS);
            d[i] = ms / 1000.0;
            continue;
        }
        if (i > last_vowel && known &&
            (me.manner == CH_NASAL || me.manner == CH_LATERAL_C || me.manner == CH_APPROXIMANT))
            p *= 1.4;
        if (i != w0)
            p *= 0.85;
        p *= pc && nc ? 0.5 : pc || nc ? 0.7 : 1.0;
        d[i] = (min + (inh - min) * p) / 1000.0;
    }
    /* a vowel and the r after it in its syllable share the nucleus's span */
    for (int i = 0; i + 1 < n; i++) {
        bool same = !s[i].word_end;
        bool coda = i + 2 >= n || s[i + 1].word_end || !ch_is_vowel(s[i + 2].ipa);
        if (same && coda && ch_is(s[i + 1].ipa, "ɹ") && ch_is_vowel(s[i].ipa) && s[i].dur <= 0.0 &&
            s[i + 1].dur <= 0.0)
            d[i] = ch_max(d[i] - d[i + 1], NUCLEUS_VOWEL_MIN);
    }
}

/* ================================================================ planner */

#define LET_GO_OPEN_AT 0.06 /* how a sung phrase ends: the folds part slowly while the breath is still on */
#define LET_GO_OPENING 0.15
#define LET_GO_BREATH 0.015
#define LET_GO_STRENGTH 2.0
#define LET_GO_ROOM (2.0 * (LET_GO_OPENING - LET_GO_OPEN_AT))
#define DH_OPENING 0.035
#define TRILL_HZ 20.0
#define TRILL_STRIKE 0.45
#define TRILL_RAMP 0.004
#define TRILL_SPEED 3.5
#define TRILL_OPEN 1.6
#define AFFRICATE_CLOSURE 0.45 /* the share of an affricate that is closure */
#define PLACED_CLOSURE_DELAY 0.025
#define DEFAULT_VOT 0.05

typedef struct {
    ch_seg s;
    double t0, t1;
    bool vowel, known, glide_from; /* glide_from: a diphthong's second half */
    ch_patch artic;                /* a vowel's posture */
    ch_phoneme def;                /* a consonant's */
} pseg;

static ch_gesture *add(ch_gestures *out, double t0, double t1, double ri, double ro, double st, const char *label)
{
    return ch_gestures_add(out, t0, t1, ri, ro, st, label);
}

void ch_oral(ch_gestures *out, const ch_phoneme *d, const ch_patch *tg, double a, double b, double speed,
             const char *label)
{
    uint32_t dom = tg->mask & d->dominant, sec = tg->mask & ~d->dominant;
    ch_patch p = *tg;
    bool body_only = !(d->dominant & ~(BODY | K(ROOT))), lips_only = !(d->dominant & ~(LIPS | K(LABIODENTAL)));
    /* the body of the tongue is heavy: its releases are slower */
    double sp = body_only ? 1.0 + (speed - 1.0) * 0.35 : speed;
    /* closures begin and let go early, so that contact and release land on a and b */
    bool closing = d->manner == CH_STOP || d->manner == CH_NASAL || d->manner == CH_AFFRICATE;
    double lead = !closing ? 0.0 : body_only ? 0.034 : lips_only ? 0.019 : 0.02;
    double early = !closing ? 0.008 : body_only ? 0.024 : lips_only ? 0.022 : 0.031;
    if (dom) {
        ch_gesture *g = add(out, a - early, ch_max(a + 0.01, b - lead), 0.03, body_only ? 0.03 : 0.018, 40.0, label);
        p.mask = dom;
        ch_g_patch(g, &p);
        g->speed = sp;
        g->release_hold = 0.045;
    }
    if (d->place == PL_ALVEOLAR && !ch_patch_has(tg, CH_TBX) &&
        (closing || d->manner == CH_FRICATIVE || d->manner == CH_TAP)) /* fronts the tongue's body */
        ch_g_set(ch_g_set(add(out, a, b, 0.05, 0.05, 1.2, label), CH_TBX, 3.2), CH_TBY, 7.4);
    /* a velar's place follows the vowel: its own front-back target pulls weakly */
    uint32_t place = body_only ? sec & K(TBX) : 0;
    p.mask = sec & ~place;
    if (p.mask)
        ch_g_patch(add(out, a, b, 0.05, 0.05, 2.2, label), &p);
    if (place)
        ch_g_set(add(out, a, b, 0.05, 0.05, 0.25, label), CH_TBX, tg->v[CH_TBX]);
}

/* by how much a closure is aimed later than its span: lips, tongue body, tongue tip */
static double by_place(const ch_phoneme *d, double lips, double dorsum, double tip)
{
    switch (d->place) {
    case PL_BILABIAL:
    case PL_LABIODENTAL:
        return lips;
    case PL_VELAR:
    case PL_UVULAR:
    case PL_PALATAL:
        return dorsum;
    default:
        return tip;
    }
}

static double stop_delay(const ch_phoneme *d, const pseg *prev)
{
    if (prev && prev->vowel)
        return by_place(d, 0.005, 0.015, 0.019);
    if (prev && (ch_is(prev->s.ipa, "s") || ch_is(prev->s.ipa, "z") || ch_is(prev->s.ipa, "ʃ") ||
                 ch_is(prev->s.ipa, "ʒ")))
        return by_place(d, 0.02, 0.02, 0.03);
    return 0.0;
}

/* a stop closing behind another stop's closure, with its articulators set by the sound before that */
static bool pre_placed(const pseg *s, int i)
{
    if (i < 2 || !s[i - 1].known || s[i - 1].def.manner != CH_STOP)
        return false;
    int front = s[i - 1].def.place, back = s[i].def.place;
    if (front > PL_UVULAR || back > PL_UVULAR || front >= back)
        return false;
    const pseg *b = &s[i - 2];
    uint32_t has = b->known                                                ? b->def.targets.mask
                   : b->vowel && ch_patch_has(&b->artic, CH_CURL) && b->artic.v[CH_CURL] > 0.05 ? b->artic.mask
                                                                                                : 0;
    return has && !(s[i].def.dominant & ~has);
}

static void affricate_folds(ch_gestures *g, double open, double t1, const char *label)
{
    bool room = t1 - open > 0.03;
    ch_g_set(add(g, open, room ? t1 - 0.03 : open, 0.035, room ? 0.03 : t1 - open, 6.0, label), CH_ABDUCTION, ch_open.affricate);
}

static double pitch_ramp(double dur)
{
    return ch_min(0.06, ch_max(0.008, 0.5 * dur));
}

static bool sonorant_c(const pseg *s)
{
    int m = s->def.manner;
    return !s->vowel && s->known &&
           (m == CH_NASAL || m == CH_APPROXIMANT || m == CH_LATERAL_C || m == CH_TAP || m == CH_TRILL);
}

static void trill(ch_gestures *g, const pseg *s)
{
    double dur = s->t1 - s->t0, n = ch_max(2.0, ch_round(dur * TRILL_HZ));
    const ch_patch *close = &s->def.targets;
    ch_patch open = {0};
    if (ch_patch_has(close, CH_TTY))
        ch_patch_set(&open, CH_TTY, close->v[CH_TTY] - TRILL_OPEN);
    if (ch_patch_has(close, CH_TBY))
        ch_patch_set(&open, CH_TBY, close->v[CH_TBY] - TRILL_OPEN);
    if (ch_patch_has(close, CH_LIP_AP))
        ch_patch_set(&open, CH_LIP_AP, close->v[CH_LIP_AP] + 0.4);
    for (double k = 0.0; k < n; k += 1.0) {
        double a = s->t0 + (k / n) * dur, b = a + TRILL_STRIKE * dur / n;
        ch_gesture *o = add(g, a, b, TRILL_RAMP, TRILL_RAMP, 40.0, s->s.ipa);
        ch_g_patch(o, close);
        o->speed = TRILL_SPEED;
        o->release_hold = TRILL_RAMP;
        if (k + 1.0 < n) {
            o = add(g, b + 2.0 * TRILL_RAMP, a + dur / n - TRILL_RAMP, TRILL_RAMP, TRILL_RAMP, 40.0, s->s.ipa);
            ch_g_patch(o, &open);
            o->speed = TRILL_SPEED;
        }
    }
}

static void consonant(ch_gestures *g, const pseg *s, int n, int i, const ch_plan_opts *o)
{
    const pseg *me = &s[i], *prev = i ? &s[i - 1] : NULL;
    const ch_phoneme *d = &me->def;
    double t0 = me->t0, t1 = me->t1, dur = t1 - t0, room = ch_max(0.0, dur - 0.03);
    const char *ipa = d->ipa;
    switch (d->manner) {
    case CH_STOP:
        ch_oral(g, d, &d->targets, t0 + ch_min(pre_placed(s, i) ? PLACED_CLOSURE_DELAY : stop_delay(d, prev), room),
                t1, 1.55, ipa);
        break;
    case CH_NASAL:
        ch_oral(g, d, &d->targets, t0 + ch_min(by_place(d, 0.01, 0.02, 0.015), room), t1, 1.55, ipa);
        break;
    case CH_TAP:
        ch_oral(g, d, &d->targets, t0, t1, 2.8, ipa);
        break;
    case CH_TRILL:
        trill(g, me);
        break;
    case CH_AFFRICATE: {
        double split = t0 + dur * AFFRICATE_CLOSURE;
        ch_phoneme rel;
        ch_oral(g, d, &d->targets, t0, split, 2.0, ipa);
        if (ch_phoneme_get(d->release, o->body, &rel))
            ch_oral(g, &rel, &rel.targets, ch_max(t0, split - 0.015), t1, 1.4, ipa);
        break;
    }
    case CH_GLOTTAL:
        break;
    default:
        ch_oral(g, d, &d->targets, t0, t1, 1.3, ipa);
    }
    /* nasality: the velum comes down ahead of the consonant */
    if (d->manner == CH_NASAL) {
        bool voiced_stop = i + 1 < n && s[i + 1].known && s[i + 1].def.manner == CH_STOP && s[i + 1].def.voiced;
        ch_g_set(add(g, t0 - 0.02, voiced_stop ? t1 - 0.005 : t1 - 0.02, 0.05, 0.03, 4.0, "velum"), CH_VELUM, ch_open.velum);
    }
    /* phonation */
    double voiced_again = t1, inset = ch_open.inset;
    if (d->glottal == CH_GLOTTAL_OPEN) {
        ch_g_set(add(g, t0 - 0.01 + inset, ch_max(t0 + inset, t1 - 0.01 - inset), 0.03, 0.035, 5.0, "h"), CH_ABDUCTION, ch_open.h);
    } else if (d->glottal == CH_GLOTTAL_BREATHY) {
        ch_g_set(add(g, t0, t1, 0.03, 0.03, 5.0, "ɦ"), CH_ABDUCTION, 0.1);
    } else if (d->glottal == CH_GLOTTAL_STOP) {
        ch_g_set(add(g, t0, t1, 0.012, 0.015, 8.0, "ʔ"), CH_CLOSURE, 1.0);
    } else if (!d->voiced) {
        if (d->manner == CH_AFFRICATE && me->s.aspirated < 0 && me->s.vot < 0.0) {
            affricate_folds(g, t0 + 0.15 * dur, t1, "aspiration");
            voiced_again = t1;
        } else if (stop_like(d)) {
            /* the folds stay apart past the release: aspiration, before a vowel except after s */
            bool asp = me->s.aspirated >= 0 ? me->s.aspirated > 0
                                            : i + 1 < n && s[i + 1].vowel && !(prev && ch_is(prev->s.ipa, "s"));
            double past = !asp                ? 0.012 * 0.4
                          : me->s.vot < 0.0   ? DEFAULT_VOT / o->rate * 0.4
                                              : ch_max(0.0, 0.4 * DEFAULT_VOT + me->s.vot - DEFAULT_VOT) / o->rate;
            double ro = asp ? 0.045 : 0.02;
            ch_g_set(add(g, t0 + 0.25 * dur, t1 + past, 0.035, ro, 6.0, "aspiration"), CH_ABDUCTION,
                     asp ? ch_open.aspiration : 0.22);
            voiced_again = t1 + past + ro;
        } else {
            ch_g_set(add(g, t0 - 0.015 + inset, ch_max(t0 + 0.01 + inset, t1 + 0.005 - inset), 0.03, 0.03, 6.0,
                         "voiceless"),
                     CH_ABDUCTION, ch_open.voiceless);
        }
    } else if (d->manner == CH_STOP && ch_is(ipa, "ð")) {
        ch_g_set(add(g, t0 - 0.015, t1, 0.03, 0.03, 6.0, "stop-like ð"), CH_ABDUCTION, ch_open.voiced_fricative);
    } else if (d->manner == CH_FRICATIVE) {
        bool after_nasal = prev && prev->known && prev->def.manner == CH_NASAL;
        ch_g_set(add(g, t0 - 0.015, t1, 0.03, 0.03, 3.0, "frication"), CH_ABDUCTION,
                 ch_is(ipa, "ð") && after_nasal ? DH_OPENING : ch_open.voiced_fricative);
    } else if (d->manner == CH_AFFRICATE) {
        affricate_folds(g, t0 + dur * AFFRICATE_CLOSURE, t1, "affricate");
    }
    /* palatalised: the tongue's body goes toward j on the coordinates the consonant leaves free */
    if (me->s.palatalized && d->place != PL_PALATAL && d->manner != CH_GLOTTAL) {
        ch_phoneme j;
        ch_phoneme_get("j", o->body, &j);
        j.targets.mask &= BODY & ~d->dominant;
        if (j.targets.mask)
            ch_g_patch(add(g, t0, voiced_again, 0.04, 0.04, 3.0, "palatalized"), &j.targets);
    }
}

static void vowels(ch_gestures *g, const pseg *s, int n)
{
    int prev = -1;
    for (int i = 0; i < n; i++) {
        if (!s[i].vowel)
            continue;
        int next = i + 1;
        while (next < n && !s[next].vowel)
            next++;
        /* from vowel to vowel through the consonants between: the last one lets go early and this one comes in over
         * most of the gap, so the transitions carry the consonants' place */
        double before = prev >= 0 ? s[prev].t1 : s[i].t0 - 0.08, after = next < n ? s[next].t0 : s[i].t1 + 0.08;
        double ri = ch_max(0.03, ch_open.into * (s[i].t0 - before)) + 0.01, ro = ch_max(0.03, ch_open.out_of * (after - s[i].t1)) + 0.01;
        if (s[i].s.glide >= 0.0 && i > 0 && s[i - 1].vowel)
            ri = ch_max(0.01, s[i].s.glide);
        if (i + 1 < n && s[i + 1].vowel && s[i + 1].s.glide >= 0.0)
            ro = ch_max(0.01, s[i + 1].t1 - s[i + 1].t0);
        ch_g_patch(add(g, s[i].t0, s[i].t1, ri, ro, 1.0, s[i].s.ipa), &s[i].artic);
        prev = i;
    }
}

static void breath(ch_gestures *g, const pseg *s, int n, double end, const ch_plan_opts *o)
{
    bool sonorant = n && (s[n - 1].vowel || sonorant_c(&s[n - 1]));
    /* how long the phrase's last note sounds at its end */
    int from = n;
    while (from > 0 && sonorant_c(&s[from - 1]))
        from--;
    if (from > 0 && s[from - 1].vowel) {
        double pitch = s[--from].s.f0;
        while (from > 0 && s[from - 1].vowel && s[from - 1].s.f0 == pitch)
            from--;
    }
    double room = from < n ? end - s[from].t0 : 0.0;
    bool let_go = o->sung && sonorant && !o->open_end && room >= LET_GO_ROOM;
    ch_g_set(add(g, o->t0 + (o->sung ? 0.06 : 0.04), let_go ? end + LET_GO_BREATH : end, 0.04,
                 o->open_end ? 0.07 : 0.05, 1.0, "breath"),
             CH_BREATH, 1.0);
    if (o->open_end)
        return;
    /* the end of the breath: the folds part */
    ch_gesture *x = let_go ? add(g, end + LET_GO_OPEN_AT, end + 0.1, LET_GO_OPENING, 0.06, LET_GO_STRENGTH, CH_EXHALE)
                           : add(g, end + (sonorant ? 0.045 : 0.015), end + 0.1, 0.03, 0.06, 6.0, CH_EXHALE);
    ch_g_set(x, CH_ABDUCTION, ch_open.exhale);
}

static void intonation(ch_gestures *g, const pseg *s, int n, double end, const ch_plan_opts *o)
{
    double f0 = o->f0, accent = o->accent, total = ch_max(0.2, end - o->t0);
    int nuclear = -1, last = -1;
    for (int i = 0; i < n; i++)
        if (s[i].vowel) {
            last = i;
            if (s[i].s.stress == 1 && !s[i].glide_from)
                nuclear = i;
        }
    for (int i = 0; i < n; i++) {
        if (!s[i].vowel)
            continue;
        double t0 = s[i].t0, t1 = s[i].t1, hold = t1, target;
        if (s[i].s.f0 != 0.0) {
            double r = o->sung ? pitch_ramp(t1 - t0) : 0.06;
            ch_g_set(add(g, t0, t1, r, r, 6.0, "pitch"), CH_F0, s[i].s.f0);
            continue;
        }
        int next = i + 1;
        while (next < n && !s[next].vowel)
            next++;
        if (next < n) /* the pitch holds through the consonants */
            hold = ch_max(t1, s[next].t0 - 0.03);
        double decl = 1.0 - 0.1 * (t0 - o->t0) / total;
        target = f0 * decl *
                 (s[i].s.stress == 1   ? 1.0 + (i == nuclear ? accent * 1.8 : accent)
                  : s[i].s.stress == 2 ? 1.0 + accent * 0.5
                                       : 1.0);
        if (i == last && o->intonation == CH_QUESTION)
            target = f0 * 1.35;
        if (i == last && o->intonation == CH_STATEMENT) {
            if (i == nuclear && t1 - t0 > 0.08) { /* the accent's peak early in the vowel, then the fall */
                ch_g_set(add(g, t0, t0 + 0.35 * (t1 - t0), 0.05, 0.05, 1.0, "pitch"), CH_F0, target);
                ch_g_set(add(g, t0 + 0.55 * (t1 - t0), t1, 0.06, 0.06, 1.0, "pitch"), CH_F0, f0 * 0.82);
                continue;
            }
            target = f0 * 0.82;
        }
        ch_g_set(add(g, t0, hold, 0.06, 0.06, 1.0, "pitch"), CH_F0, target);
    }
    for (int i = 0; o->sung && i < n; i++) /* a sung consonant already has its note's pitch */
        if (!s[i].vowel && s[i].s.f0 != 0.0) {
            double r = pitch_ramp(s[i].t1 - s[i].t0);
            ch_g_set(add(g, s[i].t0, s[i].t1, r, r, 6.0, "pitch"), CH_F0, s[i].s.f0);
        }
}

double ch_plan_timed(ch_plan *p, const ch_seg *in, int n_in, const ch_plan_opts *o, double last[2])
{
    ch_gestures *g = &p->g;
    int first = g->n, n = 0;
    pseg *s = calloc((size_t)n_in * 2 + 1, sizeof(*s));
    if (!s) {
        g->failed = true;
        return o->t0;
    }
    for (int i = 0; i < n_in; i++) {
        const char *const *parts = ch_expand(in[i].ipa);
        s[n].s = in[i];
        if (parts) {
            s[n].s.ipa = parts[0];
            s[n].s.aspirated = -1;
            if (parts[1]) {
                s[n + 1].s = s[n].s;
                s[n + 1].s.ipa = parts[1];
                s[n].s.dur = in[i].dur * 0.55;
                s[n + 1].s.dur = in[i].dur * 0.45;
                s[n + 1].glide_from = true;
                n++;
            }
        }
        n++;
    }
    double t = o->t0 + 0.06;
    for (int i = 0; i < n; i++) {
        s[i].vowel = ch_vowel_artic(s[i].s.ipa, o->body, &s[i].artic);
        s[i].known = !s[i].vowel && ch_phoneme_get(s[i].s.ipa, o->body, &s[i].def);
        int m = i ? s[i - 1].def.manner : 0;
        if (ch_is(s[i].s.ipa, "ð") && (i == 0 || ch_is(s[i - 1].s.ipa, "_") ||
                                       (s[i - 1].known && (m == CH_STOP || m == CH_AFFRICATE || m == CH_FRICATIVE)))) {
            /* after a pause or an obstruent it is a dental closure with a weak burst */
            s[i].def.manner = CH_STOP;
            memset(&s[i].def.targets, 0, sizeof(s[i].def.targets));
            ch_patch_set(&s[i].def.targets, CH_TTX, 6.85);
            ch_patch_set(&s[i].def.targets, CH_TTY, 9.0);
        }
        s[i].t0 = t;
        t += s[i].s.dur / o->rate;
        s[i].t1 = t;
        add_time(p, s[i].s.ipa, s[i].t0, s[i].t1, s[i].vowel);
    }
    vowels(g, s, n);
    for (int i = 0; i < n; i++)
        if (s[i].known)
            consonant(g, s, n, i, o);
    breath(g, s, n, t, o);
    intonation(g, s, n, t, o);
    if (o->rate > 1.0) /* fast speech: the ramps shorten with the segments */
        for (int i = first; i < g->n; i++)
            if (!ch_g_has(&g->g[i], CH_F0) && !ch_g_has(&g->g[i], CH_BREATH)) {
                g->g[i].ramp_in /= o->rate;
                g->g[i].ramp_out /= o->rate;
                g->g[i].release_hold /= o->rate;
            }
    if (last) {
        last[0] = n ? s[n - 1].t0 : t;
        last[1] = t;
    }
    free(s);
    p->end = t;
    return t;
}

/* ---- a consonant cluster that can start an English syllable */
bool ch_english_onset(const ch_seg *s, int n)
{
    static const char ONSETS[] = " p b t d k g f v θ ð s z ʃ ʒ h m n l ɹ w j tʃ dʒ pl bl kl gl fl sl pɹ bɹ tɹ dɹ kɹ gɹ fɹ θɹ ʃɹ "
                                 "sp st sk sm sn sw sf tw kw dw gw θw pj bj kj gj mj nj fj vj hj lj spl spɹ stɹ skɹ skw skj spj ";
    char key[40];
    int k = 0;
    key[k++] = ' ';
    for (int i = 0; i < n; i++) {
        int l = (int)strlen(s[i].ipa);
        if (k + l + 2 > (int)sizeof(key))
            return false;
        memcpy(key + k, s[i].ipa, (size_t)l);
        k += l;
    }
    key[k++] = ' ';
    key[k] = 0;
    return n > 0 && strstr(ONSETS, key);
}

/* whether this voiceless stop starts a word's or a stressed syllable's onset */
static bool aspirates(const ch_seg *s, int n, int i)
{
    bool initial = i == 0 || s[i].component_start || s[i - 1].word_end || ch_is(s[i - 1].ipa, "_");
    for (int j = i + 1; j < n; j++) {
        if (s[j - 1].word_end || s[j].component_start || ch_is(s[j].ipa, "_"))
            return false;
        if (ch_is_vowel(s[j].ipa)) {
            bool after_s = !initial && ch_is(s[i - 1].ipa, "s") && ch_english_onset(&s[i - 1], j - i + 1);
            return (initial || s[j].stress > 0) && !after_s;
        }
        if (!ch_english_onset(&s[i], j - i + 1))
            return false;
    }
    return false;
}

double ch_plan_utterance(ch_plan *p, const ch_seg *in, int n, const ch_plan_opts *o)
{
    bool english = o->english && !o->sung && !o->open_end;
    double *d = calloc((size_t)n + 1, sizeof(*d));
    ch_seg *s = calloc((size_t)n + 1, sizeof(*s));
    double end = o->t0;
    if (d && s) {
        ch_durations(in, n, o->body, english, d);
        for (int i = 0; i < n; i++) {
            ch_phoneme ph;
            s[i] = in[i];
            s[i].dur = d[i];
            if (english && s[i].aspirated < 0 && s[i].vot < 0.0 && ch_phoneme_get(s[i].ipa, o->body, &ph) &&
                ph.manner == CH_STOP && !ph.voiced)
                s[i].aspirated = aspirates(in, n, i);
        }
        end = ch_plan_timed(p, s, n, o, NULL);
    } else {
        p->g.failed = true;
    }
    free(d);
    free(s);
    return end;
}
