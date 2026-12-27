/* The voice of CHIMERA as a library for fit.py: sounds with their times and pitches in, samples out, and every number
 * that is adjusted as an argument. The engine itself is the app's, unchanged. */
#include "ch_ja.h"

#include <stdlib.h>

enum { N_BODY = 6, N_SOURCE = 5, N_VOWEL = CH_OWN_KEYS };
typedef struct {
    double body[N_BODY];     /* scale, pharynx, tongue_radius, lip_width, fold_length, open_phase */
    double source[N_SOURCE]; /* pressure, breathiness, tension, roughness, brightness */
    double vowel[5][N_VOWEL];
    ch_openings open;
    double air[9]; /* noise_folds .. speed of ch_body */
} fit_params;

typedef struct {
    char ipa[8];
    int32_t key;
    double x;
} fit_target;

static const char *const VOWELS[5] = {"a", "i", "ɯ", "e", "o"};

/* what the app uses for this body: where the search begins */
void fit_defaults(int body, fit_params *p)
{
    const ch_body *b = &ch_bodies[body];
    const ch_source *s = &ch_source_default;
    double bd[N_BODY] = {b->scale, b->pharynx, b->tongue_radius, b->lip_width, b->fold_length, b->open_phase};
    double sr[N_SOURCE] = {s->pressure, s->breathiness, s->tension, s->roughness, s->brightness};
    memcpy(p->body, bd, sizeof(bd));
    memcpy(p->source, sr, sizeof(sr));
    for (int i = 0; i < 5; i++) {
        ch_patch v;
        ch_vowel_artic(VOWELS[i], body, &v);
        for (int k = 0; k < N_VOWEL; k++)
            p->vowel[i][k] = v.v[ch_own_keys[k]];
    }
    p->open = ch_openings_default;
    memset(p->air, 0, sizeof(p->air));
}

/* a consonant's target in the tables, or other */
double fit_table(const char *ipa, int body, int key, double other)
{
    ch_phoneme d;
    return ch_phoneme_get(ipa, body, &d) && ch_patch_has(&d.targets, key) ? d.targets.v[key] : other;
}

int fit_fast; /* 1: the walls move in coarser steps, as in the app on a slow processor */

/* samples written, or -1 */
int fit_render(const ch_said *in, int n, int body, const fit_params *p, const fit_target *tg, int n_tg, double seconds, int fs,
               int m, float *out, int max)
{
    static ch_own_cons cons[64];
    int n_cons = 0;
    for (int i = 0; i < n_tg; i++) {
        int c = 0;
        while (c < n_cons && strcmp(cons[c].ipa, tg[i].ipa))
            c++;
        if (c == n_cons) {
            if (n_cons == 64)
                return -1;
            memset(&cons[n_cons++], 0, sizeof(cons[0]));
            memcpy(cons[c].ipa, tg[i].ipa, sizeof(cons[c].ipa));
        }
        ch_patch_set(&cons[c].p, tg[i].key, tg[i].x);
    }
    ch_patch vowel[5] = {0};
    for (int i = 0; i < 5; i++)
        for (int k = 0; k < N_VOWEL; k++)
            ch_patch_set(&vowel[i], ch_own_keys[k], p->vowel[i][k]);
    ch_body b = ch_bodies[body];
    b.scale = p->body[0];
    b.pharynx = p->body[1];
    b.tongue_radius = p->body[2];
    b.lip_width = p->body[3];
    b.fold_length = p->body[4];
    b.open_phase = p->body[5];
    memcpy(&b.noise_folds, p->air, sizeof(p->air));
    ch_voice *v = calloc(1, sizeof(*v));
    ch_plan plan = {0};
    int total = -1;
    if (!v || !ch_voice_init_at(v, fs, m, &b))
        goto done;
    if (fit_fast) {
        v->ctrl_every *= 2;
        v->airway.net.coarse = 4;
    }
    v->source.pressure = p->source[0];
    v->source.breathiness = p->source[1];
    v->source.tension = p->source[2];
    v->source.roughness = p->source[3];
    v->source.brightness = p->source[4];
    ch_voice_apply_source(v);
    ch_own_vowels = vowel;
    ch_own_consonants = cons;
    ch_n_own_consonants = n_cons;
    ch_open = p->open;
    if (!ch_plan_said(&plan, in, n, body))
        goto done;
    ch_voice_schedule(v, &plan.g, 0.0);
    total = (int)(seconds * fs);
    if (total > max)
        total = max;
    for (int i = 0; i < total; i += CH_BLOCK)
        ch_voice_render(v, out + i, total - i < CH_BLOCK ? total - i : CH_BLOCK);
done:
    if (v)
        ch_voice_free(v);
    ch_plan_free(&plan);
    ch_own_vowels = NULL;
    ch_n_own_consonants = 0;
    ch_open = ch_openings_default;
    free(v);
    return total;
}

/* kana with accents, spoken by the rules of a voice file (NULL: the app's); the number of sounds */
int fit_rule(const char *voice, const char *kana, double f0, ch_said *out, int max)
{
    static ch_own_voice v;
    static ch_ja_mora m[400];
    if (voice && !ch_own_read(&v, voice))
        return -1;
    return ch_ja_said(m, ch_ja_read(kana, m, 400), voice ? &v.ja : &ch_ja_rules_default, f0, 1.0, out, max);
}
